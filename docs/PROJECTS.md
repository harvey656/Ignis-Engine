# Projects

An Ignis project is a folder with a `.ignisproject` manifest in its root. The launcher lists and opens projects, `ignis_run` and `ignis_editor` accept the manifest as `--project`.

```json
{ "format": "ignis-project", "version": 1,
  "name": "Beacon Hunt", "description": "A playable level ...",
  "engine": "0.0.1",
  "main_scene": "scenes/main.json",
  "editor_project": "project.ignis",
  "script": "script/target/release/{lib:beacons}",
  "thumbnail": "thumbnail.png" }
```

* `engine` pins the version the project opens with (the launcher starts exactly that install; the tools warn when the major or minor number differs from their own).
* `main_scene` is what `ignis_run` plays, `editor_project` what the editor opens (default `project.ignis`; a new project is started when the file does not exist yet),
  `script` is the script plugin: `{lib:NAME}` expands to the platform's cdylib file name (`libNAME.so`, `NAME.dll`). A script that has not been built yet is skipped with a note.
* Every path is **relative to the manifest's folder and must stay inside it**: no absolute paths, no `..`, no `\`, no drive letters. The manifest is rejected otherwise
  (`engine/scene/project_manifest.h`, tested in `tests/test_project_manifest.cpp`). This is how projects stay self-contained: the launcher and the engine only read and
  write inside the project folder on its behalf. (It is a convention enforced on the manifest, not an operating-system sandbox: a script plugin is native code.)
* With `--project` the project folder becomes the working directory, so the asset paths inside scenes (`assets/ui/hud.ui`, `assets/audio/impact.sound`) are project-relative.
  Relative paths on the command line are then relative to the project too.

```bash
ignis_run --project samples/projects/beacon-hunt/.ignisproject
ignis_editor --project samples/projects/terrain-sandbox/.ignisproject
ignis_run --version
```

To hand the project to players, package it: **File > Package Project...** in the editor or `ignis_package`, see
[docs/PACKAGING.md](PACKAGING.md).

## Project settings

