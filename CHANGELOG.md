# Changelog

The engine (tags `vX.Y.Z`) and the launcher (tags `launcher-vX.Y.Z`) are released separately; see [docs/LAUNCHER.md](docs/LAUNCHER.md#releasing).
Every version so far is verified on software rasterisers only (Mesa lavapipe, WARP); see [docs/LIMITATIONS.md](docs/LIMITATIONS.md).

## Engine

### 0.3.0 (2026-12-18)

Shaders, materials, scripting and light. Both renderers now share one set of **HLSL shaders** compiled by DXC, with hot reload and
per-project overrides. **Material graphs** build materials from nodes in the editor, with instances and parameters that scripts can
set. **Visual scripting** writes gameplay as node graphs with no code, and the editor runs and debugs them. **Lumina GI** gives
dynamic global illumination from probes: bounced light, rough reflections, cascades that follow the camera over open worlds, quality
levels, an editor panel with a probe view and script calls. Projects from 0.1.4 open unchanged.

![the Lumina Room sample: a lamp lights red and green walls whose colour bounces onto the floor and ceiling](docs/images/gi-room.png)

* Editor: the title bar shows the project's name; a project not saved yet no longer also says "Saved"; sky, wind, player and GI
  entities have their own icons in the hierarchy; the Lumina GI panel's stats wrap instead of running off the panel.
* Samples: every sample project now asks for engine 0.3.0. New samples: Graph Playground (visual scripts only) and Lumina Room
  (global illumination).

- Shader pipeline, stage 1: `ShaderCompiler` compiles HLSL with the DirectX Shader Compiler (DXC) to SPIR-V and DXIL, loaded at
  run time and shipped next to the executables. The renderers move to shared HLSL in the next stages; see
  [docs/SHADERS.md](docs/SHADERS.md).
- Shader pipeline, stage 2: the Vulkan renderer's shaders are HLSL (`shaders/*.hlsl`, shared headers `ignis.hlsli` and
  `vertex_common.hlsli`) compiled by DXC to SPIR-V at build time. GLSL and glslang are gone; building the Vulkan path now needs
  `dxc` instead of `glslangValidator`. Pictures are unchanged.
- Shader pipeline, stage 3: the Direct3D 12 renderer uses the same files, compiled to DXIL (shader model 6.0) at build time, instead
  of its own copies compiled by FXC at start-up. One source for both backends; D3D12 builds now need `dxc` too.
- Shader pipeline, stage 4: shaders hot reload. Save a shader and `ignis_run` or the editor recompiles it and rebuilds the pipelines
  (errors keep the last good shader). A project's `shaders/` folder (or `ignis_run --shaders DIR`) overrides engine shaders by file
  name, compiled at start and cached in `.cache/shaders`. The editor has *Edit > Reload Shaders*; packages ship the HLSL sources in
  `shaders/`.
- Material graphs, stage 1: node graphs for materials (`render/material_graph.h`, `.igmat` files): about 50 node types (textures,
  parameters, math, vectors, UV / time / world inputs, panner, fresnel, noise, normal blending) compiled to HLSL that plugs into the
  mesh pixel shader, with type checking and errors per node. The renderers and the editor's graph editor come next; see
  [docs/MATERIALS.md](docs/MATERIALS.md).
- Material graphs, stage 2: both renderers draw graph materials (`SceneAssets::material_graphs`, `MaterialData::graph` and
  `graph_params`): pipelines per graph, built on first use and when the graph changes; per-material parameter blocks that change without
  rebuilding; cut-out graphs also in shadows and the depth pre-pass. `SceneRenderOptions::time` feeds the Time node.
- Material graphs, stage 3: the editor's Material Graph workspace is a node editor: add nodes by category or search, link pins, edit
  properties and input values, errors shown on their nodes, its own undo history. Edits recompile at once and the viewport shows the
  result live. Graphs are saved as `.igmat` files listed in the project, and assigned to materials from the panel (undoable).
