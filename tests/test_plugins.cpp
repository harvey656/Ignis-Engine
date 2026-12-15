// Native plugins: manifests, the per-project choices file, discovery (engine + project folders, the project's copy wins), loading the sample
// hello plugin, its hooks (frame, editor panel through a stub UI table), turning it off and on, and the ways loading fails.
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "plugin/plugin_manager.h"
#include "scene/project_manifest.h"
using namespace ignis;
namespace fs = std::filesystem;

static bool bad(const std::string& text, const char* needle) {
  PluginManifest m;
  std::string err;
  const bool ok = parse_plugin_manifest(text, &m, &err);
  if (ok || err.find(needle) == std::string::npos) std::fprintf(stderr, "expected failure mentioning '%s', got ok=%d err='%s'\n", needle, ok, err.c_str());
  return !ok && err.find(needle) != std::string::npos;
}

static void write(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << text;
}

static std::string manifest(const std::string& id, const std::string& name, const std::string& extra = "", const std::string& engine = IGNIS_VERSION) {
  return R"({"format":"ignis-plugin","version":1,"id":")" + id + R"(","name":")" + name + R"(","engine":")" + engine + R"(","library":"hello")" + extra + "}";
}

// a stub UI: counts calls, clicks the button, turns the checkbox on
struct Stub { int calls = 0, buttons = 0; };
static Stub g_stub;
static void ui_text(void*, const char*) { ++g_stub.calls; }
static void ui_sep(void*, const char*) { ++g_stub.calls; }
static void ui_same(void*) { ++g_stub.calls; }
static uint32_t ui_button(void*, const char*) { ++g_stub.calls; ++g_stub.buttons; return 1; }
static uint32_t ui_check(void*, const char*, uint32_t* v) { ++g_stub.calls; *v = 1; return 1; }
static uint32_t ui_slider(void*, const char*, float*, float, float) { ++g_stub.calls; return 0; }
static uint32_t ui_drag(void*, const char*, int32_t*, int32_t, int32_t) { ++g_stub.calls; return 0; }
static uint32_t ui_input(void*, const char*, char*, uint32_t) { ++g_stub.calls; return 0; }
static uint32_t ui_color(void*, const char*, float*) { ++g_stub.calls; return 0; }

