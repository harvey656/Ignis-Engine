# Importing

Models (glTF `.gltf` / `.glb`, FBX `.fbx` and Wavefront `.obj` with its `.mtl`) come into a project through the editor: **File > Import
Model**, a double-click or a drag from the Assets panel, or a file dragged onto the editor window from the desktop. This page covers the
**FBX and OBJ** support, how a model is turned into engine assets (its **import settings**), what happens when the file changes
(**reimport**), and **drag and drop**.

## FBX and OBJ

FBX (binary and ASCII, 6.x and 7.x) and OBJ/MTL files are read with [ufbx](https://github.com/ufbx/ufbx) (v0.25.0, MIT; fetched at configure
time) and converted into the same in-memory model as a glTF file (`load_fbx_obj_file` in `asset/fbx_obj.h`), so everything downstream
(import settings, reimport, thumbnails, animation preview, scripts, projects) works the same. `load_model` picks the reader by extension.

What comes in:

| | FBX | OBJ |
|---|---|---|
| Units and axes | converted to metres, Y up, right-handed: the units are baked into the vertices, node positions and animation; the axis change stays on the top-level nodes as a rotation (so a Z-up file's root entities show a -90° X rotation, as in other engines) | taken as metres, Y up (OBJ has no units); use the import settings' scale and up axis if the file was made otherwise |
| Meshes | polygons triangulated, one primitive per material, positions, normals (generated smooth when missing), two UV sets, vertex colours; identical corners welded | the same; one mesh per object |
| Materials | Phong / Lambert and the PBR models (Maya Standard Surface, 3ds Max Physical, Blender's Principled export): base colour and its map, metallic, roughness, emission and its map, normal map, occlusion map, opacity (below 1 blends) | `Kd`, `map_Kd`, `Ke`, `map_Ke`, `d`, `map_Bump` (read as a normal map), and the PBR extension `Pm`, `Pr` |
| Textures | embedded ones, else the file path as written, else that path next to the model, else just the file name next to the model; a missing texture is a warning | `map_*` paths, found the same way |
| Skins | the first skin of each mesh; the four strongest bones per vertex, renormalised; bind matrices from the clusters | - |
| Blend shapes | each channel becomes a morph target with its default weight | - |
| Animation | every animation stack becomes a clip, sampled by ufbx into linear translation / rotation / scale keys (so FBX's own interpolation, pivots and Euler orders are honoured) | - |
| Cameras, lights | perspective and orthographic cameras; point, spot and directional lights (FBX intensity 100 = 1) | - |

Not imported (a warning says so where the file has it): blend shape animation, in-between shapes (only the last shape is used), a second skin
on one mesh, UV sets past the second, separate roughness / metalness / opacity maps (their values are used), texture UV transforms, layered
and procedural textures (only their first file), NURBS, lines and points, area lights (they come in as point lights). An unreadable file
fails the import with ufbx's message, which includes the file name.

The samples in `samples/assets/import` (written by `tools/make_import_samples.py`) are a Z-up, centimetre `tentacle.fbx` (a skinned tube with
three bones, a blend shape, a texture found by its relative name, a light, a camera and a "Bend" animation) and `crate.obj` / `crate.mtl` with
two materials. FBX and OBJ files are already converted to Y up, so leave the import settings' *Up axis* at Y for them
(unless an OBJ was exported Z-up).

## Import settings

Every model can have a small JSON file next to it, `<file>.import.json` (a *sidecar*), that says how it is imported. A model without one
imports with the defaults, exactly as the file says. Edit it in the editor: right-click the model in the Assets panel, **Import settings...**

| Setting | Key | Default | What it does |
|---|---|---|---|
| Scale | `scale` | `1` | Uniform scale baked into the vertices, node translations, animation, skins, cameras and light ranges. The buttons set centimetres (`0.01`), inches (`0.0254`) and 1. The entities get no scale of their own. |
| Up axis | `up_axis` | `"y"` | `"z"` for files exported Z-up (Blender or 3ds Max without the glTF conversion): the root nodes (and their animation) are turned so +Z becomes +Y. |
| Normals | `normals` | `"import"` | `"smooth"` recomputes normals weighted by corner angle and welded by position (smooth across UV seams); `"flat"` gives every triangle its own corners. Either drops the tangents (the renderer derives them). |
| Flip V | `flip_v` | `false` | `v` becomes `1 - v` on both UV sets, for textures authored upside down. |
| Materials and textures | `materials` | `true` | Off: every primitive uses the default material and no images are loaded. |
| Animations | `animations` | `true` | Off: the clips are dropped. |
| Cameras and lights | `cameras_lights` | `true` | Off: the file's cameras and `KHR_lights_punctual` lights are dropped. |

```json
{ "format": "ignis-import", "version": 1, "scale": 0.01, "up_axis": "z", "flip_v": false, "normals": "smooth",
  "materials": true, "animations": true, "cameras_lights": true }
```

Missing keys keep their defaults. A malformed sidecar is reported (Console, or the `warning` of `load_model`) and the model imports with the
defaults. **Apply** writes the sidecar and reimports the model when it is in the scene; choosing the defaults removes the sidecar. Because the
settings live next to the file, everything that loads the model gets the same result: the editor, reimports, thumbnails, the animation
preview and scripts loading models at run time (the script host's `load_gltf`, prefab spawning). In C++, `load_model(path)` (`asset/import_settings.h`)
is `gltf::load_file` with the sidecar applied; `apply_import_settings` applies settings to an asset already loaded.

## Reimport

A model already in the project is **reimported** when it changes: the editor looks at each imported file, and its sidecar, about once a
second and reimports what changed (Preferences > Appearance > *Reimport models when they change on disk*; on by default). Right-click a model
in the Assets panel for **Reimport** by hand. The Console says what came in (`reimported cubes.gltf: 2 meshes, 3 materials, 1 textures`).

A reimport replaces the model's meshes, materials and textures **in place**: the entities made from it keep pointing at the same slots, so
their transforms, components and parents are untouched (the node hierarchy is not rebuilt; a node added to the file appears the next time
the model is imported, not on the existing instance). Material edits made in the Materials panel are kept field by field: what you changed
wins, what you did not follows the file.

Each import owns a run of slots, as many of each kind as the file had when it was first imported (projects store them as `mesh_slots`,
`material_slots` and `texture_slots`).

* **Fewer** meshes, materials or textures than slots: the spare slots get placeholders (an empty mesh, the default material, a white texel),
  so nothing that points at them breaks.
* **More**: the run grows when the model is the last import and nothing follows it in the tables; otherwise the extra ones are left out, with
  a warning (import the file again to get a fresh, larger run). References past the run fall back to the default material and no texture.

Opening a project reads each model with its sidecar and keeps its saved slot counts the same way.

## Drag and drop

Files dragged onto the editor window from the desktop (or Explorer, Finder) are handled at the next frame, by type:

| File | What happens |
|---|---|
| `.gltf`, `.glb`, `.fbx`, `.obj` | Imported, its root placed on the surface under the pointer (or in front of the camera when dropped off the viewport). |
| `.prefab` | An instance placed the same way. |
| `.hdr` | Becomes the environment map. |
| `.ignis` | Opens the project (asking to save first). |
| anything else | What double-clicking it in the Assets panel does (sounds play, effects and UI files open). |

Dragging a model from the Assets panel into the viewport also places it where it is let go.

## Testing hooks

`ignis_editor --headless-ui OUT.png` takes `--drop FILE[@X,Y]` (repeatable; handled at frame 3 as if dropped at window pixel X,Y),
`--reimport-demo SCALE` (the first import's settings get that scale through the Import settings window's Apply at frame 5) and `--watch-demo
SCALE` (the sidecar is written behind the editor's back at frame 5, and the watcher must notice; give it `--frames 90`). Each prints an
`import:` line with the imports, drops, reimports and the first model's slots, scale and height. The `editor_drop_*`, `editor_reimport_*` and
`editor_watch_*` CTests use them, and `editor_import_fbx_obj_*` drops the FBX and OBJ samples; `test_import_settings` covers the settings,
the JSON and the document's reimport, and `test_fbx_obj` the FBX / OBJ conversion (units, axes, skin bind pose, blend shape, animation,
materials, texture search) plus corrupted copies of both samples.
