# Brushes

Brushes are convex solids for blocking out levels, like the brushes in classic level editors. Each brush **adds** solid space or
**subtracts** it, so a room is a box with a smaller box cut out of it, and a door is one more subtraction through a wall. The engine
runs constructive solid geometry (CSG) over all brushes in a scene. It keeps only the faces you can see, makes a mesh for each brush,
and gives it a static collider.

Code: `engine/brush/` (`brush.h`: data, shapes, CSG; `brush_scene.h`: the component and the `BrushSystem`). Test: `tests/test_brush.cpp` (ctest `brush`).

## The `Brush` component

A brush is up to 32 planes in the entity's local space. A plane is an outward unit normal and a distance: points `p` on the plane satisfy
`dot(n, p) == d`, and the inside of the brush is where `dot(n, p) < d` for every plane. The entity's `Transform` places, rotates and scales it.

| Field | Meaning |
|---|---|
| `face_count` | planes in use (4..32) |
| `op` | 0 add, 1 subtract |
| `order` | CSG order: lower first; ties go by entity index. A subtraction only carves brushes that come before it, so an add after it fills the hole again. |
| `collide` | 1: the brush's visible faces become a static mesh collider (default) |
| `planes` | 32 x (nx, ny, nz, d) |
| `materials` | per face: an index into the scene's materials. `4294967295` (no asset), or an index past the end, uses the default grey grid material. |
| `uv` | per face: shift u, shift v (in repeats), scale u, scale v (metres per repeat; 0 means 1), rotation (degrees) |

Texture coordinates are projected from the face's main axis in the brush's local space. Floors and ceilings take x across and z along.
Walls take the horizontal axis to the right as seen from outside, and v runs downward. So the texture is aligned to the world while
the brush is not rotated, and it moves with the brush.

Shapes (C++, `brush.h`): `make_box`, `make_wedge` (a ramp), `make_cylinder` (3..30 sides), `make_cone` (a cone or pyramid), and
`make_stairs` (one box per step, because stairs are not convex). `spawn_brushes` adds a set of brushes to a world. `add_face` appends a
plane. `face_polygon`, `brush_valid` and `brush_bounds` read the shape back. A brush with fewer than four real faces, an open side or
no volume is ignored.

In a scene file:

```json
{ "components": { "Name": { "text": "room" }, "Transform": { "position": [0, 1.75, 0] },
  "Brush": { "face_count": 6, "op": 1, "order": 1,
             "planes": [1,0,0,3.5, -1,0,0,3.5, 0,1,0,1.75, 0,-1,0,1.75, 0,0,1,2.5, 0,0,-1,2.5, 0,0,0,0, ...] } } }
```

## How the CSG works

For each face of each brush, the system:

1. Cuts the face polygon against every other brush it overlaps, into pieces that are each wholly inside or wholly outside that brush.
2. Keeps a piece when the space just behind it is solid and the space just in front of it is empty. Solid means the result of folding
   all brushes in order: each add marks the point solid and each subtract marks it empty. A subtraction's faces point into the hole it
   cuts.
3. Shows a face only once when two brushes have faces on the same spot, facing the same way: the later brush keeps it. Faces that touch
   back to back are both hidden.

The surviving pieces become triangle fans in the brush's local space, with flat normals and one submesh per material.

## `BrushSystem`

`ignis_run` and the editor run it every frame, after the world matrices exist.

* It rebuilds only what changed. When a brush is added, removed, moved or edited, that brush and every brush whose bounds touch its old
  or new bounds are rebuilt.
* Each brush gets a generated child entity, `BrushSurface`, with a `MeshRenderer`. These child entities are never saved. The mesh slot
  is reused on rebuilds (`revision` / `layout_revision` bumps), so renderers re-upload it in place. A brush with nothing visible keeps
  its child with no mesh.
* Given a `PhysicsWorld` (as in `ignis_run`), a brush with `collide` gets a `Collider` with shape Mesh on the brush entity itself, built
  from its visible faces. A subtraction gets one too, for the walls of its hole. If the entity already has a collider, it keeps its
  layer, mask and trigger. Physics places colliders by the entity's local `Transform`, so keep brushes that collide at the top level of
  the scene.
* `detach` takes the generated meshes, material and texture off the end of the asset lists, as the terrain systems do before an import.
  `reset` forgets everything.
* `stats()` counts brushes, rebuilt brushes, surfaces, triangles and colliders, and gives the CSG's own counts.

