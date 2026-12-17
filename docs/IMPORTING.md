# Importing

Models (`.gltf` / `.glb`) come into a project through the editor: **File > Import glTF**, a double-click or a drag from the Assets panel, or a
file dragged onto the editor window from the desktop. This page covers how a model is turned into engine assets (its **import settings**),
what happens when the file changes (**reimport**), and **drag and drop**.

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
| `.gltf`, `.glb` | Imported, its root placed on the surface under the pointer (or in front of the camera when dropped off the viewport). |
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
`editor_watch_*` CTests use them; `test_import_settings` covers the settings, the JSON and the document's reimport.
