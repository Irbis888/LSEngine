# Lua scripting v1

The engine embeds **Lua 5.5.1**, built from the unmodified official sources as a static
Visual Studio dependency in Debug/Release x64. No installed Lua, Lua DLL, LuaJIT, Luau,
sol2 or additional models are required. Sources, SHA256, build details and the MIT notice
are in `external/lua/VERSION.md`, `external/lua/LICENSE.txt`, and `external/lua/lua-5.5.1/`.

The direct Lua C API is sufficient for this small interface and avoids another binding
dependency. Lua itself is compiled as C++, which upstream supports; protected errors use
C++ unwinding so temporary C++ objects are not skipped by longjmp. Include its core API
headers directly with the matching library linkage. Upstream references:
[download/build](https://www.lua.org/download.html),
[Lua 5.5 reference](https://www.lua.org/manual/5.5/manual.html),
[license](https://www.lua.org/license.html).

## Open the demonstration

Build `Try2.sln`, Debug or Release x64, and run `x64/<Configuration>/Try2.exe`.
If the editor is hidden, press **~** (the existing editor toggle). Select
**Scenes → Lua Scripting Demo**, wait for loading, then press **Play**.

* Blue/orange cubes run the same `Scripts/Rotate.lua` with different speed, axis and label.
  Their file-local variables, environment globals, instance tables and parameters are independent.
* Arrow keys move the yellow cube using frame dt.
* J/L set the red dynamic body's horizontal velocity; Space requests one impulse.
* O makes the controller send an `Open` event; the blue door slides upward.
* X requests deletion of the purple cube. Its OnDestroy runs before component removal.
* The green FlyingSphere runs `Scripts/FlyInCircle.lua`: x = center.x + radius*cos(angle),
  z = center.z + radius*sin(angle), y = center.y; angle advances by angularSpeed*dt.
  Its center/altitude, radius and angular speed (radians/second) are editable in the inspector.

Click the viewport before using gameplay keys; editor-captured input is suppressed using
the same `ImGuiBridge::WantsCaptureInput()` policy as the existing camera controller.
In Edit, WASD is the editor camera input. In Play the free camera moves only while the left
mouse button is held, so gameplay keys such as WASD reach scripts alone.
Stop calls OnDestroy and restores the snapshot, including the deleted purple cube.

## File format and attaching a script

Create a UTF-8 text file under the asset root's `Scripts/` or `Games/<name>/Scripts/`
folder. UTF-8 BOM is accepted.
Each file returns one table; callbacks are optional:

```lua
local ticks = 0 -- a fresh upvalue for each entity using this file
return {
    parameters = {
        speed = 1.0,
        axis = Vec3(0, 1, 0),
        active = true,
        label = "example"
    },
    OnInit = function(self)
        self.elapsed = 0
        Log(self.entity:GetName(), self.params.label)
    end,
    OnUpdate = function(self, dt)
        ticks = ticks + 1
        self.elapsed = self.elapsed + dt
        if self.params.active then
            self.entity:SetRotation(self.entity:GetRotation() + self.params.axis * (dt * self.params.speed))
        end
    end,
    OnFixedUpdate = function(self, dt)
        -- Fixed-step work. No repeated key-edge events here.
    end,
    OnEvent = function(self, name, payload, sender)
        Log(name, sender:IsValid())
    end,
    OnDestroy = function(self)
        Log(self.entity:GetName(), "cleanup")
    end
}
```

Select an entity in the hierarchy and use **Inspector → Add Lua Script**. Enter
`Scripts/MyScript.lua`, then **Reload description**. The inspector shows declared bool,
number, string and Vec3 fields. Edited fields become serialized overrides. Script enabled
can be toggled in Play; file, overrides, removal and Reload are Edit-only. The inspector
shows current state and the latest protected runtime/metadata error. An invalid parameter
name/type is reported; **Reset parameter overrides** clears obsolete overrides explicitly.

Edits apply at the next Play. **File → Save Scene** (Edit mode) writes them back into the
scene file that was loaded, e.g. `Games/BallField/Scenes/BallField.json`; **Save Scene As...** writes
`Scenes/EditorSave.json`. Saved meshes are their source description (primitive or model path
plus material), so the file loads again after a restart. Only meshes created by code without
a description (C++ demo builders) fall back to a session mesh id; the status bar reports them.
The Play snapshot additionally keeps session mesh ids so Stop does not re-create resources.

Reload refreshes the declaration cache; it does not migrate arbitrary Lua runtime state.
Reading metadata executes the file's top-level chunk with an instruction limit and a fresh
environment without scene access. It does not call OnInit/Update/FixedUpdate/Destroy/Event.
Keep top-level code declarative; scene access belongs in callbacks.

## Hot reload (file watcher on JobSystem)

Saving a watched file is enough; no button, Stop or restart. Toggle: toolbar **Hot reload**
(on by default; it also works in `--game` mode). Watched: every script referenced by a
ScriptComponent in the scene or shown in the inspector, and every prefab spawned in this Play.

1. Every 250 ms `ScriptSystem::PumpHotReload` submits **one low-priority JobSystem task**
   (Tracy zone `ScriptHotReloadScan`) with a copy of the watched paths and their last stamps
   (write time + size). The worker stats them; for a changed Lua file it reads the text and
   compiles it in a **private temporary `lua_State`** (`ScriptRuntime::CheckSyntax`) — the
   engine interpreter is never touched off the main thread. A changed prefab is parsed with
   `SceneSerializer::ReadPrefab` (plain data). The first sighting of a file only records its stamp.
2. The main thread polls the handle without blocking; when complete, results are applied in
   `Engine::Update` before the systems run (zone `ScriptHotReloadApply`), outside callbacks and
   never while a scene is loading.
3. Applying a script: the validated text replaces the session source cache, then the top-level
   chunk is evaluated (`Describe`, no scene access). On any compile/top-level error the edit is
   **rejected**: the previous text is restored, running instances continue, and the console plus
   the editor status bar show `path:line: message`. In Edit mode the inspector description is
   refreshed (new defaults/fields appear without **Reload description**) and the error is shown there.
4. **L1 reset in Play**: every instance of the changed file gets OnDestroy and is released
   (all `self` fields, upvalues and globals of the old instance are dropped), its object returns
   to the transform it had when its script first started in this Play (scene or spawn position)
   with zero rigidbody velocity, and Sync creates a new instance from the new text with current
   parameter overrides and calls OnInit in the same frame. Instances that had faulted restart too,
   so fixing a broken script during Play brings it back. Objects spawned by the new OnInit are
   materialized before its first OnUpdate.
5. A changed prefab replaces the session template: it applies to the **next** `Entity.Spawn`;
   already spawned objects keep their data (template semantics).

Script text is cached per Play session by canonical path, so spawn bursts no longer re-read and
re-compile the file from disk for every instance; Play/Stop (`Bind`) and **Reload description**
drop the cache, so every Play still starts from the files on disk. Field-by-field state transfer
(L2) is not implemented: a reload deliberately restarts the instance.

## Ownership, lifecycle and frame order

`ScriptComponent.h` contains only `path`, `enabled` and a typed parameter map.
`ScriptSystem.h/.cpp` is a genuine `ISystem`, owned by Engine's update-system list.
`ScriptRuntime.h/.cpp` owns exactly one interpreter for that engine and provides loading,
API registration, protected calls, metadata and command queues. No callback and no work on
the engine interpreter is submitted to JobSystem; only the hot reload watcher (file stats,
reads and syntax checks in a private temporary state) runs there. Public runtime operations
reject calls from a different thread.

Each entity loads its file separately into a fresh `_ENV` and receives a fresh returned
instance table. Standard-library tables are private; math also gets its own random-generator
userdata so randomseed in one instance cannot change another's sequence. Default seeds
combine a runtime seed with a unique environment counter, so bursts of newly spawned
instances get different random sequences. Explicit `math.randomseed(42)` still produces
the same repeatable sequence in each instance that selects it. The instance
receives `self.entity` and `self.params`; arbitrary fields such as `self.elapsed` are private
runtime state. Internal Lua registry references/functions are never scene data.

OnInit runs once before the instance's other callbacks. Initially disabled components are
initialized lazily when first enabled. Disabling an initialized instance pauses update,
fixed update and events while keeping its state; re-enabling does not repeat OnInit.
Normal teardown runs OnDestroy once, including cleanup of faulted instances if they have
a valid returned table. Missing callbacks are allowed. A failed load has no instance to destroy.

The existing application order is preserved:

1. Capture the existing InputState and run zero or more actual fixed steps.
2. Before **each** physics step: synchronize script instances, call OnFixedUpdate with the
   actual `context.physDT`, then apply deferred deletions. All Lua work finishes before
   PhysicsSystem dispatches workers. Physics waits for its workers before returning.
3. Begin the render frame; Engine publishes scene work and runs camera update, then
   ScriptSystem::Update with `GameTimer::DeltaTime()`. Each OnUpdate reads completed physics
   results. Transform changes are visible to the ensuing Draw in this frame.
4. Apply deletions requested by updates, deliver one event-queue snapshot, then apply
   deletions requested by handlers. Events created during delivery wait until next Update.
5. Draw the scene, render the editor, present and clear one-frame input flags.

Key-down is available in callbacks. **Pressed/Released return true only during OnUpdate**,
never during repeated fixed substeps, init, events or destruction. Store one-shot intent
in self during OnUpdate and consume it in OnFixedUpdate, as PhysicsMover.lua does. Since
the application's fixed steps precede Update, that intent applies on the next fixed step.
dt is seconds; normal Update dt and fixed dt intentionally have different semantics.

The editor's **Play** button runs scripts in a separate game process (see PROJECTS.md);
the game window has its own Lua state and the editor scene is never modified. The lifecycle
below describes the in-process **Debug > Simulate in Editor** mode used by the tests.
Simulation begins only after the editor successfully saves `Scenes/EditorPlaySnapshot.json`.
Stop halts callbacks, performs cleanup with the old world intact, clears commands/events
and restores the snapshot asynchronously. The old optional "keep changes on Stop" debug
mode was removed to meet this lifecycle contract. BeginPlay is rejected during restoration.
If Stop occurs during another scene load, restoration is queued behind it and no scripts
start on the intermediate scene. Restore errors are shown; scripts remain stopped.

On a successful scene switch, OnDestroy runs **before** registry swap/retirement. Signals
are disconnected before the swap and connected to the new registry storage afterwards.
ScriptSystem creates the exposed Tag/Transform/Rigidbody pools before ScriptComponent;
EnTT's reverse pool-removal order also preserves them during direct entity destroy/clear
on these engine-owned registries. Engine shutdown tears down scripts before resources/world.
A scene read/parse failure leaves the old world and its paused instances intact; they resume
when the failed request ends. During Play, a newly published scene starts scripts only
after complete publication. Serialization/parsing on workers touches only plain component data.

## Entity, Vec3, input and physics API

`self.entity` is opaque userdata containing an ECS ID **with version** and a world/session
generation. Every access checks that generation, registry validity and required component.
The API exposes no registry, raw ECS pointer or arbitrary component construction. Entity
and Vec3 metatables cannot be obtained or edited through their normal Lua interface.
Deleted/stale references report a script error; `IsValid()` safely returns false.

```lua
local other = Entity.FindByName("Door") -- nil if absent; use unique tags
if other and other:IsValid() then
    Log(other:GetName())
end
local p = self.entity:GetPosition() -- COPY, not a component proxy
p.x = p.x + 1                    -- changes only the copy
self.entity:SetPosition(p)        -- explicit write back
```

Entity methods:

| Method | Semantics |
|---|---|
| `IsValid()` | Checks current scene/session and ECS version |
| `GetName()` | Reads TagComponent; missing tag is an error |
| `GetPosition()` / `SetPosition(Vec3)` | Copies/sets world position |
| `GetRotation()` / `SetRotation(Vec3)` | Copies/sets Euler angles in **radians** |
| `GetScale()` / `SetScale(Vec3)` | Copies/sets scale |
| `HasRigidbody()` | Checks for RigidbodyComponent |
| `GetVelocity()` / `SetVelocity(Vec3)` | Reads/sets existing body's linear velocity |
| `ApplyImpulse(Vec3)` | For Dynamic bodies, velocity += impulse × InverseMass(); returns bool applied |
| `SendEvent(name, payload)` | Queues an event; false for absent/disabled ScriptComponent |
| `Destroy()` | Defers entity deletion to a safe main-thread boundary |

The existing rendering/camera convention is left-handed: +X right, +Y up, zero-rotation
camera forward +Z; Euler components are pitch X, yaw Y, roll Z. Existing physics ignores
collider rotation; scripting does not change that limitation or the solver formulas.
Position setters teleport; use velocity/impulses for dynamic movement. No ApplyForce,
raycast or collision/trigger callbacks are advertised. New entities come only from
prefab templates through `Entity.Spawn` (see below).

`Vec3()` or `Vec3(x,y,z)` produces a value with writable x/y/z. Addition, subtraction,
unary minus and scalar multiplication in either order are supported. Vectors and numeric
API inputs must be finite and fit the relevant C++ representation.

`Input.IsKeyDown(Key.Left)`, `Input.IsKeyPressed(Key.Space)` and
`Input.IsKeyReleased(Key.Space)` read InputState, never a separate keyboard polling path.
Constants: A–Z, Space, Enter, Left/Right/Up/Down, Delete, Shift and Escape.
`Log(...)`/`print(...)` write prefixed messages to the application's log/console.

### Pointer rays and visual hover

Pass the camera entity (with `CameraComponent` and `TransformComponent`). Use the camera
that renders the game scene, normally `Entity.FindByName("Camera")`.

| Function | Returns |
|---|---|
| `Input.GetPointerRay(camera)` | Camera world position and a unit-length world direction (`Vec3, Vec3`), or `nil` if the pointer is unavailable |
| `Input.GetHoveredEntity(camera)` | Safe `Entity` reference to the closest hit visual surface within that camera's near/far planes, or `nil` |
| `Input.GetClickRay(camera)` | Existing click-only ray (`Vec3, Vec3`); available on the left-click edge in `OnUpdate`, otherwise no values |

The pointer is sampled once per application frame, before fixed and variable script updates.
It does not depend on mouse buttons, `IsKeyPressed`, or physics. In the editor only the main
scene viewport image routes hover; its real render-target pixel dimensions determine the
projection aspect ratio (including during resize). In standalone mode the Win32 client
coordinates and dimensions are used. Unfocused/minimized windows, pointer positions outside
the image/client area, and editor widgets, popups, active input and gizmos block hover.
The ray uses the supplied camera's current transform and vertical FOV in radians, not its
cached aspect ratio. With a valid pointer, invalid/deleted entity references or missing
camera components produce the usual scene API error; an invalid camera projection gives `nil`.

Hover tests rendered mesh triangles, not Rigidbody or Collider components. It uses the
renderer world transform, material override precedence, backface culling, current skinning
palette, and terrain heightfield grids. Loading/failed meshes are ignored. All scripts querying
the same camera in one script update share the first hover result, avoiding repeated work and
selection changes caused by one object's script modifying its transform. Results are reset on
each update/fixed step and scene/session bind. Entity references follow normal `IsValid()` rules.

This is a synchronous geometric query, distinct from the editor's asynchronous GPU ID picking.
Standard material alpha is considered, including the base-level alpha of supported RGBA8/BGRA8
textures. Custom shader displacement/discard, compressed texture alpha, mip filtering,
nonstandard depth/blend ordering, terrain LOD hysteresis and particle effects are not reproduced
pixel-for-pixel. For overlapping opaque meshes it selects the closest actual triangle, not the
closest object origin or bounding box. Animation preview clicks retain the old click API.

Example for a game script attached to each 3D menu sign (not engine behavior):

```lua
return {
    parameters = { cameraName = "Camera", tiltDegrees = 6, speed = 10 },

    OnInit = function(self)
        self.baseRotation = self.entity:GetRotation()
        self.tilt = 0
    end,

    OnUpdate = function(self, dt)
        local camera = Entity.FindByName(self.params.cameraName)
        local hovered = camera and Input.GetHoveredEntity(camera)
        local target = hovered == self.entity and math.rad(self.params.tiltDegrees) or 0
        self.tilt = self.tilt + (target - self.tilt) * (1 - math.exp(-self.params.speed * dt))
        self.entity:SetRotation(self.baseRotation + Vec3(self.tilt, 0, 0))
    end
}
```

Use the camera's actual scene tag instead of `Camera` if needed. No scene assets or engine-side
animation components are required. The regression case `TestPointerPicking` in
`tests/ScriptEngineTests.cpp` exercises coordinate mapping, camera rotation, aspect ratio,
mesh overlap, transforms, clipping, Lua return values and click compatibility.
Run `tests/RunScriptEngineTests.ps1 -Configuration Debug` for the whole suite, or add
`-PointerGeometryOnly` to run the geometry regression without loading Lua fixtures or D3D12.

Objects spawned by an OnInit that ran inside an update or fixed step (lazy enable, hot reload)
receive their components right after that synchronization, before the frame's OnUpdate.

## Events and destruction

```lua
local target = Entity.FindByName("Door")
if target then target:SendEvent("Open", {speed=2.0, offset=Vec3(0,3,0), enabled=true, label="door"}) end
```

OnEvent receives `(self, eventName, payload, sender)`. Payload is a copied, flat table
with string keys and bool/number/string/Vec3 values; later mutation of the source table
or vector does not change the queued event. Nested tables, functions, arbitrary userdata
and entity references in payload are rejected in v1. Sender is supplied separately as a
safe reference and may already be invalid when delivered. Disabled/deleted/closed-scene
targets are discarded. Delivery is nonrecursive, one snapshot per game Update; an event
sent by OnEvent waits for the next pass. Queues are cleared on Stop or scene teardown.

### SceneUI pause menus and game control

Set **Pause menu** on the root RectTransform in the Inspector (JSON:
`rectTransform.pauseMenu: true`). The whole visible subtree is hidden during
normal Play and shown over the HUD when Esc or `Game.Pause()` opens it.
UIButton hover, pressed and click states work inside that subtree in standalone
Play and the in-editor simulation viewport. The same button components, texture
states and `UI.Subscribe(button)` calls are used; no special pause script type
is required. A button's own script also receives its click automatically.

| Lua function | Behavior |
|---|---|
| `Game.IsPaused()` | Boolean state of the active game modal, including a scene transition that started while paused. |
| `Game.Pause()` | Opens a configured, visible SceneUI pause group, or the active legacy GameUI pause screen if no SceneUI group is available. Returns true if already paused or successfully opened; false if unavailable or loading/stopping. |
| `Game.Resume()` | Closes the active modal without restarting the scene (including the legacy GameUI stack). Returns true if already running or successfully resumed; false while loading/stopping. |
| `Game.Quit()` | Requests a graceful end of the current Play session. Returns true when accepted (including repeated calls). It closes only the game process in standalone/Play window mode, or invokes the editor Stop/snapshot restoration path in in-process Play. |
| `Scene.Load(path)` | Requests an asynchronous project-relative JSON scene change. Returns true on acceptance, or false and an error string on immediate rejection. |

These APIs are available in script callbacks, not at script top level. Mutating
game commands and Scene.Load are unavailable in OnDestroy. Pause/Resume are
idempotent, not toggles. Quit is deferred until the current callback has returned.
While paused, only genuine clicks from visible, interactable modal buttons are
delivered to their scripts and enabled subscribers as `OnEvent(self, "OnClick",
payload, sender)`. Subscribers can be attached to a separate controller entity.
Normal gameplay events (even SendEvent("OnClick", ...)), OnUpdate, OnFixedUpdate,
physics, animation, particles and camera input do not run. Input queries return
no game input or pointer ray in these handlers. Regular events and deferred
spawn/destroy commands wait until normal simulation resumes, or are discarded
when the session ends. The click that resumes or changes the scene does not
become a gameplay click.

Example controller script: give the existing buttons the corresponding UI names
(tags or RectTransform IDs), then attach this script to an entity in the scene.

```lua
return {
    OnInit = function(self)
        self.resume = assert(UI.FindByName("Resume"))
        self.mainMenu = assert(UI.FindByName("MainMenu"))
        self.quit = assert(UI.FindByName("Quit"))
        UI.Subscribe(self.resume)
        UI.Subscribe(self.mainMenu)
        UI.Subscribe(self.quit)
    end,

    OnEvent = function(self, name, payload, sender)
        if name ~= "OnClick" then
            return
        end
        if sender == self.resume then
            Game.Resume()
        elseif sender == self.mainMenu then
            local accepted, message = Scene.Load("Scenes/MainMenu.json")
            if not accepted then
                Log(message)
            end
        elseif sender == self.quit then
            Game.Quit()
        end
    end
}
```

Replace the example scene path with an existing scene in the project. A
successful request keeps the old scene paused until the new scene is fully
prepared, then calls the old scene's OnDestroy, clears the modal/input state,
and starts the new scene normally. If parsing or preparation fails, the old
scene and menu remain paused; asynchronous errors are reported through the
engine scene-load progress/log. Esc can still close the menu after a failed load.
Calling `Game.Pause()` from a normal gameplay callback is the programmatic
equivalent of opening that configured modal with Esc.

Destroy never alters registry storage during a callback/view traversal. The system snapshots
commands, calls OnDestroy with components still present, then destroys the entity before
physics/next event stage. Duplicate requests are harmless. Commands generated by a normal
OnDestroy wait for a later boundary; teardown-generated commands/events are discarded.
For C++ callers, prefer `ScriptSystem::DestroyEntity` when explicitly removing a live entity.

## Prefabs and spawning

A prefab is one JSON entity object under the asset root's `Prefabs/` or
`Games/<name>/Prefabs/` folder, in exactly the
scene-entity format: `tag` (defaults to the file name), `transform`, `mesh`, `rigidbody`,
`collider`, lights and `script` with typed parameter values. Runtime mesh ids and cameras
are rejected. Balance values belong in the template's script parameters, not in Lua code:

```json
{
  "tag": "ConfettiBlue",
  "transform": { "scale": [0.18, 0.04, 0.12] },
  "mesh": { "source": "primitive", "primitive": "cube", "material": { "color": [0.15, 0.4, 0.95] } },
  "script": {
    "path": "Games/BallField/Scripts/Confetti.lua",
    "parameters": { "lifetime": { "type": "number", "value": 1.6 } }
  }
}
```

```lua
local ball = Entity.Spawn("Games/BallField/Prefabs/Ball.json", Vec3(0, 0.66, 0))
Entity.Spawn("Games/BallField/Prefabs/ConfettiRed.json", goal, { lifetime = 3.0 }) -- override parameters
```

`Entity.Spawn(path, position[, overrides])` is available in callbacks only. It validates the
path (a `.json` inside `Prefabs/` or `Games/<name>/Prefabs/`, same containment rules as scripts), parses the file on the
first use in a Play session and returns a safe Entity reference at once. Like Destroy, it
never changes component storage inside a callback: only the ECS id is reserved, and the
components are added at the next boundary (after the fixed-update or update callbacks and
after event delivery). Reading the new entity's components earlier is a script error with
a clear message; use the reference from the next update. The spawned script's OnInit runs
at the next synchronization (the following fixed step or update). `overrides` is a flat
table that replaces the template's script parameters; unknown names or changed types are
reported as that instance's load error. A failed spawn is logged with the prefab path and
the reserved id is removed.

The parsed template cache belongs to the Play session: Stop/Play re-reads edited prefab
files, so templates are hot-reloaded the same way as scripts. The first instance's mesh and
material are reused by later spawns of that template, so long sessions with many spawns do
not grow ResourceManager tables. Spawns still queued on Stop or scene teardown are dropped.

## Scene data and paths

```json
"script": {
  "path": "Scripts/Rotate.lua",
  "enabled": true,
  "parameters": {
    "speed": {"type":"number", "value":2.0},
    "axis": {"type":"Vec3", "value":[0,1,0]},
    "label": {"type":"string", "value":"orange"}
  }
}
```

Only overrides are stored; absent entries use the file's declared defaults. Unsupported
types, unknown overrides and changed parameter types produce explicit errors. Old scenes
without script entries load unchanged. Runtime fields, closures and IDs are not serialized.

The asset root is the existing project directory containing Scenes and Shaders. AssetPaths
finds it relative to the executable (walking ancestors/project candidates), or Engine accepts
an explicit root for embedding/tests. Engine stores that root; later CWD changes do not affect
scene/script resolution. All script paths are canonical relative UTF-8 paths inside
`Scripts/` or `Games/<name>/Scripts/`, including Windows Unicode filenames.
Traversal/symlink paths resolving outside the asset root or these layouts are rejected.
Each game can keep its manifest, scene, scripts and prefabs together under `Games/<name>/`;
scene and prefab references remain relative to the engine asset root.
Files are opened through std::filesystem's native Windows paths; Lua compiles the loaded bytes
with the canonical UTF-8 source name for diagnostics. The loader accepts text only.

## Error handling and limits

Protected calls report file, entity name/ID, callback and Lua traceback when available.
One fault disables that runtime instance until the next Play; it does not change serialized
enabled or stop other instances. Errors do not repeat every frame. Save a fixed file (hot
reload restarts the faulted instance), or fix parameters and start a new Play session.
The inspector displays metadata/runtime errors.

Each file evaluation and callback has a **200,000 Lua-instruction** budget, checked every
100 instructions. `ScriptRuntime::SetInstructionLimit(100..10000000)` changes it. The hook
is removed and its state cleared after success or error. It cannot interrupt a blocked or
expensive C/C++ API/library call. Limits: 1 MiB source, 64 parameter/payload entries, 128-byte
names, 4096-byte strings, 4096 queued events/deletions/spawns, 1 MiB prefab files. No os/io/debug/package/require,
native-module loading, load/dofile/loadfile, coroutine, pcall/xpcall or bytecode loading is
exposed. This deliberately restricted API is **not a security sandbox** for hostile code.

## Validation

* `tests/RunScriptEngineTests.ps1 -Configuration Debug` (or Release): native Engine,
  real D3D12 frames and actual EditorSceneIO Play/Stop handlers. Checks isolation, parameters,
  dt, fixed ordering and one-shot input, capture policy, events/copies, deletion/cleanup, prefab spawn/overrides/mesh reuse,
  stale references, static/dynamic impulse behavior, Unicode, syntax/missing/runtime errors,
  instruction hooks and asynchronous scene restoration; hot reload: edited script restarts its
  instance in Play with new defaults and Play-start transform, a broken edit is rejected with
  `file:line` while the old version keeps running, Edit-mode edits refresh the description.
* `tests/RunLuaApplicationSmoke.ps1 -Configuration Debug` (or Release): launches the
  **ordinary Try2.exe** with `--lua-smoke`. Exercises Application's normal frame loop,
  actual editor initialization, renderer, Lua demo and Play/Stop/Play/Stop, starting from
  an unrelated directory. It restores the user's snapshot/ImGui settings after the run.
  `--lua-smoke` is opt-in validation; normal launches do not execute the driver.
* Existing physics, resources and JobSystem checks remain independent of Lua callbacks;
  no script callback is dispatched to a worker and no physics formulas were changed.

