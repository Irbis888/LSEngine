# Static navigation mesh

The optional navigation module builds a static tiled Recast/Detour navigation mesh from explicitly selected `MeshComponent` entities. It supports asynchronous tile baking, binary assets, Detour A* corridors, funnel-smoothed paths, area filters and costs, a Transform follower, editor debug drawing, and Lua queries.

## Build

Set the MSBuild property `LSEnableNavigation=true`. The default is `false`.

```powershell
msbuild "Chapter 9 Texturing/Try2/Try2.vcxproj" /p:Configuration=Debug /p:Platform=x64 /p:LSEnableNavigation=true
```

When the module is disabled, scene files containing navigation components are rejected with an explicit error. Existing scenes without navigation data remain compatible. The Lua `Nav` global is not installed in disabled builds.

Recast and Detour sources are vendored under `external/recastnavigation`. Their public types are private to the navigation implementation.

## Scene setup

Add one `NavMeshRegionComponent` to the scene. Configure world bounds, voxel and tile dimensions, agent profile, polygon/detail settings, query node capacity, area costs, asset path, and revision.

Add `NavMeshSourceComponent` to every mesh that participates in baking:

- `included=false` excludes the mesh.
- `area=1` is ordinary walkable geometry.
- `area=2` is water and has a higher default traversal cost.
- Values `3` through `15` are custom areas.

Only meshes with both `MeshComponent` and an included `NavMeshSourceComponent` are captured. Terrain, physics shapes, and unselected decorative meshes are not implicit navigation sources. Mesh CPU data must be ready before capture. World transforms, triangle winding, and negative scale are handled by the geometry snapshot.

An agent uses `NavAgentComponent` for area flags, per-area costs, projection extents, and path limits. Area flags use bit `1 << area`: walkable is `2`, water is `4`, and the default walkable-or-water mask is `6`.

`NavMeshFollowerComponent` is optional. It changes only `TransformComponent`, accelerates up to its speed limit, turns toward its waypoint, and does not move entities with a dynamic rigidbody. During movement it projects the current position onto the NavMesh, so ramps, stairs, and overlapping spiral levels update the entity's height instead of cutting a straight line between distant waypoints. Set `groundOffset` to the vertical distance from the NavMesh surface to the entity pivot; for a sphere this is usually its scaled radius. The follower uses only complete paths; partial, failed, cancelled, or stale paths stop it.

## Editor workflow

1. Open the Navigation panel and select the scene region.
2. Mark source meshes and their areas in the Inspector.
3. Configure the agent profile and region settings.
4. Select **Bake**. The previous published mesh remains usable during a rebuild.
5. Inspect polygons, tile bounds, sources, corridors, smoothed paths, and projection errors with the debug toggles.
6. Select **Save Asset** to write the configured `.lsnavmesh` file.

The scene loads its existing asset when ready. Loading constructs and validates a replacement before changing the active mesh. A failed load leaves the current mesh available. Saving uses an atomic file replacement.

## C++ API

`Navigation::NavigationSystem` provides:

- `BeginBake`, `CancelBake`, `GetBakeProgress`, `SaveAsset`, and `LoadAsset` for mesh preparation.
- `SetDestination` and `RequestPath` for queued entity queries. The returned request ID identifies the result.
- `Cancel` to stop an entity request.
- `GetPath(entity)` or `GetPath(requestId)` to inspect the latest result.
- `FindPath` for an immediate query without changing entity state.
- `FindNearestPoint` and `Raycast` for projection and visibility queries.

`PathResult::status` is `Pending`, `Complete`, `Partial`, `Failed`, or `Cancelled`. `waypoints` contains the funnel-smoothed route. `corridor` contains Detour polygon centers for diagnostics. Requested and projected endpoints are retained separately.

Lua and other update systems submit destinations before `NavigationSystem::Update`. The system publishes completed tiles, processes the configured query budget, and then advances followers.

## Lua API

The API is available only inside script callbacks:

```lua
local requestId = Nav.SetDestination(entity, Vec3(10, 0, 4))
local cancelled = Nav.Cancel(entity)
local status, latestRequestId, message = Nav.GetPathStatus(entity)
local entityPath = Nav.GetPath(entity)

local path = Nav.FindPath(start, goal, {
    allowedAreas = 6,
    searchExtents = Vec3(2, 4, 2),
    maxPathPolygons = 256,
    maxStraightPathPoints = 256,
    radius = 0.5,
    height = 2.0,
    areaCosts = {1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}
})
```

`Nav.SetDestination` returns a nonzero request ID or raises a Lua error for an invalid entity/request. `Nav.Cancel` returns whether the entity had a request. `Nav.GetPathStatus` returns `nil` when no request exists. `Nav.GetPath` returns `nil` in that case as well.

Both path-returning functions produce a table with:

- `status`, `error`, `requestId`, and `sceneGeneration`;
- `waypoints` and `corridor`, indexed arrays of `Vec3` values;
- `requestedStart`, `requestedGoal`, `projectedStart`, and `projectedGoal`;
- `hasProjectedStart` and `hasProjectedGoal`.

Projected endpoints are present only when their respective projection succeeded. `Nav.FindPath` returns a result table even when its status is `Failed`; inspect `status` and `error`.

## Demo

`Scenes/NavigationDemo.json` contains a floor, walls, a water passage, a ramp, straight steps, a 270-degree spiral staircase, an explicitly excluded decoration, and two scripted agents. The land agent climbs 16 spiral steps to the top surface at `Y=3.2`; its sphere pivot stays at `Y=3.6` because its `groundOffset` is `0.4`. The water-enabled agent uses the shorter water passage. Press **R** to request targets again or **C** to cancel.

```powershell
Try2.exe --play --project Samples.lsproject --scene Scenes/NavigationDemo.json
```

The checked-in `Assets/Navigation/NavigationDemo.lsnavmesh` lets Play and standalone runs use the same baked mesh without an editor rebuild.

## First-version limits

- One region per scene.
- Static tiled `dtNavMesh`; moving source geometry requires a rebake.
- No `DetourCrowd`, `DetourTileCache`, dynamic obstacles, off-mesh links, or world streaming.
- The follower is a simple Transform controller, not a physics or animation controller.
- Call navigation and Lua scene APIs from the main thread. Bake workers own immutable geometry snapshots and never retain Lua references.
- An asset stores its region revision and geometry fingerprint. The scene loader rejects a revision mismatch; changing selected geometry still requires an explicit rebake.
