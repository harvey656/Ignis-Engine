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

## Limits

* T-junctions are not fixed. Where a face was cut, the edges of the neighbouring pieces may not share vertices, so a pixel-wide crack
  can show at some angles.
* Each rebuild re-runs the CSG over the touching brushes, which is fine for blockout-sized levels (hundreds of brushes). The mesh is not
  merged into larger polygons.
* Vertex editing keeps brushes convex: there is no way to make a concave brush, only to build one from several.
* Converting to a static mesh writes a new file each time (a numeric suffix is added); the file is not deleted on undo.
* BSP visibility culling is a later stage.