- Material graphs, stage 4: material instances. Every material that uses a graph keeps its own parameter values and texture files
  (`set_graph_param`, `set_graph_texture`), edited in the Materials panel (undoable, saved by name in the project) and changed without
  recompiling. Texture parameters load their images (`GraphTextures`). Scripts load graphs and drive instances (`material_graph_load`,
  `material_set_graph`, `material_set_param`, `material_get_param`, `material_set_texture`; Rust `ctx.material_*`); new example
  `bindings/rust/examples/glow`. See [docs/MATERIALS.md](docs/MATERIALS.md#instances).
- Visual scripting, stage 1: script graphs (`engine/script_graph`, `.igscript` files), Blueprint-style node graphs with exec and data
  pins. Events (Start, Update, custom events), flow (Branch, Sequence, ForLoop, WhileLoop, DoOnce, FlipFlop, Gate, Delay), variables,
  math on Int/Float/Vec3, logic, vectors and text; a type-checking compiler with errors per node, and an interpreter with a step limit
  and deterministic random numbers. Hosts add nodes with `register_node`. The runtime, engine nodes and the editor follow; see
  [docs/VISUAL_SCRIPTING.md](docs/VISUAL_SCRIPTING.md).
- Visual scripting, stage 2: the `ScriptGraph` component runs a graph on its entity in `ignis_run` and the editor's Play, with or without a
  script plugin (`GraphSystem`, `ScriptRuntime::graphs()`). Engine nodes for transforms, entities (find, spawn prefabs, destroy, events
  between entities), input actions and keys, physics (impulses, velocity, raycasts, characters), triggers (TriggerEnter / TriggerExit),
  sound, effects, UI text and the sky. Graphs hot reload; a version with errors keeps the last good one running.
- Visual scripting, stage 3: the Scripting workspace's Script Graph panel. Build graphs on a node canvas (searchable node menu, links
  checked as you drag, undo), edit variables and node values, see compile errors on their nodes, and give the selection a ScriptGraph with
  one click. During Play the nodes an entity's graph runs light up and its variables show live values; saving reloads the running game.
  See [docs/VISUAL_SCRIPTING.md](docs/VISUAL_SCRIPTING.md#the-editor).
- Visual scripting, stage 4: functions (FunctionEntry / FunctionReturn / CallFunction, with parameters and results, recursion,
  `Instance::call`) with a Functions list in the editor; new nodes MapRange, Sign, Ceil, Tan, Atan2, RandomBool, SpawnShape and
  AddShape; and the Graph Playground sample project, made of graphs only. See
  [docs/VISUAL_SCRIPTING.md](docs/VISUAL_SCRIPTING.md#functions).
- Lumina GI, stage 1: the core of dynamic global illumination (`gi/gi.h`): a CPU ray tracer over the scene's triangles (a BVH),
  and a volume of irradiance probes that trace it, shade what they hit with the lights, the sky and their own previous values (light
  bounces on), and keep octahedral irradiance and distance maps; surfaces blend the probes around them with visibility weighting, so
  light does not leak through walls. The renderers use it from stage 2; see [docs/GLOBAL_ILLUMINATION.md](docs/GLOBAL_ILLUMINATION.md).
- Lumina GI, stage 2: the renderers use it. A `GiVolume` component places a probe volume; `GiSystem` gathers meshes, materials,
  lights and the sky, updates the probes on the job system and passes the atlases to Vulkan and Direct3D 12, whose mesh and particle
  shaders take their diffuse ambient light from the probes. Runs in `ignis_run` (`--no-gi` to turn it off) and the editor viewport;
  Cornell box sample in `samples/assets/gi`. Spot lights in the GI tracer now use the renderer's cone falloff.
- Lumina GI, stage 3: open worlds. `GiVolume` gains `cascades` (up to 4 nested levels of doubling spacing, blended without seams),
  `follow_camera` (levels scroll with the camera by whole cells, keeping the probes still in range), `relocate` (probes move out of walls
  and away from surfaces) and `budget_ms` (probes per frame adapt to a time budget). New and moved probes are traced first. Terrains are
  traced as a coarse height grid around the camera (`TerrainSystem::surface_at`), only meshes near the camera are gathered, and only the
  probes that changed are converted for upload. The open-world sample uses three levels.
- Lumina GI, stage 5: editor, scripts and a sample. The editor's **Lumina GI** panel (Lighting workspace) shows the volume's stats,
  rebuilds the probes and sets the project's GI switch and quality; *Show probes* draws the probes in the viewport coloured by
  their light; *Create > GI volume* adds a volume sized to the scene. Scripts get `gi_info`, `gi_sample`, `gi_set_quality` and
  `gi_reset` (C `IgnisHost`, Rust `Host`). New sample project `lumina-room`: a graph-built room with a swinging lamp. See
  [docs/GLOBAL_ILLUMINATION.md](docs/GLOBAL_ILLUMINATION.md#editor).
- Lumina GI, stage 4: reflections and quality. Rough surfaces inside a volume reflect the probes' light along the reflection vector,
  and sky reflections dim where the probes see less light than the sky gives (no more sky reflected indoors); `GiVolume::reflections`
  turns both off. GI quality (Low, Medium, High, Epic) scales rays, probes per frame and levels: project settings Effects > Lumina GI /
  GI quality, `ignis_run --gi-quality=`, `GiSystem::set_quality`.
- Physics: a frame without a physics step no longer reports the previous step's trigger events again (scripts saw them twice).

### 0.1.4 (2026-12-18)

Ready to start an **open-world game**. A `CharacterController` walks a capsule over terrain, meshes and brushes (slopes, steps, jumping, first-
and third-person cameras that do not go through walls), driven by WASD and the mouse in `ignis_run` and the editor's Play, or by scripts.
Terrains can blend up to **eight tiling texture layers** (albedo + normal, triplanar) instead of one baked image, painted with the brush. The
new **Open World** sample puts it together: a 2 km valley with six layers, lakes, forests, sky and weather, a third-person player and a script to
start the game in. Projects from 0.1.3 open unchanged.

![the Open World sample: the third-person player on a lake shore, with layered terrain, forests and clouds](docs/images/open-world.png)

* Samples: every sample project now asks for engine 0.1.4.
* Editor: opening a scene that has camera bookmarks puts the camera at the first one.
* **Character controller** ([docs/CHARACTER.md](docs/CHARACTER.md)): a `CharacterController` component walks a capsule over terrain, meshes,
  brushes and other colliders, with a slope limit, step-up, ground snapping, gravity and jumping, plus first- and third-person cameras (the
  third-person one does not go through walls). A `player` character is driven by WASD / Shift / Space and the mouse in `ignis_run` and the
  editor's Play. Scripts: `character_add`, `character_move`, `character_info` (C and Rust). New `PhysicsWorld::probe_contacts` reports contact
  normals and depths for a probe shape.
* **Terrain texture layers** ([docs/TERRAIN.md](docs/TERRAIN.md#texture-layers-terrainlayers)): a `TerrainLayers` component blends up to 8
  tiling albedo + normal layers per pixel (triplanar, Vulkan and D3D12) by the splat weights, instead of the one baked image. Layers 4..7 live in
  a second splat map, saved as `<splatmap>.layers2`. The paint brush and the editor's layer picker cover all 8 layers; missing images fall back to
  generated textures.
* **Open World sample** (`samples/projects/open-world`): the starter project for an open-world game. A 2 km valley with six texture layers, lakes,
  forests, wind, the physical sky with clouds and weather, and a third-person player on a lake shore; its Rust script gives the player a body
  and binds weather and clock keys. The launcher offers it with the other samples.

### 0.1.3 (2026-12-17)

Levels can be **built from brushes**: add and subtract boxes, wedges, cylinders, cones and stairs in the editor, edit their corners, edges and faces, and
let a BSP tree with portals cull what no room can see. **Importing** grows up: FBX and OBJ next to glTF, many more image and audio formats,
per-file import settings with reimport on change and drag and drop, generated levels of detail, collision shapes, lightmap UVs and texture
compression, an asset cache that cooks models once, and **File > Package Project** for a game that runs on its own. The clouds get 3D shapes, cloud
types, new lighting, a horizon and a night sky with the Milky Way. Scripts can make brushes and ask what can be seen from where, shown off by the new
**Brush Keep** sample. Projects from 0.1.2 open unchanged.

![the Brush Keep sample: a hall carved from one block with brushes, the stairs up to the gallery and a script's gate across the west corridor](docs/images/brush-keep.png)

![the editor's brush tools](docs/images/editor-brush.png)

* Samples: every sample project now asks for engine 0.1.3.
* Clouds: stars, the moon and the sun's disc no longer show through the clouds (volume and layer mode).
* Clouds: the volume is no longer grainy: steps grow with distance and read a matching mip, and the start offset is an even
  per-pixel pattern instead of random noise.
* Clouds: new `quality` field (Low 32 / Medium 48 / High 64 / Epic 128 steps; default High), in the Sky panel and scene files.
* Clouds: 3D shapes. A tileable 3D noise carves billows into the volume and frays its edges, so clouds no longer look like extruded flat
  shapes.
* Clouds: cloud types. New `Clouds.type` (stratus, stratocumulus, cumulus, cumulonimbus; fractions blend), and the weather presets set it:
  fair weather cumulus, cloudy stratocumulus, overcast stratus, storm cumulonimbus with an anvil. Shadows and the sun's dimming follow the type.
* Clouds: new lighting: three orders of scattering, a stronger silver lining round clouds in front of the sun, powder darkening on
  sunlit skins, sky light that dims towards the base and a little ground bounce. Moonlit clouds are a cool grey-blue instead of brown.
* Clouds: the layer mode (the cheap one) looks like cumulus instead of a flat sheet: frayed edges, lumpy light, dark middles and
  bright edges seen from below, lit like the volume.
* Clouds: the deck follows the Earth's curve and reaches the horizon, where it fades into the haze (the air in front of the clouds now
  uses the aerial perspective, instead of a fixed fade with distance). Rays that meet the ground show no clouds below the horizon.
* Night sky: the Milky Way (along the real galactic plane, with dust lanes and a brighter core in Sagittarius), twinkling stars, and
  stars dimmed by the air towards the horizon and by haze.
* Clouds: new `resolution` (full, half, quarter) and `temporal` fields, in the Sky panel and scene files. Below full size, or with
  temporal on, the clouds get their own pass and the sky scales them up; temporal blends each frame with the last one. Under TAA the
  ray offsets move every frame, so TAA smooths the remaining dither pattern.
* Clouds in the lighting: the ambient light from above comes from the cloud bases where the clouds hide the sky (overcast scenes are
  grey and soft instead of blue), and reflections (water, shiny surfaces) show the clouds. This replaces the old flat brightening of
  the ambient light with the coverage, so cloudy scenes can look a little darker than before.
* Light shafts: rays from the sun or moon through gaps in the clouds and past what stands in front of it. New `Sky.light_shafts`
  (default 0.5, 0 off), in the Sky panel's Exposure section and scene files.
* Scripts: new `clouds_get` / `clouds_set` in the script ABI (Rust `ctx.clouds()` / `ctx.set_clouds()`) read and change the clouds' mode,
  quality, resolution, temporal, coverage, density, type and the light shafts.
* Day and Night sample: half-size temporal clouds and light shafts by default; new keys C (the clouds' cost), M (volumetric / layer) and
  L (light shafts).
* Brushes (new, `engine/brush/`): convex brushes for level blockout. A `Brush` component (up to 32 planes, add or subtract, CSG order,
  a material and texture alignment per face) and shapes (box, wedge, cylinder, cone, stairs). The new `BrushSystem` runs the CSG,
  keeps only the visible faces, builds a mesh per brush (a generated child entity, never saved) and a static mesh collider, and only
  rebuilds the brushes around a change. It runs in `ignis_run` and the editor. See [docs/BRUSHES.md](docs/BRUSHES.md).
* Editor: the workspaces (Level Design, Terrain, Lighting...) are a dropdown after the menus instead of a row of tabs; previews are marked
  and the list ends with Reset layout.
* Editor: a Brush tool (Shift+B). Drag on a surface to draw a box, wedge, cylinder, cone or stairs, as an add or a subtract (Shift flips
  it), snapped to a grid. Click a brush to pick it and a face; drag a face's handle to resize it. The inspector sets the operation,
  order and collision, and per face the material, texture shift, scale and rotation, with fit / reset / rotate 90 / to all faces.
  Create > Brush adds any shape. Brushes are picked by their volume, subtractions are outlined in orange, and brushes collide while
  simulating. See [docs/BRUSHES.md](docs/BRUSHES.md#in-the-editor).
* Editor: brush editing modes on the Brush tool's bar: Vertices and Edges (pick and drag corners or edges, snapped; the brush is rebuilt
  as the hull of its corners, concave moves are refused), extrude (Shift+drag a face handle, or the inspector's Extrude face), and Clip
  (drag a cut line; keep either side or split into two brushes). **Convert to static mesh** bakes selected brushes into a glTF under
  `meshes/` and swaps them for a mesh entity, as one undo step. See [docs/BRUSHES.md](docs/BRUSHES.md#editing-corners-edges-and-cuts).
* Brushes: new library functions (`move_vertices`, `extrude_face`, `clip_brush`, `brush_from_points`, `bake_brushes`) and a glTF
  writer (`gltf::write_mesh_gltf`, textures embedded as PNG).
* Brushes: BSP visibility. The brushes' faces build a BSP tree with portals between empty leaves and a portal-flow PVS (`brush/bsp.h`);
  `PvsCulling` drops draw items no portal lets the camera see. On by default in `ignis_run` for scenes with brushes (`--no-pvs`, project
  setting `rendering.pvs`), rebuilt when brushes change; the editor's View > BSP visibility culls the viewport and draws the portals. Sample
  `samples/assets/bsp_scene.json`. See [docs/BRUSHES.md](docs/BRUSHES.md#visibility-bsp-portals-pvs).
* Importing: import settings per model in a `<file>.import.json` sidecar: scale (baked into vertices, nodes, animation and skins), Z-up
  conversion, flip V, recomputed smooth or flat normals, and leaving out materials, animations or cameras and lights. The editor edits them
  (Assets panel > right-click > Import settings...), and everything loading the model uses them: the editor, thumbnails, the animation
  preview and scripts (`load_model` in `asset/import_settings.h`). See [docs/IMPORTING.md](docs/IMPORTING.md).
* Editor: reimport. Imported models are reimported in place when the file or its settings change on disk (Preferences > Appearance), or by
  hand from the Assets panel. Entities keep their slots and components; material edits survive field by field; projects remember each
  model's slot counts (`mesh_slots`, `material_slots`, `texture_slots`), so a file with fewer meshes gets placeholders and one with more
  cannot shift the next file's indices.
* Editor: drag and drop from the desktop: models are imported on the surface under the pointer, prefabs placed there, an `.hdr` becomes
  the environment, an `.ignis` opens. Models dragged from the Assets panel also land where they are let go.
* Importing: FBX and OBJ/MTL models through ufbx (v0.25.0, fetched at configure time): meshes, materials (Phong and the PBR models),
  embedded or nearby textures, skins, blend shapes, animation stacks (baked to linear keys), cameras and lights, converted to metres and
  Y up. They import, reimport, drop and preview like glTF files, with the same import settings (`load_model`, `asset/fbx_obj.h`). Samples
  `samples/assets/import/tentacle.fbx` and `crate.obj`. See [docs/IMPORTING.md](docs/IMPORTING.md#fbx-and-obj).
* Importing: more image formats: DDS (BC1-BC7 through bcdec, and the uncompressed, half and float formats), KTX2 (uncompressed or zlib),
  OpenEXR (tinyexr with miniz), PSD composites and TGA, as textures in glTF / FBX / OBJ files and in the editor. glTF `MSFT_texture_dds` is
  read. EXR and float DDS / KTX2 files are environment maps too. Basis Universal and Zstandard KTX2 are refused with a reason. Samples in
  `samples/assets/import/formats` (`tools/make_image_samples.py`). See [docs/IMPORTING.md](docs/IMPORTING.md#images).
* Editor: dropping a `.wav`, `.ogg`, `.flac` or `.mp3` on the window adds an entity with an `AudioSource` playing it, where it landed;
  dropping an `.exr` (or a float DDS / KTX2) sets the environment. The Assets panel lists and thumbnails the new image types.
* Importing: levels of detail. New import settings `lods`, `lod_reduction` and `lod_screen_size` generate simplified versions of every
  primitive (quadric edge collapses that keep UV seams and borders, `asset/mesh_lod.h`); both renderers pick one per draw by screen size,
  shadows included. `SceneRenderOptions::lod_scale / force_lod` and `ignis_run --lod-scale / --force-lod`. Sample `lod_sphere.obj`.
* Importing: collision. New `MeshCollider` component (box, convex hull, convex decomposition or triangle mesh built from the mesh, shapes
  shared between entities) and the `collision` import setting that adds it to imported mesh nodes. Static child nodes get a world-space
  proxy body. Built by the editor's simulation, `ignis_run` and the script host.
* Importing: lightmap UVs. The `lightmap_uvs` setting generates a non-overlapping, padded `TEXCOORD_1` (`MeshData::uv1`), written by the glTF
  export.
* Importing: texture processing. New settings `texture_compression` (Fast: BC1 / BC3, High: BC7; normal maps BC5, occlusion BC4, through
  bc7enc / rgbcx fetched at configure time), `max_texture_size` and `normal_renormalize`. Block-compressed textures upload as they are on
  Vulkan and D3D12, stream by level, and decode for export. Sample `crate_bc.obj`.
* Editor: the import settings window has Collision, Lightmap UVs, Levels of detail and Textures sections, and shows LOD levels and texture
  memory for the model in the scene.
* Streaming fix: a texture level that loads with the wrong size counts as a failed load instead of being skipped while the stream manager
  thought it resident.
* Editor fix: dragging a brush face handle no longer splits into several undo steps.
* Editor fix: an import or conversion in the middle of a frame no longer renders with stale mesh buffers (validation errors).
* Asset cache: `load_model` cooks a processed model once into a binary file in the project's `.cache/cooked/` (meshes, materials, nodes,
  skins, animations and finished textures, deflated with a checksum) and reads it on later loads. Keyed by path, settings and engine
  version; checked against every file the import read; damaged files are cooked again; kept under a size limit (Preferences; 4 GiB).
  `ignis_run` caches for projects (`--asset-cache DIR`, `--no-asset-cache`). See [docs/IMPORTING.md](docs/IMPORTING.md#asset-cache).
* Packaging: File > Package Project in the editor (in the background, with progress) and the new `ignis_package` tool turn a project into a
  folder that runs on its own: `ignis_run` named after the game, fonts, the engine plugins the project has on, the project's files and every
  model cooked into `game/cooked/` with a manifest; model sources, Rust sources, caches and the editor project are left out; optional zip
  keeping Unix modes. `ignis_run` with no arguments runs `game/.ignisproject` next to it. See [docs/PACKAGING.md](docs/PACKAGING.md).
* Editor fix: the "(off: the system's)" note in Preferences sits next to the title bar option it explains again.
* Scripts: brushes and BSP visibility (C and Rust). `brush_spawn` adds a box, wedge, cylinder, cone or stairs filling a world box (add or
  subtract), `brush_info` reads one, `brush_set_material` paints a face or all of them; `bsp_info`, `bsp_locate`, `bsp_can_see` and
  `bsp_box_visible` ask the BSP tree what can be seen from where. The tree is the one `ignis_run` culls with, rebuilt once after brushes
  change. See [docs/BRUSHES.md](docs/BRUSHES.md#scripts).
* Brushes: the PVS builds much faster. Each portal first gets the leaves a line through it could reach at all, and the portal flow stops
  where it can find nothing new; open rooms with many brushes in them build in tens of milliseconds instead of seconds.
* Sample project **Brush Keep**: a keep carved out of one solid block with brushes (a pillared hall, stairs to a gallery, a chamber, a
  crypt), toured by a Rust script that paints the floors, shuts a gate brush across a corridor when the camera is away and opens it when it
  comes near, and lights up the watchers the PVS says could see the camera. See [docs/BRUSHES.md](docs/BRUSHES.md#sample-brush-keep).

### 0.1.2 (2026-12-16)

Projects get Unreal-style **Project Settings** (rendering, effects, performance, engine, streaming, window, audio and input, with named input
actions for scripts), the sky no longer stutters while its clock runs, VSync can be turned off, and **plugins** take their first step: native
plugins with a versioned C interface, turned on per project in Edit > Plugins. Projects from 0.1.1 open unchanged; a project without
`config/settings.json` runs with the same values as before.

![Edit > Project Settings, the Input page of the Day and Night sample](docs/images/editor-project-settings.png)

![Edit > Plugins with the sample plugin's panel](docs/images/editor-plugins.png)

- Fixed: microstutter while the sky's clock runs (the Day and Night sample, the editor's Simulate). Each time the sky's images were rebuilt
  (several times a second at a fast clock) the renderers waited for the whole GPU twice; the old images are now freed once the frames in
  flight are done with them, on both backends.
- VSync is no longer fixed on: a present mode of VSync (the default), Fast (newest frame, no tearing: Vulkan mailbox) or Off (may tear:
  Vulkan immediate, D3D12 tearing). `ignis_run --present vsync|fast|off`; the editor's Preferences > Appearance > Frame presentation.
- Project settings: `config/settings.json` in a project holds its core values (rendering and effect switches, scene defaults, physics rate, time
  scale, worker threads, streaming, window size and mode, audio channels and bus volumes, mouse settings and named input actions). `ignis_run`
  applies them (explicit options still win; `--settings FILE`, `--max-fps N`); see [docs/PROJECTS.md](docs/PROJECTS.md#project-settings).
- Editor: Edit > Project Settings... edits that file in an Unreal-style window: pages on the left (Rendering, Effects, Performance, Scene
  defaults, Engine, Streaming, Window, Audio, Input), a search over every setting, reset to default per value or for all, and changes applied at
  once and saved a moment later. Simulate follows the project's physics rate, steps per frame, time scale and longest frame; the effect switches
  also apply in the viewport ([docs/EDITOR.md](docs/EDITOR.md#project-settings)).
- Input actions: named actions with up to 8 keys each in the project settings (`"jump": ["Space", "MouseRight"]`), edited on Project Settings >
  Input (rename, add a key by pressing it or from a list, remove). Scripts read them with the new `IgnisHost::input_action` / `input_key`
  (C) and `ctx.action` / `ctx.action_pressed` / `ctx.key` (Rust), in `ignis_run` and in the editor's Simulate; key names cover letters,
  digits, F-keys, navigation, punctuation, keypad, modifiers and mouse buttons ([docs/PROJECTS.md](docs/PROJECTS.md#input-actions)). The Day and
  Night sample's keys are now actions.
- Editor: Simulate plays with the project's bus volumes (master, effects, music, voice, ambient).
- Plugins, the first step: native plugins are folders with a `.ignisplugin` manifest and a shared library that speaks a new, versioned C
  interface (`include/ignis/plugin.h`, ABI 1). They are found in the engine's `plugins/` folder and in a project's own `plugins/` (the
  project's copy wins). Which ones are on is kept per project in `config/plugins.json`. The editor's Edit > Plugins window turns them on and off
  (loaded and unloaded at once) and shows their status and errors. A plugin gets load, per-frame and unload hooks and, in the editor, a panel
  drawn through a small immediate-mode UI table, so it needs no UI library. `ignis_run` loads the runtime ones (`--enable-plugin`,
  `--disable-plugin`, `--plugin-dir`). A sample plugin in C (`samples/plugins/hello`) ships in `plugins/hello`, off by default
  ([docs/PLUGINS.md](docs/PLUGINS.md)).
- Editor: opening a scene written by hand (every sample's main scene) no longer warns that its entities "had missing or duplicate ids";
  only real duplicates are reported.
- Samples: every sample project now asks for engine 0.1.2.
- `ignis_run --frame-stats` times every frame and prints the median, 99th percentile, worst frame, hitch count and whole-GPU waits at exit.

### 0.1.1 (2026-12-15)

Lumina, Ignis' dynamic lighting, takes its first step: a physical sky with a time of day, and the second part of the weather system,
clouds and weather presets (the first was wind). Scenes without a `Sky` look exactly as before; projects from 0.1.0 open unchanged.
Try the new **Day and Night** sample project; see [docs/LIGHTING.md](docs/LIGHTING.md).

![a valley at sunrise, morning, late afternoon and by moonlight](docs/images/lumina-day-night.png)

- Lumina, step 1 (the sky model): a `Sky` component with a date, a clock, a place on Earth and a physical atmosphere. It computes the sun, moon (with its phase) and star positions, and the sunlight and ambient light that come through the air. It aims and colours the scene's first directional light: the sun by day, the moon by night. The clock runs at `time_speed` while playing. See [docs/LIGHTING.md](docs/LIGHTING.md).
- Lumina, step 1 (the drawn sky): scenes with a `Sky` draw the physical sky on Vulkan and D3D12, with the sun disc, the moon in its phase and the stars. Ambient light and reflections come from the sky, and distant surfaces fade into the air (aerial perspective). The sky images are rebuilt on a worker thread as the sun moves.
- Lumina, step 1 (auto exposure): the camera adapts like an eye on both backends. The image is metered on the GPU every frame and the exposure eases towards mid grey, so a moonlit night is visible yet stays darker than noon. A `Sky` turns it on; `auto_exposure`, `exposure_bias`, `exposure_min`, `exposure_max` and `adapt_speed` tune it.
- Weather, part 2 (clouds): a `Clouds` component draws a cloud deck over the sky on Vulkan and D3D12, as one flat layer (cheap) or raymarched volumes (high quality). Coverage, density, height and thickness are tunable; the clouds drift with the scene's wind, cast moving shadows on the ground and dim the sunlight when they pass in front of the sun.
- Weather, part 2 (presets): a `Weather` component picks clear, fair, cloudy, overcast, hazy or storm. The sky blends to a new preset over its transition time: clouds, haze, exposure and the scene's wind all change together. Changes of haze rebuild the atmosphere tables on a worker thread, so blends do not stutter.
- Scripts (C and Rust): `sky_info`, `sky_set_time`, `sky_set_time_speed` and `weather_set` read the sky and change the clock and the weather; Rust `ctx.sky()`, `set_time_of_day`, `set_time_speed`, `set_weather` (example `bindings/rust/examples/weather`).
- Samples: **Day and Night**, a valley through a whole day (a day lasts six minutes) whose weather changes every three game hours, driven by a small Rust script.
- Editor: `--cam X,Y,Z` / `--look X,Y,Z` place the viewport camera from the command line.
- Editor: the Lighting workspace is no longer a preview. Its **Sky & Weather** panel sets the time, date and place, plays a time-lapse without changing the scene, switches weather presets (watching the blend), and edits clouds and exposure. *Create > Sky* adds a sky with clouds and weather.
- Editor: maximising the window with the custom title bar no longer covers the Windows taskbar (the window fills the monitor's work area; an auto-hide taskbar can still be revealed).
- Editor: flying the camera (right mouse held) no longer lets the hidden pointer drift over other panels, highlighting or clicking them; when you let go the pointer is back where it started.

### 0.1.0 (2026-12-15)

The editor is redesigned around workspaces, with its own window frame, a tool strip, a content browser with rendered thumbnails and per-user
preferences (see [docs/EDITOR.md](docs/EDITOR.md)). Projects and scenes from 0.0.x open unchanged; the editor's old `ignis_editor.ini` is
no longer read (layouts start fresh).

* Editor: a new look (Inter text, Lucide icons, a darker theme with a selectable accent colour) and a Preferences window
  for the accent, UI scale, snaps, fly speed and rebindable shortcuts. Preferences, recent projects and the layout now live in a per-user
  settings file instead of `ignis_editor.ini`; see [docs/EDITOR.md](docs/EDITOR.md#preferences).
* Editor: its own title bar (borderless window with drag and resize areas; the system frame stays one setting away), a toolbar with the
  save / history / simulation controls and frame statistics, and a status bar; see [docs/EDITOR.md](docs/EDITOR.md#window).
* Editor: workspaces (Level Design, IgnisFX Particle, UI Designer, Terrain, Nav & AI, Networking, Animation, Audio, and previews of
  Material Graph, Sequencer, Lighting and Scripting), each with its own panel layout; see [docs/EDITOR.md](docs/EDITOR.md#workspaces).
* Editor: Level Design panels: outliner icons with eye (hide) and lock toggles, X / Y / Z transform fields, viewport header chips (view,
  show flags, bookmarks, snaps, fly speed, gizmo space), a content browser (folder tree, type filters, tiles, drag into the viewport) and a
  Layers & Rendering Passes panel; see [docs/EDITOR.md](docs/EDITOR.md#outliner).
* Editor: a tool strip: Select, Move / Rotate / Scale, box select, measure, terrain sculpt / paint and foliage brushes with a brush bar in
  the viewport, place, and a material eyedropper; see [docs/EDITOR.md](docs/EDITOR.md#tools).
* Editor: content browser thumbnails: images are scaled down, models, prefabs and scenes are rendered on the GPU (Vulkan and D3D12), and
  every picture is cached on disk; see [docs/EDITOR.md](docs/EDITOR.md#content-browser).
* Fixes from a full review:
  * Software occlusion pyramid: odd-sized depth buffers read past the end of a level (found by the new sanitizer job); the GPU pyramid build and cull shaders (GLSL and HLSL) also missed the leftover row and column.
  * Lockstep: a start or join message that marked every slot absent, our own included, made a rollback session spin forever (found by the new network fuzz test).
  * Scatter: a NaN or tiny `cell` crashed the placement, and a huge `count` hung it; `count` is now capped at 1 million.
  * UI: an absurd font size rasterised glyphs of gigabytes; glyphs are now rasterised at most 512 px tall.
  * Navigation: a collider hundreds of kilometres wide made the scene geometry cache take seconds and gigabytes; such triangles now go in one shared list.
  * Navmesh bake: an agent radius, height or bake height far bigger than the cell size overflowed the voxel arithmetic; such settings are now refused.
  * Wind: a NaN or negative grid cell no longer turns into an undefined integer conversion.
  * Replication clients forgot nothing they had despawned: tombstones are now pruned after 10 s, and snapshots older than that are dropped.
* `ignis_relay` ships in the engine download (`ignis_relay --version`).
* Windows: the download is built with Vulkan next to D3D12; `ignis_run` and the editor still start on D3D12 unless given `--api vulkan`.
* Sample projects are pinned to the engine version they ship with (a test enforces it).
* Release workflows started by hand with a tag now build that tag's commit and check its version.
* Rust bindings: the AI argument parser handles `\u` escapes and surrogate pairs and refuses nesting deeper than 64.
* CI: sanitizer job (ASan + UBSan), Windows Vulkan build, clippy for the Rust code, end-to-end tests of both launcher installers.
* New tests: `net_fuzz` (replication, RPC, prediction and P2P decoders under a rogue peer), `fuzz_json` (scenes, `.ui`, `.vfx`, `.sound`, AI documents, prefabs and project files, mutated and loaded).

### 0.0.6 (2026-12-13)

* Networking security: encrypted and authenticated transport (X25519 key exchange, XChaCha20-Poly1305), password, pinned server key.
* NAT traversal: the `ignis_relay` rendezvous and relay server, hole punching with relay fallback, `relay` option for client/server and peer-to-peer sessions.
* Lockstep host migration: when the host leaves mid-match, the next slot takes over refereeing and the match goes on.
* Late join: a peer enters a running lockstep match with a snapshot of the simulation; editor support for late joiners.

### 0.0.5 (2026-12-12)

* Deterministic lockstep: `DetRng`, state hasher and world checksums; `LockstepSession` with input delay, redundant input exchange and desync detection.
* Rollback mode (save/load state, guessed inputs, replay) and agreed removal of players who leave.
* `P2PSession`: lobby, full mesh, start agreement.
* Script ABI (C and Rust); `ignis_run --p2p-host` / `--p2p-join` / `--p2p-rollback`; the Lockstep Demo sample; editor lockstep test with hidden peers and a Lockstep panel.

### 0.0.4 (2026-12-11)

* Network transport: UDP, simulated network, handshake with challenge, unreliable / sequenced / reliable channels with fragmentation.
* Replication: `NetIdentity` entities as delta snapshots with per-client acknowledged state, quantisation, relevancy, priority and byte budgets, snapshot interpolation.
* RPCs, client-side prediction with reconciliation, lag compensation; `NetSession`; script ABI (C and Rust).
* `ignis_run --serve` / `--connect`, the Multiplayer Demo sample, editor multiplayer test with virtual clients and a Network panel.

### 0.0.3 (2026-12-11)

* Navigation: tiled navmesh with areas, obstacles and off-mesh links, agent crowd with ORCA avoidance, ECS components, scene bake, script ABI, editor panel and gizmos.
* Game AI: blackboard, behaviour trees and state machines from JSON, perception (sight, hearing, memory), built-in and script-made actions, editor AI panel.
* The Pathfinding Demo sample (guards that patrol, investigate and chase).

### 0.0.2 (2026-12-11)

* The editor opens sample projects from their `.ignisproject`.
* Release workflow fixes (attach to an existing release, publish from a manual run).

### 0.0.1 (2026-12-10)

The first release: the `.ignisproject` format, `--project` / `--version` for the editor and `ignis_run`, the sample projects, and per-platform release archives with a SHA-256
manifest. Everything built before it ships in it: jobs, ECS, render graph, Vulkan and D3D12 backends, the forward renderer with cluster geometry, occlusion and
streaming, glTF and animation, physics, terrain, VFX, UI, audio, scripting and the editor.

## Launcher

### Unreleased

* Linux: a launcher unpacked outside `~/.local/opt` updates where it is (`install.sh --into DIR`).
* Release lists are sorted with `sort_by_key` (no behaviour change); clippy clean.

### 0.1.1 (2026-12-13)

* The Windows installer always shows the folder page.

### 0.1.0 (2026-12-13)

* Self-update: separate launcher releases (`launcher-vX.Y.Z`) with their own manifest, checked download, silent installer apply, update banner and settings.

Before 0.1.0 the launcher was versioned with the engine (0.0.1: library, samples, engine versions, settings, Windows installer and Linux tarball).
