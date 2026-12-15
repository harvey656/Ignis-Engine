// Project settings (scene/project_settings.h): defaults, round trip, damaged and hostile files, the field table, and the sample projects' files.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

#include "check.h"
#include "scene/json.h"
#include "scene/project_settings.h"

using namespace ignis;

int main() {
  // ---- defaults and the field table ----
  {
    const ProjectSettings d;
    CHECK(d.rendering.present == 0 && d.rendering.max_fps == 0.f && d.rendering.shadows && !d.rendering.clusters);
    CHECK(d.engine.physics_hz == 120.f && d.engine.max_physics_steps == 8 && d.engine.time_scale == 1.f && d.engine.job_threads == 0);
    CHECK(d.window.width == 1280 && d.window.height == 720 && d.window.mode == uint32_t(WindowMode::Windowed) && d.window.resizable);
    CHECK(d.audio.enabled && d.audio.channels == 2 && d.input.actions.empty());
    const auto& fields = project_setting_fields();
    CHECK(fields.size() >= 30);
    ProjectSettings s;
    for (const SettingField& f : fields) {
      CHECK(f.ptr && f.ptr(s) != nullptr);
      CHECK(f.label && *f.label && f.help && *f.help && f.category && *f.category);
      if (f.type == SettingField::Type::Enum) CHECK(f.options && f.options[0]);
      for (const SettingField& g : fields)
        if (&f != &g) CHECK(!(std::string(f.section) == g.section && std::string(f.key) == g.key));   // keys are unique
    }
    // a clamped default stays the default
    ProjectSettings c;
    c.clamp();
    CHECK(project_settings_to_json(c) == project_settings_to_json(ProjectSettings()));
    CHECK(project_settings_path("proj") == (std::filesystem::path("proj") / "config" / "settings.json").string());
  }
  // ---- round trip ----
  {
    ProjectSettings s;
    s.rendering.present = 2;
    s.rendering.max_fps = 144.f;
    s.rendering.ssao = false;
    s.rendering.clusters = true;
    s.rendering.cluster_pixels = 2.5f;
    s.rendering.scene_defaults.bloom = 1;
    s.rendering.scene_defaults.bloom_intensity = 0.5f;
    s.rendering.scene_defaults.post.vignette = 0.25f;
    s.engine.physics_hz = 60.f;
    s.engine.max_physics_steps = 4;
    s.engine.time_scale = 0.5f;
    s.engine.job_threads = 3;
    s.engine.streaming = true;
    s.window.width = 1920; s.window.height = 1080;
    s.window.mode = uint32_t(WindowMode::Borderless);
    s.window.title = "My \"Game\"";
    s.audio.channels = 6;
    s.audio.music_db = -6.f;
    s.input.mouse_sensitivity = 0.75f;
    s.input.invert_y = true;
    s.input.actions = {{"jump", {"Space"}}, {"fire", {"MouseLeft", "Ctrl"}}};
    std::vector<std::string> w;
    const std::string text = project_settings_to_json(s);
    const ProjectSettings r = project_settings_from_json(text, &w);
    for (const std::string& x : w) std::printf("  unexpected warning: %s\n", x.c_str());
    CHECK(w.empty());
    CHECK(project_settings_to_json(r) == text);
    CHECK(r.rendering.present == 2 && r.rendering.max_fps == 144.f && !r.rendering.ssao && r.rendering.clusters && r.rendering.cluster_pixels == 2.5f);
    CHECK(r.rendering.scene_defaults.bloom == 1 && r.rendering.scene_defaults.bloom_intensity == 0.5f && r.rendering.scene_defaults.post.vignette == 0.25f);
    CHECK(r.engine.physics_hz == 60.f && r.engine.max_physics_steps == 4 && r.engine.time_scale == 0.5f && r.engine.job_threads == 3 && r.engine.streaming);
    CHECK(r.window.width == 1920 && r.window.mode == uint32_t(WindowMode::Borderless) && r.window.title == "My \"Game\"");
    CHECK(r.audio.channels == 6 && r.audio.music_db == -6.f && r.input.invert_y && r.input.mouse_sensitivity == 0.75f);
    CHECK(r.input.actions.size() == 2 && r.find_action("fire") && r.find_action("fire")->keys.size() == 2 && r.find_action("fire")->keys[1] == "Ctrl");
    CHECK(!r.find_action("crouch"));
    // the text names enums by word
    CHECK(text.find("\"present\": \"off\"") != std::string::npos && text.find("\"mode\": \"borderless\"") != std::string::npos);
    for (const SettingField& f : project_setting_fields()) CHECK(setting_value_text(f, r) == setting_value_text(f, s));
    // a partial file keeps the other defaults
    const ProjectSettings p = project_settings_from_json(R"({"format":"ignis-project-settings","version":1,"engine":{"time_scale":2}})", &w);
    CHECK(w.empty() && p.engine.time_scale == 2.f && p.engine.physics_hz == 120.f && p.window.width == 1280);
  }
  // ---- damaged, hostile and partial content ----
  {
    std::vector<std::string> w;
    const ProjectSettings r = project_settings_from_json(R"({"version":99,"rendering":{"present":"sometimes","max_fps":-5,"shadows":1,"bogus":true,
      "scene_defaults":{"bloom":true,"nonsense":3,"bloom_intensity":"lots","exposure":2}},
      "engine":{"physics_hz":1e300,"max_physics_steps":1000,"time_scale":-1,"job_threads":-4},
      "window":{"width":"wide","height":50,"mode":"tiny","title":7},
      "audio":{"channels":99,"master_db":-500},
      "input":{"actions":{"jump":["Space","",7,"Space2"],"bad name!":["X"],"many":["1","2","3","4","5","6","7","8","9","10"],"single":"F"}},
      "extra":{"x":1}})", &w);
    for (const std::string& x : w) std::printf("  warning: %s\n", x.c_str());
    CHECK(w.size() >= 14);
    CHECK(r.rendering.present == 0);                     // unknown name: default
    CHECK(r.rendering.max_fps == 0.f);                   // clamped
    CHECK(r.rendering.shadows);                          // 1 is not a boolean
    CHECK(r.rendering.scene_defaults.bloom == 1 && r.rendering.scene_defaults.post.exposure == 2.f);   // the good scene defaults survive the bad ones
    CHECK(r.rendering.scene_defaults.bloom_intensity == RenderSettings().bloom_intensity);
    CHECK(r.engine.physics_hz == 1000.f && r.engine.max_physics_steps == 64 && r.engine.time_scale == 0.f && r.engine.job_threads == 0);
    CHECK(r.window.width == 1280 && r.window.height == 200 && r.window.mode == 0 && r.window.title.empty());
    CHECK(r.audio.channels == 8 && r.audio.master_db == -96.f);
    CHECK(r.input.actions.size() == 3);
    CHECK(r.find_action("jump") && r.find_action("jump")->keys.size() == 2);
    CHECK(r.find_action("many") && r.find_action("many")->keys.size() == InputAction::kMaxKeys);
    CHECK(r.find_action("single") && r.find_action("single")->keys.size() == 1);
    CHECK(!r.find_action("bad name!"));
    // NaN / infinity survive nothing
    ProjectSettings n;
    n.engine.time_scale = std::numeric_limits<float>::quiet_NaN();
    n.rendering.cluster_pixels = std::numeric_limits<float>::infinity();
    n.rendering.scene_defaults.post.exposure = std::numeric_limits<float>::quiet_NaN();
    n.window.title = std::string(1000, 'x');
    n.input.actions = {{"a", {"X"}}, {"a", {"Y"}}, {"", {"Z"}}};
    n.clamp();
    CHECK(n.engine.time_scale == 1.f && n.rendering.cluster_pixels == 1.f && n.rendering.scene_defaults.post.exposure == 1.f);
    CHECK(n.window.title.size() == 256 && n.input.actions.size() == 1 && n.input.actions[0].keys[0] == "X");
    // not an object / not JSON
    w.clear();
    CHECK(project_settings_from_json("[1,2]", &w).engine.physics_hz == 120.f && !w.empty());
    bool threw = false;
    try { project_settings_from_json("{", nullptr); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    CHECK(input_action_name_ok("move.forward") && input_action_name_ok("jump_2") && !input_action_name_ok("a b") && !input_action_name_ok(std::string(65, 'a')));
  }
  // ---- files ----
  {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "ignis_project_settings_test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const std::string path = project_settings_path(dir.string());
    ProjectSettings s;
    std::vector<std::string> w;
    CHECK(load_project_settings(path, &s, &w) && w.empty());   // missing: defaults
    s.engine.time_scale = 3.f;
    s.input.actions = {{"jump", {"Space"}}};
    std::string err;
    CHECK(save_project_settings(path, s, &err));
    CHECK(!std::filesystem::exists(path + ".tmp"));
    ProjectSettings r;
    CHECK(load_project_settings(path, &r, &w) && w.empty() && r.engine.time_scale == 3.f && r.find_action("jump"));
    { std::FILE* f = std::fopen(path.c_str(), "wb"); std::fputs("{ not json", f); std::fclose(f); }
    CHECK(!load_project_settings(path, &r, &w) && !w.empty() && r.engine.time_scale == 1.f);
    std::filesystem::remove_all(dir, ec);
  }
  // ---- the editor window's helpers: find by id, set from text, defaults, reset, search ----
  {
    ProjectSettings s;
    const SettingField* hz = find_setting_field("engine.physics_hz");
    CHECK(hz && !find_setting_field("engine.nope") && !find_setting_field("physics_hz") && !find_setting_field("engine.physics_h"));
    CHECK(setting_is_default(*hz, s));
    CHECK(set_setting_value_text(*hz, s, "60") && s.engine.physics_hz == 60.f && !setting_is_default(*hz, s));
    CHECK(set_setting_value_text(*hz, s, "1e9") && s.engine.physics_hz == 1000.f);   // clamped
    CHECK(!set_setting_value_text(*hz, s, "fast") && s.engine.physics_hz == 1000.f);  // wrong type: unchanged
    reset_setting(*hz, s);
    CHECK(s.engine.physics_hz == 120.f && setting_is_default(*hz, s));
    const SettingField* present = find_setting_field("rendering.present");
    CHECK(present && set_setting_value_text(*present, s, "off") && s.rendering.present == 2 && !set_setting_value_text(*present, s, "sometimes"));
    const SettingField* bloom = find_setting_field("rendering.bloom");
    CHECK(bloom && set_setting_value_text(*bloom, s, "false") && !s.rendering.bloom && !set_setting_value_text(*bloom, s, "2"));
    const SettingField* title = find_setting_field("window.title");
    CHECK(title && set_setting_value_text(*title, s, "My \"Game\"") && s.window.title == "My \"Game\"");
    const SettingField* steps = find_setting_field("engine.max_physics_steps");
    CHECK(steps && set_setting_value_text(*steps, s, "0") && s.engine.max_physics_steps == 1);
    // search: every word, any case, in label / help / key / category / option names
    CHECK(setting_matches(*hz, "") && setting_matches(*hz, "PHYSICS rate") && setting_matches(*hz, "engine.physics_hz") && !setting_matches(*hz, "physics bloom"));
    CHECK(setting_matches(*present, "mailbox") == false && setting_matches(*present, "vsync") && setting_matches(*bloom, "effects"));
    size_t n = 0;
    for (const SettingField& f : project_setting_fields()) n += setting_matches(f, "volume");
    CHECK(n == 5);   // master, effects, music, voice, ambient
    const auto cats = project_setting_categories();
    CHECK(cats.size() >= 8 && cats[0] == "Rendering");
    for (const SettingField& f : project_setting_fields()) CHECK(std::find(cats.begin(), cats.end(), f.category) != cats.end());
  }
  // ---- the sample projects' settings files parse without a warning ----
  for (const auto& e : std::filesystem::directory_iterator(IGNIS_SAMPLE_PROJECTS)) {
    const std::string path = project_settings_path(e.path().string());
    if (!std::filesystem::exists(path)) continue;
    ProjectSettings s;
    std::vector<std::string> w;
    CHECK(load_project_settings(path, &s, &w));
    for (const std::string& x : w) std::printf("  %s: %s\n", path.c_str(), x.c_str());
    CHECK(w.empty());
  }
  std::printf("project_settings: ok\n");
  return 0;
}
