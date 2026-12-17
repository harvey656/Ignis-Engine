# Packaging a game

A project ([docs/PROJECTS.md](PROJECTS.md)) becomes a game that runs on its own with **File > Package Project...** in the editor, or with the
`ignis_package` tool:

```bash
ignis_package samples/projects/beacon-hunt/.ignisproject --out ~/games --zip
```

```
~/games/beacon-hunt/
  beacon-hunt(.exe)      ignis_run under the game's name: started with nothing on its command line, it runs game/.ignisproject
  assets/fonts/          the engine's default UI fonts
  plugins/<id>/          the engine plugins the project has on (config/plugins.json)
  game/                  the project's files
    cooked/              every model, cooked, and manifest.json naming them
  .ignis-package         what made the folder (packaging again replaces a folder with this file, and refuses any other)
~/games/beacon-hunt-linux-x64.zip    with --zip (windows-x64 on Windows)
```

Players run the executable; everything else is found next to it. The zip holds the same single folder, with Unix modes kept, so the
executable stays executable after unpacking on Linux and macOS.

## What goes in

* **Every project file**, except: version control and cache folders (`.git`, `.cache`, `target`), the editor project (`project.ignis` or the
  manifest's `editor_project`), Rust sources and Cargo files (`.rs`, `.toml`, `.lock`), an old `cooked/` folder, the output folder when it
  sits inside the project, and anything given with `--exclude PATH`.
* **The script library** the manifest names (`script`), from its build folder. Build it first (`cargo build --release`); packaging warns
  when it is missing and the game then runs without it.
* **Models, cooked.** Every `.gltf`, `.glb`, `.fbx` and `.obj` in the project is imported with its sidecar settings
  ([docs/IMPORTING.md](IMPORTING.md#import-settings)), processed (LODs, collision, lightmap UVs, textures resized, mipmapped and
  compressed) and written to `game/cooked/` as one binary file. The game loads it from there through the manifest, so loading a model costs
  a read and a decompress: nothing is parsed, decoded or compressed at run time. Scenes, scripts and prefabs keep naming the model by its
  usual path (`assets/crate.obj`); `load_model` looks it up in the manifest.
* **Model sources are left out** (turn *Leave out model sources* off, or pass `--keep-sources`, to keep them): the model file, its sidecar,
  its `.bin` buffers and `.mtl` libraries, and its textures, unless another file that goes in names the texture by its file name (a scene,
  a material, a UI file, a script source). A model that fails to cook keeps its sources, with a warning.
* **The runtime** (*Include the runtime*; `--no-runtime` leaves it out): `ignis_run` from the engine folder, renamed after the game, the
  DLLs next to it on Windows, the engine's fonts and the engine plugins the project has on. The editor and `ignis_package` take them from
  their own folder (an installed engine, or a build tree with the source tree's `samples/assets/fonts`).

## Command line

```
ignis_package PROJECT.ignisproject --out DIR [options]
  --out DIR          where the package goes: DIR/<name>/ (required)
  --name NAME        the game's folder and executable name (default: the project's name, lower case with dashes)
  --runtime DIR      the engine folder holding ignis_run (default: the folder of ignis_package)
  --no-runtime       the game/ folder only
  --keep-sources     keep the model sources next to their cooked files
  --zip              also write DIR/<name>-<platform>.zip
  --exclude PATH     leave out a project-relative file or folder (repeatable)
  --quiet            no progress lines
```

Exit status 0 when packaged, 1 on failure, 2 for bad arguments. The library behind both is `engine/editor/package.h`
(`package_project`, `write_zip`).

## The packaged game

`ignis_run` started with no project, scene, model or script looks for `game/.ignisproject` next to itself and runs it. With a project that
has `cooked/manifest.json`, models come from the manifest; the headless summary line shows it:

```
asset cache: 0 hits, 0 cooked (0 stale), 1 from the cooked manifest, 0 failures
```

A project **without** a manifest (one in development) caches what it cooks instead: see
[docs/IMPORTING.md](IMPORTING.md#asset-cache). `ignis_run --asset-cache DIR` caches somewhere else, `--no-asset-cache` turns it off.

## Testing

`test_package` packages a small project built from the crate sample: what is copied, cooked and left out, the texture a scene names being
kept, the script warning, replacing an earlier package, refusing a folder packaging did not make or one that holds the project, an output
folder inside the project, engine plugins by the project's choices, and the zip read back with miniz (every file, byte for byte, the
executable's mode). It leaves a package for `run_packaged_vulkan` / `run_packaged_d3d12`, which render the crate from the cooked file alone.
`editor_package_*` runs File > Package Project in the background (`ignis_editor --package-demo OUT_DIR`).
