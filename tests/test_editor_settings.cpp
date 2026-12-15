// The editor's settings file (engine/editor/editor_settings.h): shortcut text, defaults and overrides, conflicts, recent projects, ranges,
// round trips, damaged and hostile files, and the atomic save.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <string>

#include "check.h"
#include "editor/editor_settings.h"
#include "scene/json.h"

using namespace ignis::editor;
namespace fs = std::filesystem;

namespace {
Shortcut sc(const char* t) { Shortcut s; CHECK(parse_shortcut(t, &s)); return s; }
void write(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }
}  // namespace

int main() {
  // ---- shortcut text ----
  {
    Shortcut s;
    CHECK(parse_shortcut("Ctrl+Shift+S", &s) && s.mods == (Shortcut::kCtrl | Shortcut::kShift) && s.key == "S");
    CHECK(format_shortcut(s) == "Ctrl+Shift+S");
    CHECK(parse_shortcut(" shift + ctrl + F5 ", &s) && format_shortcut(s) == "Ctrl+Shift+F5");   // order and case of modifiers do not matter
    CHECK(parse_shortcut("Control+Alt+Super+Keypad7", &s) && format_shortcut(s) == "Ctrl+Alt+Super+Keypad7");
    CHECK(parse_shortcut("", &s) && !s.bound() && format_shortcut(s).empty());
    CHECK(parse_shortcut("Delete", &s) && s.mods == 0 && s.key == "Delete");
    CHECK(!parse_shortcut("Hyper+S", &s));
    CHECK(!parse_shortcut("Ctrl+", &s));
    CHECK(!parse_shortcut("Ctrl+Shift", &s));
    CHECK(!parse_shortcut("+", &s));
    // every default chord parses, ids are unique, and the defaults do not collide
    std::set<std::string> ids;
    for (const EditorAction& a : editor_actions()) {
      CHECK(ids.insert(a.id).second);
      CHECK(parse_shortcut(a.default_chord, &s) && s.bound());
      CHECK(find_action(a.id) == &a);
    }
    CHECK(!find_action("no.such"));
    CHECK(EditorSettings().conflicts().empty());
  }
  // ---- overrides and conflicts ----
  {
    EditorSettings s;
    CHECK(s.shortcut("file.save") == sc("Ctrl+S"));
    s.set_shortcut("file.save", sc("Ctrl+Alt+S"));
    CHECK(s.shortcut("file.save") == sc("Ctrl+Alt+S") && s.shortcuts.size() == 1);
    s.set_shortcut("file.save", sc("Ctrl+S"));   // back to the default: no override stored
    CHECK(s.shortcuts.empty());
    s.set_shortcut("no.such", sc("Ctrl+Q"));
    CHECK(s.shortcuts.empty());
    s.set_shortcut("edit.duplicate", sc("Ctrl+S"));
    const auto c = s.conflicts();
    CHECK(c.size() == 1 && c[0].first == "file.save" && c[0].second == "edit.duplicate");
    s.set_shortcut("edit.duplicate", Shortcut{});   // unbinding is an override too
    CHECK(!s.shortcut("edit.duplicate").bound() && s.conflicts().empty());
    CHECK(!s.shortcut("no.such").bound());
  }
  // ---- recent projects ----
  {
    EditorSettings s;
    for (int i = 0; i < 14; ++i) s.add_recent("/p/" + std::to_string(i) + ".ignis");
    CHECK(s.recent_projects.size() == EditorSettings::kMaxRecent && s.recent_projects.front() == "/p/13.ignis");
    s.add_recent("/p/./x/../9.ignis");   // the same file as /p/9.ignis: moved to the front, not added twice
    CHECK(s.recent_projects.size() == EditorSettings::kMaxRecent && s.recent_projects.front() == "/p/./x/../9.ignis");
    CHECK(std::count(s.recent_projects.begin(), s.recent_projects.end(), "/p/9.ignis") == 0);
    s.remove_recent("/p/9.ignis");
    CHECK(s.recent_projects.size() == EditorSettings::kMaxRecent - 1);
    s.add_recent("");
    CHECK(s.recent_projects.size() == EditorSettings::kMaxRecent - 1);
  }
  // ---- round trip ----
  {
    EditorSettings s;
    s.accent[0] = 0.2f; s.accent[1] = 0.6f; s.accent[2] = 1.f;
    s.ui_scale = 1.25f;
    s.snap = true; s.snap_move = 0.25f; s.snap_rotate = 15.f; s.snap_scale = 0.5f;
    s.camera_speed = 12.f;
    s.custom_title_bar = false;
    s.present_mode = 2;
    s.add_recent("C:/Games/My \"Quoted\" Project/game.ignis");
    s.add_recent("/home/a/b.ignis");
    s.set_shortcut("sim.play", sc("Ctrl+P"));
    s.workspace = "particles";
    s.layouts["level_design"] = "[Window][Viewport]\nPos=0,0\nSize=100,100\n";
    s.layouts["particles"] = "";
    std::vector<std::string> w;
    const EditorSettings r = settings_from_json(settings_to_json(s), &w);
    CHECK(w.empty());
    for (int i = 0; i < 3; ++i) CHECK(r.accent[i] == s.accent[i]);
    CHECK(r.ui_scale == 1.25f && r.snap && r.snap_move == 0.25f && r.snap_rotate == 15.f && r.snap_scale == 0.5f && r.camera_speed == 12.f && !r.custom_title_bar && r.present_mode == 2);
    CHECK(r.recent_projects == s.recent_projects);
    CHECK(r.shortcuts == s.shortcuts && r.shortcut("sim.play") == sc("Ctrl+P"));
    CHECK(r.workspace == "particles" && r.layouts == s.layouts);
  }
  // ---- damaged, hostile and partial content ----
  {
    std::vector<std::string> w;
    EditorSettings r = settings_from_json(R"({"format":"ignis-editor-settings","version":1,"ui_scale":"big","accent":[1,2],"snap":{"enabled":1,"move":-5,"rotate":1e30},
      "camera_speed":null,"recent_projects":["a.ignis",3,"","a.ignis"],"shortcuts":{"file.save":"Hyper+S","edit.copy":7,"bogus.action":"Ctrl+B","sim.step":"F11"},
      "layouts":{"level_design":5,"particles":"x"},"workspace":[],"custom_title_bar":"no","present":"sometimes","extra":{"anything":true}})", &w);
    CHECK(r.custom_title_bar);                                   // not a boolean: default
    CHECK(r.present_mode == 0);                                  // unknown mode: vsync
    CHECK(r.ui_scale == 1.f);                                    // wrong type: default
    CHECK(r.accent[0] == EditorSettings().accent[0]);            // two numbers: default
    CHECK(!r.snap);                                              // 1 is not a boolean
    CHECK(r.snap_move == 0.001f && r.snap_rotate == 180.f);     // clamped
    CHECK(r.camera_speed == 4.f);
    CHECK(r.recent_projects.size() == 1 && r.recent_projects[0] == "a.ignis");   // non-strings, empties and duplicates dropped
    CHECK(r.shortcut("file.save") == sc("Ctrl+S") && r.shortcut("edit.copy") == sc("Ctrl+C") && r.shortcut("sim.step") == sc("F11"));
    CHECK(r.layouts.size() == 1 && r.layouts.at("particles") == "x");
    CHECK(r.workspace == "level_design");
    CHECK(w.size() >= 9);
    for (const std::string& x : w) std::printf("  warning: %s\n", x.c_str());
    // NaN, infinities and a huge scale
    w.clear();
    r = settings_from_json(R"({"ui_scale":1e308,"accent":[-1,0.5,9],"camera_speed":-3})", &w);
    CHECK(r.ui_scale == EditorSettings::kMaxScale && r.accent[0] == 0.f && r.accent[1] == 0.5f && r.accent[2] == 1.f && r.camera_speed == 0.1f && !w.empty());
    EditorSettings n;
    n.ui_scale = std::numeric_limits<float>::quiet_NaN();
    n.snap_move = std::numeric_limits<float>::infinity();
    n.clamp();
    CHECK(n.ui_scale == 1.f && n.snap_move == 100.f);
    // not an object, and a newer version
    w.clear();
    r = settings_from_json("[1,2,3]", &w);
    CHECK(r.ui_scale == 1.f && !w.empty());
    w.clear();
    r = settings_from_json(R"({"format":"ignis-editor-settings","version":99,"ui_scale":1.5})", &w);
    CHECK(r.ui_scale == 1.5f && w.size() == 1);
    bool threw = false;
    try { settings_from_json("{\"ui_scale\":", &w); } catch (const ignis::json::ParseError&) { threw = true; }
    CHECK(threw);
    // many overrides of the same id: the last one wins
    r = settings_from_json(R"({"shortcuts":{"file.save":"Ctrl+1","file.save":"Ctrl+2"}})", nullptr);
    CHECK(r.shortcut("file.save") == sc("Ctrl+2"));
  }
  // ---- files ----
  {
    const fs::path dir = fs::temp_directory_path() / "ignis_test_editor_settings";
    std::error_code ec;
    fs::remove_all(dir, ec);
    const fs::path file = dir / "nested" / "editor.json";
    EditorSettings s;
    std::vector<std::string> w;
    CHECK(load_settings(file.string(), &s, &w) && w.empty() && s.ui_scale == 1.f);   // missing: defaults, no warning
    s.ui_scale = 1.5f;
    s.add_recent("/x.ignis");
    std::string err;
    CHECK(save_settings(file.string(), s, &err));
    CHECK(fs::exists(file) && !fs::exists(file.string() + ".tmp"));
    EditorSettings r;
    CHECK(load_settings(file.string(), &r, &w) && w.empty() && r.ui_scale == 1.5f && r.recent_projects.size() == 1);
    s.ui_scale = 0.75f;
    CHECK(save_settings(file.string(), s, &err));   // replaces the existing file
    CHECK(load_settings(file.string(), &r, &w) && r.ui_scale == 0.75f);
    write(file, "{ not json");
    w.clear();
    CHECK(!load_settings(file.string(), &r, &w) && r.ui_scale == 1.f && w.size() == 1);
    write(file, "");
    w.clear();
    CHECK(!load_settings(file.string(), &r, &w) && w.size() == 1);
    CHECK(!save_settings("", s, &err) && !err.empty());
    CHECK(!save_settings((dir / "nested" / "editor.json" / "x" / "y.json").string(), s, &err));   // a file where a folder must be
    fs::remove_all(dir, ec);
  }
  // ---- default path ----
  {
#ifdef _WIN32
    _putenv_s("IGNIS_EDITOR_SETTINGS", "C:/custom/editor.json");
    CHECK(default_settings_path() == "C:/custom/editor.json");
    _putenv_s("IGNIS_EDITOR_SETTINGS", "");
    const std::string p = default_settings_path();
    CHECK(p.empty() || fs::path(p).filename() == "editor.json");
#else
    setenv("IGNIS_EDITOR_SETTINGS", "/custom/editor.json", 1);
    CHECK(default_settings_path() == "/custom/editor.json");
    unsetenv("IGNIS_EDITOR_SETTINGS");
    setenv("XDG_CONFIG_HOME", "/xdg", 1);
    CHECK(default_settings_path() == "/xdg/ignis/editor.json");
    setenv("XDG_CONFIG_HOME", "relative", 1);   // not absolute: ignored, as the XDG spec says
    setenv("HOME", "/home/u", 1);
    CHECK(default_settings_path() == "/home/u/.config/ignis/editor.json");
#endif
  }
  std::puts("editor settings ok");
  return 0;
}
