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

## Sample projects

`samples/projects/` holds eight self-contained projects, installed with the engine and offered by the launcher as templates: **Beacon Hunt** (the playable level),
**Terrain Sandbox** (terrain, water, wind, scatter, no code), **Physics Playground** (bodies and a picker script) and **UI and Audio Demo** (menu and world-space UI
canvases, spatial audio, reverb) and **Pathfinding Demo** (navmesh, a door obstacle, area costs, an off-mesh link, and guards with behaviour trees that patrol, investigate noises and chase) and **Multiplayer Demo** (an arena for a server and any number of clients: replicated players with client-side prediction, coins and RPCs; `net.json` lists what replicates, see [NETWORKING.md](NETWORKING.md)) and **Lockstep Demo** (a peer-to-peer deterministic arena for two to eight players with checksums, dropped-player handling and optional rollback) and **Day and Night** (a valley through a whole day: the physical sky, sun, moon and stars, volumetric clouds and weather that changes every three game hours; see [LIGHTING.md](LIGHTING.md)). The ones with a `script/` crate have a `Cargo.toml` whose `ignis-rs` path is the placeholder `{{IGNIS_RS_PATH}}`; the launcher fills
in the installed engine's `bindings/ignis-rs` folder when it creates a project from the template (and can build the script for you).