int main() {
  // ---- manifests
  PluginManifest m;
  std::string err;
  CHECK(parse_plugin_manifest(manifest("com.example.a", "A", R"(,"plugin_version":"2.0","contexts":["runtime"],"enabled_by_default":true,"author":"me")"), &m, &err));
  CHECK(m.id == "com.example.a" && m.name == "A" && m.library == "hello" && m.contexts == IGNIS_PLUGIN_RUNTIME && m.enabled_by_default && m.author == "me");
  CHECK(parse_plugin_manifest(manifest("b", "B"), &m, &err) && m.contexts == (IGNIS_PLUGIN_EDITOR | IGNIS_PLUGIN_RUNTIME) && !m.enabled_by_default);
  CHECK(bad("[]", "object"));
  CHECK(bad("{", "JSON"));
  CHECK(bad(R"({"format":"ignis-project","version":1})", "format"));
  CHECK(bad(R"({"format":"ignis-plugin","version":2})", "version"));
  CHECK(bad(R"({"format":"ignis-plugin","version":1,"name":"x","engine":"0.1.2","library":"x"})", "\"id\""));
  CHECK(bad(manifest("bad id", "x"), "\"id\""));
  CHECK(bad(manifest("../x", "x"), "\"id\""));
  CHECK(bad(manifest("x", "x", "", "0.1"), "\"engine\""));
  CHECK(bad(R"({"format":"ignis-plugin","version":1,"id":"x","name":"x","engine":"0.1.2","library":"../evil"})", "\"library\""));
  CHECK(bad(R"({"format":"ignis-plugin","version":1,"id":"x","name":"x","engine":"0.1.2","library":"a/b"})", "\"library\""));
  CHECK(bad(manifest("x", "x", R"(,"contexts":["server"])"), "\"contexts\""));
  CHECK(bad(manifest("x", "x", R"(,"contexts":[])"), "\"contexts\""));
  CHECK(bad(manifest("x", "x", R"(,"enabled_by_default":"yes")"), "enabled_by_default"));
  CHECK(plugin_id_ok("a.b-c_d") && !plugin_id_ok("") && !plugin_id_ok("a/b") && !plugin_id_ok("a b"));

  // ---- the choices file
  const fs::path root = fs::temp_directory_path() / ("ignis_test_plugins_" + std::to_string(std::rand()));
  fs::remove_all(root);
  const fs::path project = root / "project";
  std::map<std::string, bool> ch;
  CHECK(load_plugin_choices(plugins_config_path(project.string()), &ch, &err) && ch.empty());   // missing: empty
  CHECK(save_plugin_choices(plugins_config_path(project.string()), {{"a", true}, {"b", false}}, &err));
  CHECK(load_plugin_choices(plugins_config_path(project.string()), &ch, &err) && ch.size() == 2 && ch["a"] && !ch["b"]);
  write(plugins_config_path(project.string()), "nope");
  CHECK(!load_plugin_choices(plugins_config_path(project.string()), &ch, &err));
  fs::remove(plugins_config_path(project.string()));

  // ---- discovery + loading: copy the built hello plugin into an engine folder and a project folder
  const fs::path hello_src(IGNIS_HELLO_PLUGIN_DIR);
  const std::string libname = expand_script_path("{lib:hello}");
  CHECK(fs::exists(hello_src / libname));
  const fs::path engine = root / "engine_plugins";
  fs::create_directories(engine / "hello");
  fs::copy_file(hello_src / libname, engine / "hello" / libname);
  write(engine / "hello" / "hello.ignisplugin", manifest("ignis.hello", "Hello"));                              // off by default
  fs::create_directories(engine / "auto");
  fs::copy_file(hello_src / libname, engine / "auto" / libname);
  write(engine / "auto" / "auto.ignisplugin", manifest("auto.on", "Auto", R"(,"enabled_by_default":true)"));   // on by default
  write(engine / "old" / "old.ignisplugin", manifest("old.engine", "Old", R"(,"enabled_by_default":true)", "9.9.0"));   // another engine version
  write(engine / "nolib" / "x.ignisplugin", manifest("no.lib", "NoLib", R"(,"enabled_by_default":true)"));              // no library
  write(engine / "game" / "g.ignisplugin", manifest("game.only", "GameOnly", R"(,"enabled_by_default":true,"contexts":["runtime"])"));
  write(engine / "broken" / "b.ignisplugin", "{ not json");
  fs::create_directories(engine / "not_a_plugin");

  std::vector<std::string> lines;
  auto log = [&](uint32_t level, const std::string& s) { lines.push_back(std::to_string(level) + " " + s); std::printf("  [%u] %s\n", level, s.c_str()); };
  {
    PluginManager pm(IGNIS_PLUGIN_EDITOR, log);
    pm.scan(engine.string(), project.string());
    CHECK(pm.plugins().size() == 5);   // broken + not_a_plugin skipped
    PluginManager::Plugin* hello = pm.find("ignis.hello");
    PluginManager::Plugin* autop = pm.find("auto.on");
    CHECK(hello && !hello->enabled && hello->state == PluginManager::State::Off);
    CHECK(autop && autop->enabled && autop->state == PluginManager::State::Loaded && autop->has_frame && autop->has_panel);
    CHECK(pm.find("old.engine")->state == PluginManager::State::Failed && pm.find("old.engine")->error.find("9.9.0") != std::string::npos);
    CHECK(pm.find("no.lib")->state == PluginManager::State::Failed && pm.find("no.lib")->error.find("build it first") != std::string::npos);
    CHECK(pm.find("game.only")->state == PluginManager::State::OtherContext);
    CHECK(pm.loaded_count() == 1);
    bool warned_broken = false, logged_from_plugin = false;
    for (const std::string& l : lines) {
      warned_broken |= l.find("b.ignisplugin") != std::string::npos;
      logged_from_plugin |= l.find("Auto: hello: loaded in the editor") != std::string::npos;
    }
    CHECK(warned_broken && logged_from_plugin);

    // turn hello on: loaded now and remembered
    CHECK(pm.set_enabled("ignis.hello", true));
    CHECK(hello->state == PluginManager::State::Loaded && pm.loaded_count() == 2);
    CHECK(load_plugin_choices(plugins_config_path(project.string()), &ch, &err) && ch.size() == 1 && ch["ignis.hello"]);
    for (int i = 0; i < 10; ++i) pm.frame(0.25f, i >= 6);
    CHECK(hello->frames == 10 && hello->time > 2.4 && hello->time < 2.6);
    // the panel through the stub table: the checkbox turns "log every second" on, the button logs the greeting
    IgnisPluginUi ui{};
    ui.size = sizeof ui;
    ui.text = ui_text; ui.text_disabled = ui_text; ui.separator = ui_sep; ui.same_line = ui_same; ui.button = ui_button; ui.checkbox = ui_check;
    ui.slider_float = ui_slider; ui.drag_int = ui_drag; ui.input_text = ui_input; ui.color_edit = ui_color;
    lines.clear();
    pm.draw_panel(*hello, ui);
    CHECK(g_stub.calls >= 9 && g_stub.buttons == 1);
    CHECK(!lines.empty() && lines.back().find("Hello: Hello from a plugin") != std::string::npos);
    lines.clear();
    pm.frame(1.0f, true);   // now logs once a second
    CHECK(!lines.empty() && lines.back().find("Hello from a plugin") != std::string::npos);
    // off: unloaded now (its unload hook reports the counts), remembered
    lines.clear();
    CHECK(pm.set_enabled("ignis.hello", false));
    CHECK(hello->state == PluginManager::State::Off && pm.loaded_count() == 1);
    bool unload_line = false;
    for (const std::string& l : lines) unload_line |= l.find("hello: unloaded after 11 frames (5 simulated), 1 clicks") != std::string::npos;
    CHECK(unload_line);
    CHECK(load_plugin_choices(plugins_config_path(project.string()), &ch, &err) && !ch["ignis.hello"]);
  }
  {
    // a project's own plugin replaces the engine's copy and starts on; the remembered "off" for ignis.hello still holds
    fs::create_directories(project / "plugins" / "auto");
    fs::copy_file(hello_src / libname, project / "plugins" / "auto" / libname);
    write(project / "plugins" / "auto" / "auto.ignisplugin", manifest("auto.on", "Auto (project)"));
    PluginManager pm(IGNIS_PLUGIN_RUNTIME, log);
    pm.scan(engine.string(), project.string());
    CHECK(pm.plugins().size() == 5);
    PluginManager::Plugin* autop = pm.find("auto.on");
    CHECK(autop && autop->source == PluginManager::Source::Project && autop->manifest.name == "Auto (project)" && autop->state == PluginManager::State::Loaded);
    CHECK(!autop->has_panel);   // no panels in the game
    CHECK(pm.find("ignis.hello")->state == PluginManager::State::Off);
    CHECK(pm.find("game.only")->state == PluginManager::State::Failed);   // runtime: it is loaded, and fails for its missing library
    pm.frame(0.016f, true);
    CHECK(autop->frames == 1);
  }
  {
    // no project: only engine plugins; turning one on is not saved anywhere
    PluginManager pm(IGNIS_PLUGIN_EDITOR, log);
    pm.scan(engine.string(), "");
    CHECK(pm.plugins().size() == 5 && pm.project_dir().empty());
    CHECK(pm.set_enabled("ignis.hello", true) && pm.loaded_count() == 2);
    pm.unload_all();
    CHECK(pm.loaded_count() == 0);
  }
  fs::remove_all(root);
  std::printf("plugins: ok\n");
  return 0;
}
