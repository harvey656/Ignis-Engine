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
* **Settings**: whether to check for updates on start, the folder new projects go in, the GitHub repository engine releases come from, and the launcher's own update settings (check on start, source, pre-releases, *Check now*).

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
Archives are not code-signed, so Windows SmartScreen may warn on first run.

### The launcher updates itself

The launcher is released **separately from the engine**, with its own version (`launcher/Cargo.toml`) and its own tags, `launcher-vX.Y.Z`, so launcher features ship without an engine release.
On start (Settings > *Check for a new launcher on start*) it reads the releases of the launcher repository (setting *Launcher updates come from*, default the engine repository, so a
dedicated repository later is a one-field change). The newest `launcher-v…` release newer than the running launcher with a valid `ignis-launcher-manifest.json` is offered as a banner:
*Update and restart*, *Notes*, or *Skip this version*. Pre-releases are offered only if you opt in; a broken newest release is skipped in favour of the previous good one.

*Update and restart* downloads the installer for your platform, checks its size and SHA-256 against the manifest (a mismatch deletes it), starts it detached and quits:
Windows runs the Inno Setup installer silently (`/SILENT /CLOSEAPPLICATIONS`, then starts the new launcher) into the folder it was installed in; Linux unpacks the tarball and runs
`install.sh --run`, which replaces `~/.local/opt/ignis-launcher` atomically and starts it. A Linux launcher unpacked somewhere else (a folder with `ignis-launcher` and `icon.png`) is
updated where it is, with `install.sh --into <that folder> --run`, which leaves the menu entry alone. CI installs, updates and uninstalls both installers on every push. Trust is the same as for engine archives: https plus the GitHub account that owns the repository; the installers are not code-signed.

## Releasing

Two independent streams:

* **Engine**: `git tag v0.0.1 && git push origin v0.0.1` runs `.github/workflows/release.yml`: engine archives for Windows and Linux (`ignis-0.0.1-windows-x64.zip`,
  `ignis-0.0.1-linux-x64.tar.gz`) and `ignis-manifest.json`. The workflow refuses a tag that differs from the engine's version (`CMakeLists.txt` `project(... VERSION)`).
  Bump the `"engine"` of every sample project (`samples/projects/*/.ignisproject`) with the version: `test_project_manifest` fails until they match. Add the release to `CHANGELOG.md`.
* **Launcher**: `git tag launcher-v0.1.0 && git push origin launcher-v0.1.0` runs `.github/workflows/launcher-release.yml`: the Windows installer (`ignis-launcher-0.1.0-windows-x64-setup.exe`),
  the Linux tarball (`ignis-launcher-0.1.0-linux-x64.tar.gz`, with `install.sh`) and `ignis-launcher-manifest.json` (`tools/release/make_launcher_manifest.py`: format
  `ignis-launcher-manifest`, version 1, per platform `kind` installer/tarball, file, size, sha256). The tag must equal the launcher's version in `launcher/Cargo.toml`.
* A workflow started by hand (*Run workflow*) with a tag builds that tag's commit, checks the version the same way and attaches to that release.

The engine listing ignores `launcher-v…` tags and the launcher ignores engine tags.

## Developing

```bash
cd launcher
cargo test -p ignis-launcher-core            # installs, checksums, hostile archives, GitHub release parsing, projects, samples
cargo run -p ignis-launcher                  # IGNIS_HOME=/tmp/ignis-home keeps your real data out of it
cargo run -p ignis-launcher -- --screenshot out.png --tab engine
cargo run -p ignis-launcher -- --fake-update 9.9.9   # shows the update banner without asking GitHub
```