A project's core values live in `config/settings.json` (optional: without it everything has its default). `ignis_run --project` reads it,
`--settings FILE` uses another file, and an option given on the command line wins over the file (`--present`, `--max-fps`, `--clusters`,
`--occlusion`, `--gpu-hiz`, `--hiz-two-phase`, `--stream`, `--stream-radius`, `--audio-channels`, `--binaural`, `--no-audio`). The editor's
Project Settings window (Edit > Project Settings...) edits the same file, with search and per-value reset ([EDITOR.md](EDITOR.md#project-settings)).

| Section | Settings |
|---|---|
| `rendering` | `present` (`"vsync"`, `"fast"`, `"off"`), `max_fps` (0: no cap); effect switches `shadows`, `ssao`, `bloom`, `taa`, `dof`, `auto_exposure` (off turns the effect off in every scene, on lets scenes use it); `clusters`, `cluster_pixels`, `occlusion`, `gpu_hiz`, `hiz_two_phase`, `pvs` (BSP visibility for brush levels, default on); `scene_defaults`: the keys of a scene's `"render"` block, for scenes that do not set them |
| `engine` | `physics_hz` (fixed steps per second), `max_physics_steps` (per frame), `time_scale` (game seconds per real second), `max_frame_time` (a longer frame counts as this long), `job_threads` (0: one per core), `streaming`, `stream_budget_mb`, `stream_radius` |
| `window` | `width`, `height`, `mode` (`"windowed"`, `"borderless"`, `"fullscreen"`), `resizable`, `maximized`, `title` (empty: the project's name) |
| `audio` | `enabled`, `channels` (1, 2, 4, 6, 8), `binaural`, `master_db`, `sfx_db`, `music_db`, `voice_db`, `ambient_db` |
| `input` | `mouse_sensitivity`, `invert_y`, `actions`: named actions and their keys, `{"jump": ["Space"], "fire": ["MouseLeft", "Ctrl"]}` |

Every key is optional. A damaged or partly wrong file never stops the game: what is valid is used, the rest is reported (`project settings: ...`
on stderr) and keeps its default, and values out of range are clamped. The Day and Night sample has a settings file to start from.
Game time (`time_scale`) drives the simulation, scripts, the sky's clock and particles; the fly camera and networking keep real time.

### Input actions

An action is a name a script asks for instead of a key, so players and designers can rebind it without touching code: `"actions": {"jump":
["Space", "MouseRight"], "pause": "Escape"}` (one key or a list of up to 8). An action is held while any of its keys is held, *pressed* on the
frame it went down and *released* on the frame it went up. Scripts read them with `input_action` (C, `IgnisHost`) or `ctx.action("jump")`,
`ctx.action_pressed("jump")` (Rust); `input_key` / `ctx.key("F5")` read any single key by name. Keys are up while the game window (in the editor:
the viewport) does not have focus, and in headless runs. Names are letters, digits, `_`, `.` and `-`, so groups read well (`weather.clear`).

Key names (case does not matter): `A`-`Z`, `0`-`9`, `F1`-`F12`, `Space`, `Enter`, `Escape`, `Tab`, `Backspace`, `Insert`, `Delete`, `Home`, `End`,
`PageUp`, `PageDown`, `Up`, `Down`, `Left`, `Right`, `Shift`, `Ctrl`, `Alt` (either side), `Minus`, `Equals`, `LeftBracket`, `RightBracket`,
`Semicolon`, `Apostrophe`, `Comma`, `Period`, `Slash`, `Backslash`, `Grave`, `Keypad0`-`Keypad9`, `KeypadPlus`, `KeypadMinus`, `KeypadEnter`,
`MouseLeft`, `MouseRight`, `MouseMiddle`, `MouseX1`, `MouseX2`. A few aliases are read too (`Control`, `Esc`, `Return`, `LMB`, `Num1`, ...) and
written back in the spelling above. An unknown name is kept with a warning but never matches. The Day and Night sample's script uses actions for
its weather and clock keys.

## Plugins

A project may carry native plugins of its own in `plugins/<folder>/`. They start on, and a project plugin with the same id as an engine plugin
replaces it. Which plugins are on (the project's own and the engine's) is kept in `config/plugins.json`, which the editor's Edit > Plugins
writes and `ignis_run --project` reads. See [PLUGINS.md](PLUGINS.md).

## Sample projects

`samples/projects/` holds eight self-contained projects, installed with the engine and offered by the launcher as templates: **Beacon Hunt** (the playable level),
**Terrain Sandbox** (terrain, water, wind, scatter, no code), **Physics Playground** (bodies and a picker script) and **UI and Audio Demo** (menu and world-space UI
canvases, spatial audio, reverb) and **Pathfinding Demo** (navmesh, a door obstacle, area costs, an off-mesh link, and guards with behaviour trees that patrol, investigate noises and chase) and **Multiplayer Demo** (an arena for a server and any number of clients: replicated players with client-side prediction, coins and RPCs; `net.json` lists what replicates, see [NETWORKING.md](NETWORKING.md)) and **Lockstep Demo** (a peer-to-peer deterministic arena for two to eight players with checksums, dropped-player handling and optional rollback) and **Day and Night** (a valley through a whole day: the physical sky, sun, moon and stars, volumetric clouds and weather that changes every three game hours; see [LIGHTING.md](LIGHTING.md)) and **Brush Keep** (a keep carved out of one solid block with brushes, toured by a script that shuts a gate brush and asks the BSP visibility who can see the camera; see [BRUSHES.md](BRUSHES.md#sample-brush-keep)) and **Open World** (the starter for an open-world game: a 2 km valley with six texture layers, lakes, forests, sky and weather, and a walkable third-person player whose script is the place to start writing the game) and **Graph Playground** (no code at all: visual scripts spawn balls through a function and a trigger pad launches them; see [VISUAL_SCRIPTING.md](VISUAL_SCRIPTING.md#the-sample-project)) and **Lumina Room** (global illumination in a room built by graphs: a swinging lamp, and red and green walls that bleed onto the floor; see [GLOBAL_ILLUMINATION.md](GLOBAL_ILLUMINATION.md#sample-project)). The ones with a `script/` crate have a `Cargo.toml` whose `ignis-rs` path is the placeholder `{{IGNIS_RS_PATH}}`; the launcher fills
in the installed engine's `bindings/ignis-rs` folder when it creates a project from the template (and can build the script for you).