## In the editor

![the brush tool with a room cut out of a block, and the face inspector](images/editor-brush.png)

The **Brush** tool (hammer icon on the tool strip, Shift+B) is for blockout.

* **Drawing.** Drag on any surface (or the ground) to draw a footprint; releasing makes a brush of the shape chosen in the bar. An add
  brush rises from the surface and a subtract brush digs into it; Shift flips the direction. The footprint snaps to the bar's grid
  (0.125 to 4 m); Ctrl turns the snap off. Each piece sits centred on its own entity and goes after every existing brush in the CSG order.
* **The bar** along the top of the viewport: shape (box, wedge, cylinder, cone, stairs), Add / Subtract, height, grid, and the sides of a
  cylinder or cone or the steps of a stair.
* **Picking and resizing.** Clicking a brush selects it and the face under the cursor. The selected brush shows its outline, the selected
  face filled, and a square handle on every face. Dragging a handle moves that face along its normal (snapped to the grid, Ctrl for free)
  as one undo step; a move that would make the brush invalid or lose a face is refused. Brushes are picked by their whole volume, so a
  subtract brush (outlined in orange) can be clicked though it draws nothing itself.
* **Inspector.** The `Brush` component shows the operation, the CSG order, `collide`, the size, and **Fit textures (all faces)** /
  **World-aligned (all)**. Below that, pick a face (or click it in the viewport) to set its material, texture shift, scale (metres per
  tile) and rotation, with **Fit** (one tile across the face), **Reset**, **Rotate 90** and **To all faces**.
* **Create > Brush** adds any shape, plain or as a subtraction, as a 4 x 3 x 4 m brush in front of the camera.
* **Simulate** gives brushes with `collide` their colliders, so bodies rest on them and fall through the holes.

Hidden brushes hide their surfaces. `--brush-demo` builds a block with a room and a door cut out, moves a face, undoes and redoes it,
sets a material, saves and reopens the scene, and drops a crate on the floor; the `editor_brush_*` CTests check its numbers, and
`editor_tool_brush_*` checks drawing a box.

### Editing corners, edges and cuts

The bar's first buttons pick what the Brush tool edits: **Faces** (above), **Vertices**, **Edges** and **Clip**.

* **Vertices / Edges.** The selected brush shows a dot on every corner (or the middle of every edge). Click one to pick it, Shift+click
  to add more, and drag to move them. The drag runs on a plane facing the camera's main axis (top view: the ground; side views: upright),
  snapped to the grid, Ctrl for free. The brush is rebuilt as the convex hull of its moved corners, so a corner pulled up on a box
  splits its top into two faces. A move that would fold a corner inside the rest (a concave shape) or flatten the brush is refused.
  Faces keep their material and alignment; a new face takes the look of the old face nearest to it.
* **Extrude.** In Faces mode, Shift+drag a face's handle to pull a new brush out of that face (same cross-section, same face looks),
  or type an amount in the inspector and press **Extrude face**. The new brush sits centred on its own entity next to the source in the CSG
  order, and is selected.
* **Clip.** Drag a line across the viewport: the cut is the plane through that line along the view direction. The preview shows the
  part kept in orange and the other in blue. Tab cycles what to keep (both, the back, the front), Enter or **Cut** applies, Esc cancels.
  Keeping both splits the brush into two entities.
* **Convert to static mesh** (inspector, with brushes selected; the project must be saved): bakes the selected brushes, with their CSG
  applied, into one glTF file under `<project>/meshes/`, imports it as a normal mesh entity at the brushes' place, and deletes the brushes.
  Materials and textures are carried over (textures as embedded PNG). One undo step brings the brushes back; the file stays.

The library functions behind these are in `engine/brush/brush.h`: `brush_vertices`, `brush_edges`, `brush_from_points`,
`move_vertices`, `extrude_face`, `clip_brush`, `compact_brush`; `bake_brushes` (brush_scene.h) and `gltf::write_mesh_gltf`
(`engine/asset/gltf_write.h`) do the conversion. `--brush-mode vertices|edges|clip` starts the tool in a mode;
`editor_tool_brush_vertex_*` and `editor_tool_brush_clip_*` drag a corner and a cut line, and `--brush-demo` (with `--brush-save`)
also moves an edge, extrudes, clips, undoes, converts and undoes again.

## Visibility (BSP, portals, PVS)

