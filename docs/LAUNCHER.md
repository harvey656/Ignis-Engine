# The Ignis launcher

The launcher is a small desktop app (Rust + egui, `launcher/`) that manages engine versions and projects, like a game-engine launch screen.

![the library](images/launcher-library.png)

* **Library**: your projects as cards (thumbnail, name, pinned engine version, whether its script is built). *Open* starts the editor and *Play* starts `ignis_run`, both with
  the engine version the project is pinned to; the *More* menu builds the project's script (`cargo build --release`), switches the project to another installed engine
  version, shows the folder or removes it from the list (never deleting files). Add an existing project by typing its path, or drop its folder or `.ignisproject` on the window.
* **Samples**: Beacon Hunt, Terrain Sandbox, Physics Playground, UI and Audio Demo and Pathfinding Demo. *Create project* copies a sample into a folder you choose (name, folder, location and
  engine version are asked for); the new project is yours, the template inside the engine install is never touched.
* **Engine**: the installed versions (side by side, each in its own folder), the versions published on GitHub Releases, *Install* / *Uninstall* / *Make default*, and *From a
  file* for an archive you built yourself. A new release shows up as a dot on the tab and a banner in the Library.
* **Settings**: whether to check for updates on start, the folder new projects go in, and the GitHub repository releases come from.

## Where things live

Per user: `~/.local/share/ignis/` (Linux), `%LOCALAPPDATA%\Ignis\` (Windows), or `$IGNIS_HOME`:

```
versions/0.0.1/     one folder per installed engine (editor, ignis_run, assets, sample projects, Rust bindings)
downloads/          archives while they are being installed
launcher.json       the project list (folders only) and settings
```

Projects are ordinary folders anywhere you like (default `~/IgnisProjects`), see [PROJECTS.md](PROJECTS.md). The launcher only reads their `.ignisproject` file; it writes
inside a project folder only to create it from a sample or to change its engine version, and it refuses manifests whose paths leave the folder.

## Updates and trust

Engine versions come from the releases of the configured repository (`harvey656/ignis-engine`). Each release carries `ignis-manifest.json` (written by
`tools/release/make_manifest.py`) with the size and SHA-256 of every engine archive. The launcher downloads over https only, **checks size and checksum before unpacking**, refuses
archives with absolute paths, `..` or links, unpacks into a temporary folder and moves it into place only when it is a complete install of the expected version for the platform.
Archives are not code-signed, so Windows SmartScreen may warn on first run. The launcher itself is updated by installing a newer launcher; it does not replace itself.

## Releasing

`git tag v0.0.1 && git push origin v0.0.1` runs `.github/workflows/release.yml`: engine archives for Windows and Linux (`ignis-0.0.1-windows-x64.zip`,
`ignis-0.0.1-linux-x64.tar.gz`), the manifest, a Windows installer for the launcher (Inno Setup, per user) and a Linux launcher tarball with `install.sh`, all attached to one GitHub
release. The workflow refuses a tag that differs from the engine's and the launcher's version (`CMakeLists.txt` `project(... VERSION)` and `launcher/Cargo.toml`).

## Developing

```bash
cd launcher
cargo test -p ignis-launcher-core            # installs, checksums, hostile archives, GitHub release parsing, projects, samples
cargo run -p ignis-launcher                  # IGNIS_HOME=/tmp/ignis-home keeps your real data out of it
cargo run -p ignis-launcher -- --screenshot out.png --tab engine
```
