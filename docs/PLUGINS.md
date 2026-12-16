# Plugins

Native plugins add code to the engine without rebuilding it: a folder with a manifest and a shared library that speaks a small, versioned C
interface ([`include/ignis/plugin.h`](../include/ignis/plugin.h)). This is the first step (0.1.2). A plugin is loaded, is called every frame
and can draw a panel in the editor. It cannot yet reach the scene, assets or renderer; those hooks come in later versions, added at the end of
the same tables so plugins built now keep loading.

Plugins are not script plugins ([SCRIPTING.md](SCRIPTING.md)):

* A **script** is a project's game code. It is loaded by `ignis_run` and the editor's Simulate, and it gets the whole host API.
* A **plugin** extends the engine or the editor. It is loaded with the editor or the game, and it gets lifecycle hooks.

Both are native code with full access to the machine, so only turn on plugins you trust.

![Edit > Plugins with the sample plugin turned on and its panel open](images/editor-plugins.png)

## A plugin folder

```
plugins/hello/
  hello.ignisplugin      the manifest (any name ending in .ignisplugin)
  libhello.so            the library: hello.dll on Windows, libhello.dylib on macOS
```

```json
{ "format": "ignis-plugin", "version": 1,
  "id": "ignis.hello",
  "name": "Hello Plugin",
  "plugin_version": "1.0.0",
  "engine": "0.1.2",
  "description": "What it does, shown in Edit > Plugins.",
  "author": "Ignis Engine",
  "library": "hello",
  "contexts": ["editor", "runtime"],
  "enabled_by_default": false }
```

* **`id`** is unique and may hold letters, digits, `.`, `_` and `-`.
* **`library`** is the library's base name in the same folder. It expands the way `{lib:NAME}` does in a project manifest: `libNAME.so`,
  `NAME.dll`, `libNAME.dylib`. It is a name, not a path.
* **`engine`** is the version the plugin was built against. A plugin built for a different major or minor version is refused with a message;
  the patch number may differ.
* **`contexts`** says where the plugin runs: `"editor"`, `"runtime"` (the game, `ignis_run`), or both (the default). A runtime-only plugin
  shows as *Game only* in the editor.
* `name` is required. `plugin_version`, `description` and `author` are optional and only shown.

## Where plugins are found, and which are on

| Folder | What | Starts |
|---|---|---|
| `<engine>/plugins/<folder>/` (next to `ignis_editor` / `ignis_run`; `--plugin-dir DIR` for another) | the engine's plugins, shared by every project | off, unless the manifest says `"enabled_by_default": true` |
| `<project>/plugins/<folder>/` | the project's own plugins | on |

* If both folders hold the same `id`, the project's copy is used.
* Whether a plugin is on is decided per project and kept in `<project>/config/plugins.json`. Only the plugins that were switched are listed:

```json
{ "format": "ignis-plugins", "version": 1, "enabled": { "ignis.hello": true } }
```

* **Editor:** turn plugins on and off in **Edit > Plugins...**. The change applies at once: the plugin is loaded or unloaded, and the file is
  written.
* **Game:** `ignis_run --project` reads the same file. `--enable-plugin ID` and `--disable-plugin ID` change a plugin for one run only and
  leave the file alone.

## The editor's Plugins window

Edit > Plugins... lists every plugin found. Each row has:

* an on / off box;
* the name and version;
* where it came from (Engine or Project);
* its status: *Loaded*, *Off*, *Failed* or *Game only*;
* a button that shows or hides its panel.

Selecting a row shows the plugin's id, author, description, folder, the engine version it was made for, and the error if it failed to load. The
refresh button looks for plugins again. Plugins are also looked for again whenever the project folder changes (another project, or Save As to
a new folder).

Each loaded plugin with a panel gets its own window, which docks like any other panel. Messages from plugins go to the Console with the
plugin's name in front.

Headless runs:

* `--plugins` opens the window and prints `plugins: found=N loaded=N panels=N id=loaded(F frames) ...` at the end.
* `--enable-plugin ID` and `--disable-plugin ID` switch a plugin as the checkbox would.
* `--plugin-dir DIR` picks the engine's plugin folder.

The `editor_plugins_*` CTests run these.

## Writing a plugin

A plugin exports these C functions:

| Export | Required | Called |
|---|---|---|
| `uint32_t ignis_plugin_abi(void)` | yes | first; return `IGNIS_PLUGIN_ABI_VERSION`. Another number is refused. |
| `int ignis_plugin_load(const IgnisPluginHost* host, void** state)` | yes | once. Return 0 and set `*state`; anything else refuses the load (log why). |
| `void ignis_plugin_frame(void* state, const IgnisPluginFrame* frame)` | no | once per frame (frame number, seconds since load, `dt`, whether Simulate / the game is running) |
| `void ignis_plugin_editor_panel(void* state, const IgnisPluginUi* ui)` | no | each frame its editor panel is open |
| `void ignis_plugin_unload(void* state)` | no | before the library is closed (plugin turned off, project changed, editor or game exits) |

All calls happen on the main thread.

* **`IgnisPluginHost`** gives the engine version, the plugin's id and folder, the project folder (empty without one), the context (editor or
  runtime) and a `log` function. The strings stay valid until unload.
* **`IgnisPluginUi`** is a small immediate-mode UI, so a plugin needs no UI library and no particular compiler. It has text, a separator with an
  optional title, same line, button, checkbox, float slider, int drag, text input and colour edit. Labels must be unique within the panel, and
  text after `##` is not shown.

Every table starts with its `size` and only grows at the end. A plugin built against this header keeps working with later engines of the same
ABI version; check `size` before using a member added later.

The sample plugin, [`samples/plugins/hello/hello.c`](../samples/plugins/hello/hello.c), uses every hook in plain C:

* it logs on load and on unload (with its frame count);
* its panel has a greeting text box, a "log every second" checkbox, a slider, a colour and a button.

It is built into `<build>/plugins/hello/` with the engine and installed under `plugins/hello/`, off until a project turns it on. To build your
own outside the engine:

```bash
cc -shared -fPIC -fvisibility=hidden -I <engine>/include hello.c -o libhello.so            # Linux
cl /LD /I <engine>\include hello.c /Fe:hello.dll                                           # Windows (MSVC)
```

Any language that can export C functions works, for example Rust with `#[no_mangle] pub extern "C" fn` in a `cdylib`.

## Tests

* `test_plugins` covers:
  * manifest parsing and every rejection;
  * the choices file;
  * discovery from the engine and project folders, including the project's override;
  * loading the built sample, with its frame and panel hooks driven through a stub UI table;
  * turning it off and on, and remembering that;
  * refusals for another engine version, a missing library and the other context.
* `run_plugins_*` runs the sample in `ignis_run` for 30 frames.
* `editor_plugins_*` turns it on in the editor and draws its panel.