![the portal view in room A: the camera's leaf in yellow, portals it sees in green, hidden ones in red](images/editor-bsp.png)

Brush levels get visibility culling in the Quake style (`engine/brush/bsp.h`):

1. **Tree.** The visible faces of all brushes (after CSG) split space into a BSP tree. Splitting planes are picked from the faces of each node (the most
   common planes are scored: fewer cuts, a balanced split, axis-aligned planes preferred), and the tree stops when no face crosses a node. So every leaf is a
   convex cell that is wholly solid or wholly empty; a point inside it decides which (the last brush in CSG order holding it). The tree covers the brushes'
   bounds plus 1 m.
2. **Portals.** Each split leaves a polygon on its plane, clipped to the node's cell and cut again as the cells below split; where two empty leaves meet,
   the piece between them is a portal. Leaves joined by portals form **areas**; an area with a leaf on the edge of the tree's box is open to the outside
   (it **leaks**).
3. **PVS.** For every empty leaf of a sealed area, a portal flow follows each chain of portals out of it and clips every next portal by the separating
   planes of the first portal and the last one crossed. A leaf is in the potentially visible set when some line from the start leaf gets through every portal
   on the way. The test errs towards "visible" (1 mm of slack, seeing is made mutual), so nothing that can be seen is ever culled. A leaf in a leaking area
   sees the whole area (the space outside the tree is not a convex cell, so portals cannot judge it), and a leaf whose flow takes too long (`vis_budget`)
   falls back to its area too.
4. **Culling.** `PvsCulling` is an `OcclusionCuller` (docs/OCCLUSION.md): it finds the camera's leaf and drops every opaque and blended draw item whose world
   bounds touch no leaf in its PVS. Items poking out of the tree's box, skinned items, and everything when the camera is outside the box or inside solid space,
   are kept.

```cpp
auto tree = std::make_shared<brush::BspTree>();
brush::build_world_bsp(world, tree.get());     // every Brush entity, in CSG order
brush::PvsCulling pvs(tree);
SceneRenderOptions ro;  ro.occlusion = &pvs;   // or first in an OcclusionPipeline
```

The culling works per draw item, so it pays off for things inside rooms: the walls a subtraction carves out, props and other meshes. A level built as one
big block with rooms cut out still draws the block's outside faces as one item. To get culling, seal the level: an area that opens to the outside (a door
in an outer wall) sees all of itself, though separate sealed areas still hide each other. `brushes_signature()` changes with any brush edit or move.

