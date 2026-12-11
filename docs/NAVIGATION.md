# Navigation (pathfinding)

`engine/nav/` (namespace `ignis::nav`) is a tiled navigation mesh with A* queries, a steering crowd with local avoidance, and the scene components, editor panel and script API on top.
Try it: `ignis_run --scene samples/assets/nav_scene.json --cam 0,40,40 --look 0,0,0`, or the **Pathfinding Demo** sample project.

## Scene components

| Component | What it does |
|---|---|
| `NavMesh` | The bake volume (`size` box around the entity), agent shape for the bake (`agent_radius`, `agent_height`, `max_climb`, `max_slope`), `cell_size` / `cell_height` / `tile_cells`, which sources count (`use_terrain`, `use_colliders`, `use_render_meshes`, `collider_mask`), `area_cost[8]` (cost multiplier per area id), optional `file` (a baked `.ignisnav`). Set `rebuild` to 1 to bake again. Outputs: `ready`, `polygons`, `tiles`. |
| `NavAgent` | A walker. Set `move` = 1 and `destination`; the agent plans, walks, avoids others and writes the entity's `Transform` (position = its feet; yaw when `face_velocity` is on; -Z points along the motion). Tuning: `radius`, `height`, `speed`, `accel`, `stopping_distance`, `avoid`, `priority`, `area_include` / `area_exclude`, `turn_speed`. Outputs: `state` (Idle, Moving, Arrived, NoPath, OffMesh, Lost), `velocity`, `remaining`, `partial`. |
| `NavObstacle` | A box or cylinder that cuts a hole in the mesh (or repaints it with `area`). Moving or deleting it re-cuts only the tiles under it. |
| `NavArea` | A box (half extents x scale, oriented by the entity) that repaints the ground inside with an area id 1..31. `NavMesh.area_cost` and the agent's masks decide what it costs. |
| `NavLink` | An off-mesh link from the entity's position to `end` (jump, ladder, teleport); `bidirectional`, `radius`, `area`, `cost`. Agents cross it along an arc. |

The mesh is built from every `Terrain` (heightfield, live: sculpting re-bakes only the tiles under the brush) and the static `Collider`s (boxes, spheres and capsules as boxes, triangle meshes). Colliders on an entity that has a `Terrain` or a `NavAgent` are ignored.

## How the bake works

Triangles are rasterised into voxel columns per tile, filtered (slope, low obstacles, headroom), eroded by the agent radius, and merged into rectangles that follow the ground plane. Polygons are linked over edges and tile borders. Queries run on the polygons: A* with area costs, funnel string-pulling for the corner path, a polygon raycast, nearest point, random point. The mesh keeps a revision counter; agents re-plan when it changes. Dirty tiles (obstacles, areas, terrain edits) rebuild in a per-frame budget.

Baked meshes save to a compact, validated `.ignisnav` (`NavMesh::save` / `load`; the editor's *Save baked mesh*). Put the path in `NavMesh.file` to skip the bake at load time.

## Crowd

`Crowd` steers every agent: paths are planned within a per-update budget, agents slide along the mesh surface with limited acceleration, slow down on arrival, and avoid each other with ORCA (reciprocal velocity obstacles, spatial hash for neighbours; idle agents count as static and make the moving ones go round). Stuck or off-path agents re-plan; one pushed far from the mesh (or moved externally) is warped back.

## Scripts

Host functions (C header `include/ignis/script.h`, Rust methods on `Context`); they exist only if the host's `size` covers them (Rust: `has_nav_api`):

* `nav_path(start, end, filter) -> NavPath { points, complete }` (points are `Walk` / `LinkStart` / `LinkEnd`), `nav_nearest_point(p, extent)`, `nav_raycast(a, b, filter)`, `nav_random_point(centre, radius, seed)`.
* `nav_move_to(agent, dest)`, `nav_stop(agent)`, `nav_agent(agent) -> NavAgentInfo`.
* `nav_add_obstacle_box(centre, half, rotation)`, `nav_add_obstacle_cylinder(centre, radius, half_height)` -> handle, `nav_remove_obstacle(handle)`.

`NavFilter { include, exclude, cost[8] }` selects areas per query. Dynamic obstacles take effect on the next frame's tile rebuild.

## Editor

*View > Navigation* docks a panel: add a `NavMesh` volume, **Bake**, **Save baked mesh**, overlay toggles (polygons, links, obstacles, areas, agent paths), a start / goal path test between two selected entities (shows the length, polygon count and whether it is complete), and quick-add buttons for agent / obstacle / area / link. Play mode runs the agents (`Simulation`). `ignis_editor --nav-demo` opens a prepared scene.

## Limits

* Axis-aligned rectangle polygons (no overhangs inside one tile column beyond the span stack; layered floors are supported, tilted ground is merged only while it follows a plane).
* One mesh per world (one `NavMesh` volume); per-agent-size meshes need separate bakes.
* Erosion is brute force; large volumes with a small `cell_size` bake slowly. Use bigger cells or smaller volumes, and `.ignisnav` for shipping.
* The crowd is 2D (xz) avoidance; agents above each other on layered floors still avoid.
