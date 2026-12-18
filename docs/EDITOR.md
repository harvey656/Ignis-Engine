# Editor guide

`ignis_editor` edits a *project* (`.ignis`, JSON): a scene plus the glTF files it uses and the environment. Everything you change goes through
the document's undo history (`engine/editor/document.{h,cpp}`); the UI (`editor/editor_ui.cpp`) only calls into the document.

![Level Design](images/editor-level-design.png)

## Everyday editing

* Hierarchy: click to select, Ctrl+click toggles, drag to reparent, double-click renames, the filter box searches by name.
* Copy/paste (Ctrl+C / V / X, also across scenes), duplicate (Ctrl+D), multi-select editing (an edit sets the changed fields on every selected entity that has the component).
* Viewport: tools on the left strip (Q select, W/E/R gizmos, B box select, M measure, P place...; see [Tools](#tools)), snap steps, `F` frames the selection, `Shift+F` everything, numpad 1/3/7 look along an axis.

## Workspaces

The workspace dropdown in the menu row, right after the menus (also View > Workspace), switches between workspaces: each shows the panels for one job, in its own
arrangement, and remembers how you rearranged it. View > Reset layout puts the current workspace's panels back.

| Workspace | Panels |
|---|---|
| Level Design | Viewport, Hierarchy, Inspector, Layers, Assets, Meshes, Materials, Console |
| Material Graph | Material Graph (node canvas), Materials, Viewport (live preview), Console; see [MATERIALS.md](MATERIALS.md#the-editor) |
| IgnisFX Particle | Viewport, Hierarchy, Particles, Inspector, Console, Assets |
| Sequencer *(preview)* | Viewport, Hierarchy, Inspector, Animation; timelines come in a later version |
| UI Designer | UI Designer, Viewport (live preview), Assets, Console |
| Lighting | Viewport, Hierarchy, Sky & Weather, Inspector, Layers, Console |
| Scripting | Script Graph (visual scripts, see [VISUAL_SCRIPTING.md](VISUAL_SCRIPTING.md#the-editor)), Hierarchy, Inspector, Console, Assets |
| Terrain | Viewport, Hierarchy, Terrain, Inspector, Assets, Console |
| Nav & AI | Viewport, Hierarchy, Navigation, AI, Inspector, Console |
| Networking | Viewport, Hierarchy, Network, Lockstep, Inspector, Console |
| Animation | Viewport, Hierarchy, Inspector, Animation, Console |
| Audio | Viewport, Hierarchy, Inspector, Audio, Assets, Console |

Panels in several workspaces (the Viewport, Hierarchy, Inspector...) show the same thing everywhere; only their placement differs. The
editor starts in the workspace you used last; `--workspace ID` (the ids are `level_design`, `material_graph`, `particles`, `sequencer`,
`ui_designer`, `lighting`, `scripting`, `terrain`, `nav_ai`, `networking`, `animation`, `audio`) picks one, and `--workspace-tour` (headless)
visits them all and checks every panel is docked (the `editor_workspaces_*` CTest).

## Outliner

The Hierarchy shows each entity with an icon for what it is (light, camera, terrain, water, particles, audio, agent, mesh...). The eye on
the right hides an entity and its children in the viewport (not drawn, not pickable, still simulated and saved); the lock, shown on hover
or when set, keeps it from being picked in the viewport while the Hierarchy and Inspector still select it. Both are editor state for this
session and are never written to the project. `--hide NAME` / `--lock NAME` set them from the command line (the `editor_outliner_*` CTest).

## Tools

The strip on the left of the window holds the viewport tools (hover one for its shortcut; every chord can be changed in Preferences):

| Tool | Key | What it does |
|---|---|---|
| Select | Q | Click to select, Ctrl+click to add or remove; no gizmo |
| Move / Rotate / Scale | W / E / R | The gizmo; snapping follows the magnet (Ctrl inverts it) |
| Box select | B | Drag a rectangle: what has its centre inside is selected (Ctrl adds); a plain click still picks |
| Measure | M | Drag from one surface point to another: the distance, its horizontal part and the height difference; Esc clears |
| Sculpt terrain | Shift+S | Raise, lower, smooth or flatten the selected terrain (or the scene's first); Shift inverts. On a voxel volume: dig, Shift places |
| Paint terrain | Shift+P | Paint one of the terrain's four material layers |
| Foliage | Shift+G | Paint where the selected scatter grows; Shift erases |
| Place | P | Click a surface to put an empty, a primitive, a camera, a light or the prefab selected in Assets there |
| Brush | Shift+B | Draw add / subtract brushes on a surface, pick a brush face and drag its handle to resize, edit corners and edges, extrude, clip; View > BSP visibility culls and shows portals ([docs/BRUSHES.md](BRUSHES.md#in-the-editor)) |
| Eyedropper | I | Click an object: its material goes to every selected object (one undo step); with nothing selected it opens in Materials |

![the terrain paint brush and its bar](images/editor-terrain.png)

The terrain brushes, the Brush tool and Place show a bar along the top of the viewport with their settings (mode, layer, radius, strength, falloff; what to
place). At the bottom of the strip are the snap toggle and the gizmo's local / world space. Brush strokes keep their own undo history,
as before. `--tool ID` (`select`, `move`, `rotate`, `scale`, `box_select`, `measure`, `sculpt`, `paint`, `foliage`, `place`,
`eyedropper`, `brush`) starts with a tool and prints its last result; with `--drag` / `--click` that is what the `editor_tool_*` CTests check.

## Inspector

Each component has a header with its icon; the Transform shows Position, Rotation and Scale as X / Y / Z fields marked red, green and blue
(drag to scrub, double-click to type).

## Viewport header

Chips along the top of the viewport: *Perspective* (look along an axis, frame the selection or everything, field of view), *Show* (grid,
overlays, colliders, navmesh, audio ranges, shadows...) and the camera bookmarks on the left; on the right the snap toggle, the move /
rotate / scale steps (click for presets), the fly speed and Local / World gizmo space.

## Content browser

The Assets panel browses the project folder (the folder of the `.ignis` file, else the working directory, or `--assets-dir DIR`): a folder
tree on the left, tiles on the right, a breadcrumb, search, tile size and type filters (Scenes, Models, Prefabs, Audio, Effects, UI,
Images, AI, Scripts). Double-click opens what a tile holds: a scene, a model import (glTF, FBX, OBJ), a prefab instance, an audio preview, a particle effect
or a UI file in the designer. Drag a glTF or prefab into the viewport to add it where you let go; right-click for Open / Copy path, and on a
model for Reimport and **Import settings...** (scale, up axis, normals, collision, lightmap UVs, LODs, texture compression, what to bring in; [docs/IMPORTING.md](IMPORTING.md)). The folder is
re-read every few seconds. Imported models are reimported in place when they, or their import settings, change on disk. Files dragged onto
the window from the desktop are handled by type: models are imported where they land, prefabs placed, an `.hdr` or `.exr` becomes the environment, a sound clip becomes a playing audio source and
an `.ignis` opens ([docs/IMPORTING.md](IMPORTING.md#drag-and-drop)).

Tiles show a picture of what the file holds: images are scaled down, and models (`.gltf` / `.glb`), prefabs and scenes (`.ignis`, through
their first camera when they have one) are rendered by the GPU, one per frame, with the same renderer as the viewport. Pictures are kept in
a `thumbnails` folder next to the settings file, named after the file's path, size and modification time, so a changed file is drawn again;
delete the folder to clear them. A file with nothing to draw (a terrain-only scene, a failed import) keeps its icon and says why in the
Console. `--thumb-dir DIR` (or `none`: memory only) picks the folder and prints a summary; the `editor_thumbnails_*` CTest uses it.

## Layers & rendering passes

The Layers panel lists the passes the viewport ran last frame (shadows, depth pre-pass, ambient occlusion, opaque, lighting, image-based
light, transparent, particles, bloom, depth of field, TAA, tone mapping, grid, overlays) with a tick for those that ran and switches for the
optional ones; their settings stay under View > Rendering. Every entity is in one Default layer for now: named layers come in a later version.
"Show all" / "Unlock all" clear the outliner's eye and lock toggles.

## Window

The editor draws its own title bar: the project name in the middle (a dot marks unsaved changes), minimise / maximise / close on the right;
drag the empty part to move the window and its edges to resize it (Windows also maximises on a double-click). Preferences > Appearance >
"Draw the editor's own title bar" switches back to the system's frame, for window managers that do not play along.
"Frame presentation" (Preferences > Appearance, under Window) chooses how the editor's frames reach the screen: **VSync** waits for the display's refresh (the
default; the frame rate is capped at the refresh rate), **Fast** shows the newest frame without tearing and without a cap (Vulkan mailbox; where the
driver has no mailbox mode it stays on VSync), **Off** shows every frame at once (may tear). It is stored with the other preferences (`"present"`).

Under the menus, the toolbar holds Save, Undo / Redo (hover for what they would undo), Simulate (the arrow beside it picks the script
plugin and the multiplayer / lockstep tests), Pause, Step and Stop, and on the right the frame rate, CPU frame time, draw calls (hover for
how many were culled), entity count and the GPU. The status bar shows the last Console line (click it to open the Console), the selection,
whether the project is saved and its file.

## Preferences

Edit > Preferences... (or `--preferences` on the command line) sets the accent colour, the UI scale (on top of the display's own scale), the
snap steps and fly speed, and every keyboard shortcut. In the Shortcuts tab click a chord and press the new one: Esc cancels, Backspace unbinds,
the arrow button puts the default back, and two actions on one chord are flagged. Menus show the chords in force.
The Appearance tab also shows the project's **asset cache** (cooked models in `.cache/cooked`, see
[docs/IMPORTING.md](IMPORTING.md#asset-cache)) with a *Clear* button and its size limit.

**File > Package Project...** packages the open project (it needs a `.ignisproject`) into a folder that runs on its own, optionally zipped,
on a background thread with a progress bar; the Console lists what was cooked and any warnings. See [docs/PACKAGING.md](PACKAGING.md).

The preferences, the recent projects (File > Open Recent; right-click one to forget it) and the window layout are kept in one JSON file,
written 1.5 s after a change and on exit:

| Platform | File |
|---|---|
| Windows | `%APPDATA%\Ignis\editor.json` |
| Linux | `$XDG_CONFIG_HOME/ignis/editor.json`, else `~/.config/ignis/editor.json` |

`--settings FILE` or the `IGNIS_EDITOR_SETTINGS` environment variable picks another file; headless runs use none unless given one. A file that
is not valid JSON is copied to `editor.json.bad` before defaults replace it, unknown fields are ignored with a note in the Console, and deleting
the file resets everything. The old `ignis_editor.ini` next to the executable is no longer read.

The editor's text is Inter and its icons are Lucide, both built into the executable (licences under `licenses/`).

## Camera bookmarks and aligning

* **Bookmarks** (*View > Bookmarks*): *Save current view* stores the viewport camera (up to nine); click one to fly back to it, right-click for *Replace with current view* / *Remove*.
  Alt+1..9 recalls, Alt+Shift+1..9 stores into that slot. They are saved in the project (`"bookmarks"`); changing them marks the project modified but is not undoable. Opening a scene that has bookmarks puts the camera at the first one.
* **Align** (*View*): *Align selection to view* (Ctrl+Alt+F) moves the primary selected entity to the viewport camera's position and orientation (its scale is kept, parents are accounted for; one undo step),
  *Align view to selection* (Alt+F) flies the camera to the entity's pose. Together they place a camera or light by looking through it.
  `ignis_editor --headless-ui out.png --view-tools` exercises both (the `editor_view_tools_*` ctest).

## Physics editing

* **Collider wireframes.** The selected entities' colliders are always drawn (box, sphere, capsule; mesh / hull / compound colliders show their render bounds).
  *View > All colliders* draws every collider. Colours: blue static, green dynamic, cyan kinematic, magenta trigger.
* **Joint gizmos.** The selected joint is drawn with its anchors, the link between them and what its type limits: hinge arc, slider range, cone,
  pulley rope and pulley points, gear circles, 6-DOF ranges. *View > All joints* draws every joint.
* **Handles.** A selected joint shows yellow handles you can drag (on the plane facing the camera, with snapping): both anchors, the hinge / slider / cone / gear axes
  and the two pulley points. A drag is one undo step.
* **Presets.** *Add Component > Physics presets* adds a collider (and body) sized from the mesh bounds to every selected entity: static box, dynamic box / sphere / capsule, trigger volume.
  The joint presets (ball, hinge, slider, fixed, distance, cone, pulley, gear, 6-DOF) create a joint entity between the first and the second selected entity
  (the world when only one is selected), pivoting halfway between them. Entity fields (`a`, `b`) have a searchable picker: click the button, or drag an entity onto it.

## Project Settings

![Project Settings: the Input page](images/editor-project-settings.png)

Edit > Project Settings... edits the project's `config/settings.json` ([PROJECTS.md](PROJECTS.md#project-settings)), the engine's core values for
this project, like Unreal's Project Settings. The pages on the left are Rendering, Effects, Performance, Scene defaults, Engine, Streaming, Window,
Audio and Input; the search box at the top looks in every page (all words, any case, in names, descriptions and keys) and lists the matches by page.
Hover a name for what it does. A value that differs from its default is drawn in bold with an arrow button that puts the default back; the button at
the top right resets every setting (the input actions stay), and the one beside it reloads the file.

Changes apply at once and are written 0.75 s after the last one (the file name at the top turns into a tick once it is on disk):

* **In the editor:** the Effects switches turn effects off in the viewport, and Simulate runs with the Engine page's physics rate, steps per frame,
  time scale and longest frame (also while it runs).
* **In Simulate:** the Audio page's bus volumes (back to 0 dB at Stop), and the input actions for the script while the viewport has focus.
* **In the game (`ignis_run --project`):** everything. The editor keeps its own frame presentation (Preferences > Appearance).

The Input page lists the project's **input actions** ([PROJECTS.md](PROJECTS.md#input-actions)): rename one in place, click a key to remove it,
**+** to add one (press it, or pick it from the list, mouse buttons included), the bin to delete the action, *Add action* for a new one. A key name
the engine does not know is shown in orange. `--hold KEY@F0-F1` (headless, repeatable) holds a key over those frames and prints the actions that went
down and up (the `editor_input_actions_*` CTests).

The settings belong to the project folder: the `.ignisproject`'s folder when the editor was started with one, otherwise the folder of the opened or
saved `.ignis` file. A new project that has not been saved keeps them in memory and writes them with its first save.

`--project-settings PAGE` opens the window on a page, `--settings-search TEXT` fills the search box, `--set-project-setting SECTION.KEY=VALUE` changes
a value as the window would, and `--project-root DIR` picks the folder; a headless run then prints what the window drew and whether the file reads
back the same (the `editor_project_settings_*` CTests).

## Plugins

![Edit > Plugins and the sample plugin's panel](images/editor-plugins.png)

Edit > Plugins... lists the native plugins found in the engine's `plugins/` folder and the project's own `plugins/` folder. Each one can be
turned on or off per project; the choice is loaded or unloaded at once and kept in `config/plugins.json`. A loaded plugin can add its own panel,
and its messages go to the Console. See [PLUGINS.md](PLUGINS.md) for the manifest, the C interface, the sample plugin and the headless flags
(`--plugins`, `--enable-plugin ID`, `--disable-plugin ID`, `--plugin-dir DIR`).

## Simulate in editor

*Simulate > Play* (F5) runs physics, animation clips and, if one is chosen, a **script plugin** on the live scene; *Pause* (F6), *Step* (F10, one fixed physics step: 1/120 s unless Project Settings say otherwise) and *Stop* (Shift+F5)
control it. Stop restores the scene exactly: the same entities with the same ids and the same component bytes, the same selection; the undo history is untouched.
While simulating the document is locked (edits, undo and saving are refused; Save stops the simulation first), gizmos are hidden, and the viewport has a coloured frame.

* **Scripts.** *Simulate > Choose script plugin...* picks a `.so` / `.dll` / `.dylib` that speaks `include/ignis/script.h` (Rust, C, C++). The choice is saved in the project (`"script"`).
  The plugin runs on the document's world with the same host services as `ignis_run` (primitives, materials, glTF, animation, physics bodies and joints), hot reload included, and gets the
  keyboard while the viewport has focus and the camera is not being flown. Entities a script creates are visible in the viewport but not in the hierarchy, and disappear at Stop; meshes and
  materials it appends stay in the asset tables. A plugin that fails to start is reported in the console and the physics still runs.
* Mesh / hull / compound colliders need ids registered by a runtime (a script can register them); colliders loaded from a project that refer to such ids are ignored.

## Sky and weather

*Create > Sky* (or *Add sky* in the **Sky & Weather** panel of the Lighting workspace) adds an entity with `Sky`, `Clouds` and `Weather` components, and a
directional light for the sun if the scene has none. The panel edits them (every change is one undo step):

- **Time and place**: the clock (a slider over the day), the date, latitude, longitude, time zone and how fast the clock runs in play. The line on top shows the
  date and time the sky shows, the sun's and moon's height and which of them lights the scene.
- **Time-lapse**: runs the editor's sky at the chosen hours per second without touching the scene (its saved time stays), and plays weather blends. Off, and at
  *Stop*, the sky goes back to the time in the component.
- **Weather**: one button per preset (clear, fair, cloudy, overcast, hazy, storm), the transition time and whether the weather sets the wind. Outside play a new
  preset shows at once; with the time-lapse on (or in play) it blends, with a bar showing from where to where and how far.
- **Clouds**: off / layer / volumetric; quality (volumetric), resolution and temporal; size, shadows, drift with the wind and the clouds' own wind; type,
  coverage, density, height, thickness and detail when no Weather sets them. Below, how much light gets through above the origin and how much of the sky the
  clouds hide (the ambient light then comes from their bases).
- **Exposure**: auto exposure, its bias and adaptation speed, and the strength of the light shafts.

See [LIGHTING.md](LIGHTING.md). `--sky-demo` (headless) adds a sky in late afternoon, turns the weather to a storm with the time-lapse on and reports it (the
`editor_sky_*` CTest). For screenshots, `--cam X,Y,Z` and `--look X,Y,Z` place the viewport camera (applied after any `--focus`), e.g.
`ignis_editor --project samples/projects/day-night/.ignisproject --headless-ui out.png --workspace lighting --cam 192,90,25 --look 192,30,260`.

## Terrain

*Create > Terrain* (or *New terrain* in the **Terrain** panel) adds an entity with a `Terrain` component; its parameters are in the Inspector (changing the geometry
ones rebuilds it, changing colours / thresholds only re-bakes the look). The chunk entities the system generates are not in the hierarchy, are never saved and never
get ids; clicking the ground selects the terrain entity.

With a terrain selected and **Sculpt mode** on (the default after creating one), the viewport shows the brush as a ring draped over the surface and dragging paints
strokes: **Raise, Lower, Smooth, Flatten** (to the height under the cursor when the stroke starts) and **Paint** (Ground / Rock / Sand / Snow). Shift inverts Raise /
Lower. Radius, strength and hardness are sliders in the panel; the gizmo and click-to-select are off while sculpting. Ctrl+Z / Ctrl+Shift+Z (with the mouse over the
viewport) undo and redo *strokes*: they have their own history (64 strokes) separate from the document's, because the edits live in the terrain's data.

Edits are held in memory and the project counts as modified. **Save terrain files** (and *File > Save*, which does it first) writes `terrain_<id>.r16` (heights) and
`terrain_<id>.splat` (paint) next to the `.ignis` file and points the component at them, so a reopened project loads the sculpted terrain. Notes: the terrain files are
written relative to the project folder (*Save As* to another folder does not move them); simulating, importing glTF and undoing the terrain entity's deletion work
around the generated assets automatically, but Simulate is refused while a terrain has unsaved edits (stopping restores the scene, which would drop them), and deleting
a terrain entity discards its unsaved edits (undo rebuilds it from its parameters / files).

**Scatter brush.** Select a `Scatter` entity and turn on **Paint mode** in the Terrain panel: the left button paints instances in, Shift erases (radius, strength, hardness as for
the terrain brush; the ring is green / red). A scatter without a mask starts from an empty one, so trees grow only where you paint; **Full mask** starts with everything and you
erase. The paint layer / slope / height rules still apply inside the painted area. Ctrl+Z / Ctrl+Shift+Z undo whole strokes; Save writes `scatter_<id>.msk` next to the project.
`--scatter-demo [--scatter-save p.ignis]` runs scripted dabs (the `editor_scatter_*` ctests).

**Voxel volumes.** Select a `VoxelTerrain` entity: the Terrain panel shows the volume, **Edit mode** digs with the left button and places the chosen material with Shift held
(radius and material in the panel), and Ctrl+Z / Ctrl+Shift+Z undo / redo whole strokes. Save writes the cells to a `.vox` next to the project; Simulate is refused with unsaved
voxel edits like it is for terrain. `--voxel-demo [--voxel-save p.ignis]` runs scripted dabs (the `editor_voxel_*` ctests).

`ignis_editor --headless-ui out.png --terrain-demo [--terrain-save p.ignis]` runs two scripted strokes (raise, paint) and optionally saves, reopens and checks the heights;
the `editor_terrain_*` ctests use it.

## Navigation
*View > Navigation* bakes the scene's `NavMesh` volume, shows its polygons, links, obstacles and agent paths in the viewport, tests a path between two selected entities, and adds `NavAgent` / `NavObstacle` / `NavArea` / `NavLink` to the selection. Simulate runs the agents. See [NAVIGATION.md](NAVIGATION.md).

## Game AI
*View > AI gizmos* draws the sight cone, near / hearing radii and what an agent sees or remembers; the *AI* panel shows the selected `AIAgent`'s behaviour tree (live node status and blackboard while simulating), and edits the tree as JSON (Apply swaps it into the running simulation, Save document writes the `.ignisai` file). See [AI.md](AI.md).

*Simulate > Multiplayer test* makes Play start a listen server on the scene with virtual clients over a simulated network (adjustable latency, jitter and loss); the *Network* panel shows server and per-client traffic and how far each client's copy is from the server's, and *View > Network ghosts* draws a client's view over the scene. Entities with a `NetIdentity` component replicate. See [NETWORKING.md](NETWORKING.md).

*Simulate > Lockstep test* makes Play start a peer-to-peer lockstep match with the editor as peer 0 and hidden peers (a copy of the scene and the project's script each) over a simulated network; the *Lockstep* panel compares every peer's frame, stalls and rollbacks, flags a desync, and can corrupt a peer's checksum or drop a peer to test your game's handling. It needs a script plugin that implements `ignis_script_p2p_step`. With *Allow late joiners* (the script also needs `ignis_script_p2p_save` / `p2p_load`) the panel has an *Add a late joiner* button: a new hidden peer enters the running match with a snapshot of the simulation. See [NETWORKING.md](NETWORKING.md#lockstep-and-peer-to-peer).

## Materials

The **Materials** panel (bottom tabs) lists every material of the project (the built-ins and what imported glTF files bring) and edits the selected one: base colour, metallic, roughness,
emissive, normal scale / occlusion strength (when the material has those maps), alpha mode (opaque / mask / blend) with the mask cutoff, unlit and double sided. *Use selection's material*
jumps to the material the selected mesh entity is drawn with. Textures are listed, not edited. Every edit is undoable (a slider drag is one step) and the renderer picks it up the same frame.

Edits are saved in the project as `"materials"` overrides (`index` plus the changed look): a material whose values equal what the files say leaves no entry, so re-exporting a glTF still
flows through for everything you did not touch. Material indices are positions in the project's asset table (built-ins first, then each imported file in order), so keep the import order when
editing the project by hand; an override that names a missing material is ignored with a warning. Edits are refused while simulating.
`ignis_editor --headless-ui out.png --import FILE.gltf --material-edit INDEX,R,G,B,ROUGHNESS` (index -1 = the last material) makes one edit before the first frame (the `editor_material_*` ctest).

Node-based materials are edited in the **Material Graph** workspace: see [MATERIALS.md](MATERIALS.md#the-editor).

## Animation preview

The **Animation** panel (docked next to Console) previews the clips of imported glTF models and poses morph weights. It is a preview only: nothing
goes into the undo history, the scene is never marked modified, and **Stop and restore** puts every pose and weight back exactly (the same
mechanism as Simulate: the document is locked meanwhile, so edits, undo and saving are refused until you stop).

* Clip picker (every clip of every imported glTF), Play/Pause, Loop, speed (-2x to 4x, negative plays backwards) and a scrub bar with `time / duration`.
  The clip plays on every instance of that model.
* Select a mesh entity that has morph targets and drag its weight sliders; this alone also opens a preview session.
* Disabled while Simulate runs (and Simulate stops a running preview first).
* Imported nodes carry a hidden `GltfNode` tag (which import, which node) so clips can find their targets; it is saved with the project.
* Imported morph meshes get `MorphWeights`; entities that share one imported mesh share its vertices, so two instances of the same morph model show the
  last-written weights. The editor loop runs `update_morphs` every frame (GPU blend where the renderer supports it).

`ignis_editor --headless-ui out.png --import samples/assets/morph_sheet.gltf --select animated --animate 0,0.5,0:1.0` previews clip 0 at 0.5 s with
target 0 at weight 1 (`--animate CLIP,TIME[,TARGET:WEIGHT]`); CTests `editor_anim_*` / `editor_morph_*` do that, and `test_editor` covers the logic
(poses change, looping, scrub clamping, exact restore, no undo entries, lock behaviour, project round trip).

## Audio

Details in [AUDIO.md](AUDIO.md#in-the-editor). Select a sound file (`.wav .ogg .flac .mp3 .sound`) in **Assets** to see its length and format and press **Play**; an **AudioSource** has **Play** /
**Stop** buttons in the inspector (the viewport camera is the listener); *View > All audio ranges* draws every source's min / max distance spheres and reverb zone volumes (selected ones always).
The **Audio** panel (bottom tabs) has meters, a fader and mute per bus, every node's parameters, a JSON editor for the whole mixer and Load / Save / Reset of `mixer.json`.
*Simulate* plays the scene's sources through the same engine. Headless: `ignis_editor --headless-ui out.png --audio-demo --focus Audio` (the `editor_audio_*` CTest).

## Prefabs

A prefab is a subtree stored in its own file (`*.prefab`, JSON). An *instance* in a scene stays linked to the file.

* **Make Prefab...** (Prefab menu, or right-click in the hierarchy) saves the selected entity and its descendants and turns the selection into an instance.
  The prefab's root is stored at the identity transform; where an instance sits is the instance's own business and never an override.
* **Instantiate Prefab...** places a new instance in front of the camera.
* Instance entities are drawn blue in the hierarchy; the root says `[prefab]`.
* **Per-field overrides.** Change any field of an instance and it becomes an *override*: the inspector marks the component `(overridden)` and lists
  `Component.field` with a Revert button. Fields you did not touch follow the prefab. Nothing about overrides is stored besides the values:
  a field is overridden exactly when it differs from the prefab, so overrides follow undo and redo.
* **Structural changes.** You can add or remove components on an instance entity and add child entities under it. Removed components are listed
  with a Restore button. Prefab-owned entities cannot be deleted or reparented from an instance (Unpack first, or edit the prefab); entities you added can.
* **Apply** (inspector or Prefab menu) writes the instance into the prefab file, including its overrides, added components and added children;
  every other instance updates, keeping what *it* overrides. **Revert all** restores the instance to the prefab (the added children are deleted). **Unpack** cuts the links.
* **Nesting.** A prefab can contain instances of other prefabs. Entities belong to the innermost instance; the nested instance's root is also a member of the outer one.
  The outer prefab remembers the nested instance's overrides.
* **Editing a prefab** means editing one of its instances and pressing Apply. If the file changes on disk (another tool, version control) use
  **Reload Prefab Files**; a project load also re-reads them: instances take the prefab's values for everything they do not override.
* Undo reverts the instances after an Apply but not the prefab file.

Project files store each instance's overrides (`"prefab_overrides"`) so a prefab that changed while the project was closed updates the right fields.
Prefab paths are stored relative to the project file (absolute when the project was never saved): keep them together when moving a project.

### Headless checks

`ignis_editor --headless-ui out.png --prefab-demo` builds a lamp prefab with three instances (one overridden) and renders the editor with the overridden
light selected; the `editor_prefab_*` CTest does that. `test_editor` covers the document logic (make, instantiate, overrides, apply, revert,
structure, duplicate/paste, project round trip, reload, nesting).
