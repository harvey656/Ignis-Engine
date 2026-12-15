// Native plugins (include/ignis/plugin.h, docs/PLUGINS.md): finding them, their manifests, which are on, loading and calling them.
//
// A plugin is a folder holding `<anything>.ignisplugin` and the shared library it names:
//
//   { "format": "ignis-plugin", "version": 1,
//     "id": "com.example.hello",        // unique; letters, digits, '.', '_', '-'
//     "name": "Hello", "plugin_version": "1.0.0", "description": "...", "author": "...",
//     "engine": "0.1.2",                // the engine it was built for: another major.minor is refused (the ABI may differ)
//     "library": "hello",               // the library's base name: libhello.so / hello.dll / libhello.dylib in the same folder
//     "contexts": ["editor", "runtime"],  // where it runs (default: both)
//     "enabled_by_default": false }     // engine plugins start off unless this says true; a project's own plugins start on
//
// Engine plugins live in `<engine>/plugins/<folder>/`, a project's in `<project>/plugins/<folder>/`; the project's copy of an id wins. The
// on / off choice is per project, in `<project>/config/plugins.json`: { "format": "ignis-plugins", "version": 1, "enabled": { "id": true } }.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#define IGNIS_PLUGIN_HOST_SIDE
#include "ignis/plugin.h"

namespace ignis {

struct PluginManifest {
  std::string id, name, plugin_version, description, author, engine, library;
  uint32_t contexts = IGNIS_PLUGIN_EDITOR | IGNIS_PLUGIN_RUNTIME;
  bool enabled_by_default = false;
};
// Parses and checks; false + *error naming the problem.
bool parse_plugin_manifest(const std::string& text, PluginManifest* out, std::string* error);
bool plugin_id_ok(const std::string& id);

// <project>/config/plugins.json: the per-project on / off choices (ids not listed use their default).
std::string plugins_config_path(const std::string& project_dir);
bool load_plugin_choices(const std::string& path, std::map<std::string, bool>* out, std::string* error);   // a missing file is an empty map
bool save_plugin_choices(const std::string& path, const std::map<std::string, bool>& choices, std::string* error);

class PluginManager {
public:
  enum class Source : uint8_t { Engine, Project };
  enum class State : uint8_t { Off, Loaded, Failed, OtherContext };   // OtherContext: on, but not made for this context (an editor-only plugin in the game)
  struct Plugin {
    PluginManifest manifest;
    std::string dir, manifest_path, library_path;
    Source source = Source::Engine;
    bool enabled = false;
    State state = State::Off;
    std::string error;                 // why it failed (State::Failed)
    bool panel_open = true;            // editor: its panel window is shown
    bool has_frame = false, has_panel = false;
    uint64_t frames = 0;
    double time = 0;
    // loaded library
    void* lib = nullptr;
    void* state_ptr = nullptr;
    void (*fn_unload)(void*) = nullptr;
    void (*fn_frame)(void*, const IgnisPluginFrame*) = nullptr;
    void (*fn_panel)(void*, const IgnisPluginUi*) = nullptr;
    IgnisPluginHost host{};
  };

  // `context`: IGNIS_PLUGIN_EDITOR or IGNIS_PLUGIN_RUNTIME. `log` gets every message (plugins' own lines are prefixed with their name).
  PluginManager(uint32_t context, std::function<void(uint32_t level, const std::string&)> log);
  ~PluginManager();
  PluginManager(const PluginManager&) = delete;
  PluginManager& operator=(const PluginManager&) = delete;

  // Unloads everything, then finds the plugins of the engine folder (may be "") and of the project folder ("" without a project), reads the
  // project's choices and loads every plugin that is on. Problems with a folder or a manifest are logged and the plugin is skipped / marked Failed.
  void scan(const std::string& engine_plugins_dir, const std::string& project_dir);
  // Turns a plugin on or off now (loads / unloads it) and, with `remember`, keeps the choice in the project's config/plugins.json (when there is a
  // project). True when it ends up as asked (on: loaded).
  bool set_enabled(const std::string& id, bool on, bool remember = true);
  void frame(float dt, bool simulating);            // calls every loaded plugin's frame hook
  void draw_panel(Plugin& p, const IgnisPluginUi& ui);   // the editor calls this inside the plugin's window
  void unload_all();

  std::vector<Plugin>& plugins() { return plugins_; }
  const std::vector<Plugin>& plugins() const { return plugins_; }
  Plugin* find(const std::string& id);
  size_t loaded_count() const;
  const std::string& project_dir() const { return project_dir_; }
  uint32_t context() const { return context_; }

private:
  void discover(const std::string& dir, Source source);
  bool load(Plugin& p);
  void unload(Plugin& p);

  uint32_t context_;
  std::function<void(uint32_t, const std::string&)> log_;
  std::vector<Plugin> plugins_;
  std::string project_dir_;
  std::map<std::string, bool> choices_;
  Plugin* current_ = nullptr;   // the plugin whose hook is running (names its log lines)
};

}  // namespace ignis
