# Ball Field

From the editor, choose **Scenes → Games/BallField/Scenes/BallField.json** and press **Play**.
The Play window shows the match HUD and uses the current scene with any unsaved edits.

Double-click **Play.cmd**. It runs the built Release x64 engine (Debug fallback) with
this game's manifest, without editor panels or an editor camera. Play starts automatically
only after the complete scene is published. No Play snapshot is written or restored.

Two players, first to 5 goals. **Blue**: **WASD** move, **Shift** runs.
**Red**: **arrows** move, **Enter** runs. **R** restarts from kickoff (score is kept),
**Escape** opens Pause or closes the top menu. Use **Exit game** in Pause to quit.
Walk into the ball to push it; get it fully over the opponent's goal line.
Blue defends the west (left) goal, red the east (right) one. After a goal both players freeze
for 1.5 s while confetti in the scorer's colour bursts out of the net, then a new ball is
spawned in the centre; after a win the score resets. The score is shown in the HUD,
on the board behind the north border and in the console.

**In-game UI.** The HUD labels both players, the ball and both goals. **Q / E** change
the camera angle during play. Open **Pause → Settings** to change the camera angle
and field of view while the match is paused. **Esc** or **Space** opens Pause from
the HUD. In menus, use **Tab / Shift+Tab** or **↓ / ↑** to move the visible focus,
**Enter / Space** to activate the focused button, and **Esc** to go back. Closing a
menu returns focus to the button that opened it. On resume, press movement keys again.

Use **Pause → Settings → Language** to switch between English and Russian during
the match. The HUD, menus and world labels update immediately. English is selected
when a new game window opens.

The manifest loads `ui.json` relative to `game.json`. It defines text, panels,
actions, value bindings and entity tags. The same button template is used in both menus,
and each world label uses the same marker template. Lua publishes both scores when
the match starts, a goal is scored or the score resets. With **Hot reload** enabled,
save `ui.json` while the match or Pause menu is open to apply edits in the current
window. Open screens and focused buttons are restored by ID when they still exist.
The match, language and camera settings are kept. Invalid edits show a diagnostic
and leave the last accepted layout active.

Pause and Settings fade and slide in and out. Menu actions are suspended during
the transition, and match input resumes after Pause has finished closing. Each
screen can set its opening and closing duration with `transitionMs` in `ui.json`.

For a live check, score a goal, compare the HUD to the field scoreboard, and use **R**
to place the ball back at kickoff after the goal sequence. Open Settings from Pause,
change both camera settings and press **Escape** twice to return to the match. While
paused, hold a movement key and click outside the menu to check the input block.
Try the HUD at 800×600 and a larger size, and use **Q / E** while moving a player
to check that the world labels stay with their targets.

The ball and the confetti are not scene entities: `FootballMatch.lua` spawns them with
`Entity.Spawn` from `Games/BallField/Prefabs/*.json`, whose script parameters (ball radius,
confetti lifetime/speed/gravity) are the balance data.

**Changing the rules live (editor).** Run Try2.exe without `--game`, choose
**Scenes → Games/BallField/Scenes/BallField.json**, select `Match` in the hierarchy and edit its parameters
(`winScore`, `goalPause`, `confettiCount`, `goalHalfWidth`, ...) or the Lua/prefab files,
then press **Play**. Every Play re-reads scripts and prefabs; no restart or rebuild. After
Stop, **File → Save Scene** stores the edited parameters back into `BallField.json`.

**Changing the rules during Play (hot reload).** With **Hot reload** on (toolbar, default),
just save the file while the match runs. Saving `FootballMatch.lua` (e.g. `winScore = 2`,
`goalHalfWidth = 4.0`, or the goal condition) restarts the match script: its old ball is
destroyed in OnDestroy, the score resets and a new ball is spawned with the new rules.
Saving `FieldPlayer.lua` (e.g. `speed = 9.0`) puts both players back on their start spots
with the new behaviour. Saving `Prefabs/Confetti*.json` or `Ball.json` changes the next
spawned piece/ball. A syntax error is rejected with `file:line` in the console and status bar;
the running version continues. Note that overrides saved in the scene take precedence
over the defaults in the Lua file. In Play
the free camera moves only with the left mouse button held, so WASD drives the blue player.

The character has a dynamic Rigidbody and a full-height AABB hitbox; its head/limbs follow
the physical body in Lua. Movement sets horizontal velocity before each fixed physics step,
preserving gravity and collision response. The dynamic sphere receives contact impulses
from the player. The field, borders and goal boxes (back and side walls) have static bodies and box colliders;
posts and crossbars are visual only.

The current solver supports linear dynamics; BallRoll.lua adds visual rolling based on
physical displacement, without claiming angular momentum/friction simulation.

Game files (all physically inside `Games/BallField/`):
- `Games/BallField/game.json`: title, control hint, startup scene.
- `Games/BallField/Scenes/BallField.json`: field, two humanoids, ball mark, borders, goals, scoreboard, camera and light.
- `Games/BallField/Scripts/FieldPlayer.lua`: input (`controls` = wasd/arrows, `runKey`), body velocity,
  visual limbs, Kickoff/Freeze events.
- `Games/BallField/Scripts/FootballMatch.lua`: goal detection, score, kickoff, seven-segment scoreboard, spawning.
- `Games/BallField/Scripts/Confetti.lua`: one confetti piece: flight, bounce, self-destruction.
- `Games/BallField/Prefabs/Ball.json`, `ConfettiBlue.json`, `ConfettiRed.json`: spawn templates.
- `Games/BallField/Scripts/BallRoll.lua`: ball's visual orientation/mark.

To run another authored game, create a manifest with `title`, optional `controls`, and
`scene` (relative to the engine asset root), then run:
`Try2.exe --game Games/MyGame/game.json`. Windows Unicode manifest paths are accepted.
Scenes/scripts use the existing serializer and Lua API. Ordinary launch still opens the
editor engine; `--game` disables editor initialization and the free camera for the session.

Build Debug/Release x64 using Try2.sln before first launch. No separate Lua installation
is needed. `tests/RunBallFieldTests.ps1` runs the actual application/renderer with scripted
InputState, exercises pushing, a goal, kickoff, confetti spawn/removal and containment, then exits; it does not inject desktop keys.