* **ignis_run** builds the tree when a scene has brushes and rebuilds it when they change; `--no-pvs` (or project setting `rendering.pvs`) turns it off.
  The headless summary prints a `pvs:` line (leaves, portals, areas, leaks, build time, the camera's leaf, how many draws were culled).
* **Editor**: View > **BSP visibility** turns on **Cull with the PVS** for the viewport and **Show portals** (the camera's leaf in yellow, portals it sees in
  green, the rest in red), with the tree's numbers. The tree is rebuilt whenever the brushes change while either is on. `--pvs` / `--show-portals` turn them on
  from the command line.
* `samples/assets/bsp_scene.json`: two rooms joined by a U-shaped corridor in a sealed block. From room A, room B and its pillar are culled and the picture
  is the same as without culling (`run_bsp_*`, `editor_pvs_*`). `test_bsp` checks the straight and U-shaped corridors, a leak, separate sealed rooms, the
  culler, and a 5 x 5 grid of rooms where every clear line between two random points must be in the PVS.

Typical cost: the 5 x 5 grid (720 faces, 280 nodes, 260 portals) builds in about 4 ms and its PVS in about 50 ms; the Brush Keep sample (23 brushes,
106 leaves, 151 portals) in about 70 ms all told. Before the flow, every portal gets the set of leaves a line through it could reach at all (a flood
through each portal partly in front of it, which it partly lies behind); the flow intersects the sets of the portals it crosses and stops a chain as
soon as nothing is left in the set that the leaf does not see already. Big open rooms broken up by many small brushes cost the most: round pillars
(a dozen faces each) in the sample's hall make it build three to four times slower than square ones.

## Scripts

Scripts (C and Rust, docs/SCRIPTING.md) can make brushes and ask the BSP tree what can be seen from where. The tree is the one `ignis_run` culls with:
it is built on the first call and again after any brush changes, so a script that adds or removes a brush pays one rebuild, at the next query or frame.

| C (`IgnisHost`) | Rust (`Context`) | |
|---|---|---|
| `brush_spawn(shape, min, max, op, out, max_out)` | `brush_spawn(shape, min, max, subtract) -> Vec<Entity>` | Adds a box, wedge, cylinder, cone or stairs filling a world box (stairs: one brush per step, 8 steps, up along +x), each an entity at its centre, after every brush in CSG order. Returns how many it made; 0 for bad arguments. Destroy the entities to remove them. |
| `brush_info(brush, out)` | `brush_info(e) -> Option<BrushInfo>` | Face count, operation (0 add, 1 subtract), CSG order, collide flag and world bounds. |
| `brush_set_material(brush, face, material)` | `brush_set_material(e, face, material)` | One face, or every face (`0xFFFFFFFF` / `None`); `IGNIS_NO_ASSET` / `None` is the grey grid. The faces a subtractive brush carves are its own faces, so painting a room's brush paints its walls, floor and ceiling. A box's faces are +x, -x, +y, -y, +z, -z: a room's floor is face 3. |
| `bsp_info(out)` | `bsp_info() -> Option<BspInfo>` | Leaves (empty / solid), portals, areas (leaked), the tree's box, the mean number of leaves an empty leaf sees, and the last build time. 0 / `None` with no brushes. |
| `bsp_locate(p, out)` | `bsp_locate(p) -> Option<BspPoint>` | The leaf at a point: solid or not, its area, how many leaves it sees, whether its area leaks. |
| `bsp_can_see(from, to)` | `bsp_can_see(from, to) -> bool` | Whether the PVS lets anything at `to` be seen from `from`. |
| `bsp_box_visible(from, min, max)` | `bsp_box_visible(from, min, max) -> bool` | The same for a world box. |

`bsp_can_see` answers the question the renderer's culling asks: it is false only when nothing at `to` can be seen from `from` (sealed apart, no line through the
portals, or either point inside solid). It errs towards true, ignores entities (a crate in the way is not a wall), and is true when it cannot tell: no
brushes, a point outside the tree's box, or a host older than these calls. Use it to skip work for what is surely out of sight (sounds, AI that only needs to
run while it could be seen, effects), and a physics ray (`raycast`) when you need a real line of sight.

```rust
let gate = ctx.brush_spawn(BrushShape::Box, [-14.5, -0.5, -2.5], [-13.5, 4.5, 2.5], false);   // a slab across the corridor
let _ = ctx.brush_set_material(gate[0], None, Some(iron));
if !ctx.bsp_can_see(hall, west_chamber) { ctx.log("sealed"); }
let _ = ctx.world.despawn(gate[0]);                                                              // open again
```

A brush must seal an opening to change what the PVS says: a slab that leaves a gap round its edges, however thin, keeps the rooms joined. Make it a little
bigger than the opening, as the sample's gate is. `test_brush_host` checks all of it on two rooms that a corridor and a gate brush join and part.

### Sample: Brush Keep

![the Brush Keep's hall: square pillars, the stairs up to the gallery, the corridor west and the gate across it](images/brush-keep.png)

`samples/projects/brush-keep` is a keep carved out of one solid block: a hall with four pillars and stairs up to a gallery, a corridor west to a
chamber with a ramp, a corridor east to a crypt with two tombs and a brazier, all built from brushes (`tools/make_brush_keep.py` writes
`scenes/main.json`). Its Rust script paints the floors (one face of each room's brush), tours the camera through the keep, and shuts a gate brush
across the west corridor that opens when the camera comes near and shuts behind it; the log says each time whether the hall can see the west chamber.
Three watchers glow while the PVS says they could see the camera. G locks the gate, Space stops the tour.

## Limits

* T-junctions are not fixed. Where a face was cut, the edges of the neighbouring pieces may not share vertices, so a pixel-wide crack
  can show at some angles.
* Each rebuild re-runs the CSG over the touching brushes, which is fine for blockout-sized levels (hundreds of brushes). The mesh is not
  merged into larger polygons.
* Vertex editing keeps brushes convex: there is no way to make a concave brush, only to build one from several.
* Converting to a static mesh writes a new file each time (a numeric suffix is added); the file is not deleted on undo.
* The PVS is built at load and after edits (a script's brushes included), not saved, and on the main thread: a big level pays its build time on load
  and a brush change stalls a frame for as long. Detail brushes (that should not split the tree) and area portals (doors that close without a
  rebuild) are not supported yet: a script can shut a door with a brush, as Brush Keep does, at the cost of a rebuild.
