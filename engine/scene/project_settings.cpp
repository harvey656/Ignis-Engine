#include "scene/project_settings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <system_error>

#include "scene/input_map.h"
#include "scene/json.h"

namespace ignis {
namespace fs = std::filesystem;

namespace {
const char* const kPresentNames[] = {"vsync", "fast", "off", nullptr};
const char* const kGiQualityNames[] = {"low", "medium", "high", "epic", nullptr};
const char* const kWindowModes[] = {"windowed", "borderless", "fullscreen", nullptr};

using T = SettingField::Type;
#define IGNIS_FIELD(expr) static_cast<void* (*)(ProjectSettings&)>([](ProjectSettings& s) -> void* { return &(s.expr); })

std::vector<SettingField> make_fields() {
  return {
      // ---- rendering
      {"rendering", "present", "Rendering", "Frame presentation",
       "VSync waits for the display's refresh; Fast shows the newest frame without tearing; Off shows every frame at once (may tear).", T::Enum, 0, 0, kPresentNames,
       IGNIS_FIELD(rendering.present)},
      {"rendering", "max_fps", "Rendering", "Frame-rate cap", "Frames per second at most, on top of the presentation mode; 0 for no cap.", T::Float, 0, 1000, nullptr,
       IGNIS_FIELD(rendering.max_fps)},
      {"rendering", "shadows", "Effects", "Shadows", "Off turns shadows off in every scene.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(rendering.shadows)},
      {"rendering", "ssao", "Effects", "Ambient occlusion (SSAO)", "Off turns SSAO off in every scene; on lets scenes use it.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(rendering.ssao)},
      {"rendering", "bloom", "Effects", "Bloom", "Off turns bloom off in every scene; on lets scenes use it.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(rendering.bloom)},
      {"rendering", "taa", "Effects", "Temporal anti-aliasing", "Off turns TAA off in every scene; on lets scenes use it.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(rendering.taa)},
      {"rendering", "dof", "Effects", "Depth of field", "Off turns depth of field off in every scene; on lets scenes use it.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(rendering.dof)},
      {"rendering", "gi", "Effects", "Lumina GI", "Off turns global illumination off: scenes with GI probes get the sky's ambient light only.", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(rendering.gi)},
      {"rendering", "gi_quality", "Effects", "GI quality",
       "Low: half the rays and probe updates, two levels at most, no rough reflections. Medium: three quarters. High: as authored. Epic: more rays, twice the updates.",
       T::Enum, 0, 0, kGiQualityNames, IGNIS_FIELD(rendering.gi_quality)},
      {"rendering", "auto_exposure", "Effects", "Auto exposure", "Off keeps the exposure fixed even where a sky asks for eye adaptation.", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(rendering.auto_exposure)},
      {"rendering", "clusters", "Performance", "Cluster rendering", "Splits meshes of 2048+ triangles into clusters picked on the GPU by screen size.", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(rendering.clusters)},
      {"rendering", "cluster_pixels", "Performance", "Cluster error (pixels)", "How far a simplified cluster may stray on screen.", T::Float, 0.1, 16, nullptr,
       IGNIS_FIELD(rendering.cluster_pixels)},
      {"rendering", "occlusion", "Performance", "CPU occlusion culling", "Skips opaque objects hidden behind others (rasterised on the CPU).", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(rendering.occlusion)},
      {"rendering", "gpu_hiz", "Performance", "GPU occlusion (Hi-Z)", "Clusters hidden in last frame's depth are skipped (needs cluster rendering).", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(rendering.gpu_hiz)},
      {"rendering", "hiz_two_phase", "Performance", "Two-phase Hi-Z", "Re-tests what last frame hid against this frame's depth: no one-frame pop-in.", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(rendering.hiz_two_phase)},
      {"rendering", "pvs", "Performance", "BSP visibility (brushes)", "Builds a BSP tree with portals from the brushes and skips what no portal lets the camera see.",
       T::Bool, 0, 0, nullptr, IGNIS_FIELD(rendering.pvs)},
      // ---- engine
      {"engine", "physics_hz", "Engine", "Physics rate (Hz)", "Fixed physics steps per second.", T::Float, 10, 1000, nullptr, IGNIS_FIELD(engine.physics_hz)},
      {"engine", "max_physics_steps", "Engine", "Physics steps per frame (max)", "Time beyond this many steps is dropped, so a slow frame slows the game.", T::Int, 1, 64, nullptr,
       IGNIS_FIELD(engine.max_physics_steps)},
      {"engine", "time_scale", "Engine", "Time scale", "Game seconds per real second (0.5 is slow motion).", T::Float, 0, 100, nullptr, IGNIS_FIELD(engine.time_scale)},
      {"engine", "max_frame_time", "Engine", "Longest frame (s)", "A longer frame (a hitch, a breakpoint) counts as this long.", T::Float, 0.005, 1, nullptr,
       IGNIS_FIELD(engine.max_frame_time)},
      {"engine", "job_threads", "Engine", "Worker threads", "Threads for engine jobs; 0 for one per core.", T::UInt, 0, 256, nullptr, IGNIS_FIELD(engine.job_threads)},
      {"engine", "streaming", "Streaming", "Resource streaming", "Load texture and mesh detail as the camera needs it, within a budget.", T::Bool, 0, 0, nullptr,
       IGNIS_FIELD(engine.streaming)},
      {"engine", "stream_budget_mb", "Streaming", "Streaming budget (MB)", "Texture memory the streamer may use.", T::UInt, 16, 65536, nullptr, IGNIS_FIELD(engine.stream_budget_mb)},
      {"engine", "stream_radius", "Streaming", "Streaming radius (m)", "Voxel chunks and scatter cells farther than this are not meshed.", T::Float, 10, 100000, nullptr,
       IGNIS_FIELD(engine.stream_radius)},
      // ---- window
      {"window", "width", "Window", "Width", "Window width in pixels at start.", T::UInt, 320, 16384, nullptr, IGNIS_FIELD(window.width)},
      {"window", "height", "Window", "Height", "Window height in pixels at start.", T::UInt, 200, 16384, nullptr, IGNIS_FIELD(window.height)},
      {"window", "mode", "Window", "Mode", "Windowed, borderless (fills the screen) or fullscreen (changes the display mode to the window's size).", T::Enum, 0, 0, kWindowModes,
       IGNIS_FIELD(window.mode)},
      {"window", "resizable", "Window", "Resizable", "Whether the player can resize the window.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(window.resizable)},
      {"window", "maximized", "Window", "Start maximised", "Open the window maximised (windowed mode).", T::Bool, 0, 0, nullptr, IGNIS_FIELD(window.maximized)},
      {"window", "title", "Window", "Title", "The window's title; empty for the project's name.", T::String, 0, 0, nullptr, IGNIS_FIELD(window.title)},
      // ---- audio
      {"audio", "enabled", "Audio", "Audio output", "Off runs the game silent (no audio device is opened).", T::Bool, 0, 0, nullptr, IGNIS_FIELD(audio.enabled)},
      {"audio", "channels", "Audio", "Output channels", "1, 2 (stereo), 4, 6 (5.1) or 8 (7.1).", T::UInt, 1, 8, nullptr, IGNIS_FIELD(audio.channels)},
      {"audio", "binaural", "Audio", "Binaural (headphones)", "Spatial sound for headphones instead of panning.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(audio.binaural)},
      {"audio", "master_db", "Audio", "Master volume (dB)", "The whole mix.", T::Float, -96, 12, nullptr, IGNIS_FIELD(audio.master_db)},
      {"audio", "sfx_db", "Audio", "Effects volume (dB)", "The sfx bus.", T::Float, -96, 12, nullptr, IGNIS_FIELD(audio.sfx_db)},
      {"audio", "music_db", "Audio", "Music volume (dB)", "The music bus.", T::Float, -96, 12, nullptr, IGNIS_FIELD(audio.music_db)},
      {"audio", "voice_db", "Audio", "Voice volume (dB)", "The voice bus.", T::Float, -96, 12, nullptr, IGNIS_FIELD(audio.voice_db)},
      {"audio", "ambient_db", "Audio", "Ambient volume (dB)", "The ambient bus.", T::Float, -96, 12, nullptr, IGNIS_FIELD(audio.ambient_db)},
      // ---- input
      {"input", "mouse_sensitivity", "Input", "Mouse sensitivity", "Scales mouse look.", T::Float, 0.01, 20, nullptr, IGNIS_FIELD(input.mouse_sensitivity)},
      {"input", "invert_y", "Input", "Invert mouse Y", "Moving the mouse up looks down.", T::Bool, 0, 0, nullptr, IGNIS_FIELD(input.invert_y)},
  };
}
#undef IGNIS_FIELD

const char* const kSections[] = {"rendering", "engine", "window", "audio", "input"};

size_t option_count(const char* const* o) { size_t n = 0; while (o && o[n]) ++n; return n; }

// The shortest decimal that reads back as the same float: 0.1f is written "0.1", not 0.10000000149011612.
double fl(float f) {
  char b[32];
  for (int p = 1; p <= 9; ++p) {
    std::snprintf(b, sizeof b, "%.*g", p, double(f));
    if (std::strtof(b, nullptr) == f) break;
  }
  return std::strtod(b, nullptr);
}

double clampd(double v, double lo, double hi, double fallback) { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; }

void clamp_field(const SettingField& f, ProjectSettings& s, const ProjectSettings& d) {
  ProjectSettings& dd = const_cast<ProjectSettings&>(d);
  switch (f.type) {
    case T::Float: { float* v = static_cast<float*>(f.ptr(s)); *v = float(clampd(*v, f.min, f.max, *static_cast<float*>(f.ptr(dd)))); break; }
    case T::Int: { int* v = static_cast<int*>(f.ptr(s)); *v = std::clamp(*v, int(f.min), int(f.max)); break; }
    case T::UInt: { uint32_t* v = static_cast<uint32_t*>(f.ptr(s)); *v = std::clamp(*v, uint32_t(f.min), uint32_t(f.max)); break; }
    case T::Enum: { uint32_t* v = static_cast<uint32_t*>(f.ptr(s)); if (*v >= option_count(f.options)) *v = *static_cast<uint32_t*>(f.ptr(dd)); break; }
    default: break;
  }
}

json::Value field_to_json(const SettingField& f, ProjectSettings& s) {
  switch (f.type) {
    case T::Bool: return json::Value(*static_cast<bool*>(f.ptr(s)));
    case T::Float: return json::Value(fl(*static_cast<float*>(f.ptr(s))));
    case T::Int: return json::Value(double(*static_cast<int*>(f.ptr(s))));
    case T::UInt: return json::Value(double(*static_cast<uint32_t*>(f.ptr(s))));
    case T::Enum: return json::Value(std::string(f.options[*static_cast<uint32_t*>(f.ptr(s))]));
    case T::String: return json::Value(*static_cast<std::string*>(f.ptr(s)));
  }
  return {};
}

// Reads one value; false (and the value unchanged) when its type is wrong.
bool field_from_json(const SettingField& f, const json::Value& v, ProjectSettings& s) {
  switch (f.type) {
    case T::Bool: if (!v.is_bool()) return false; *static_cast<bool*>(f.ptr(s)) = v.as_bool(); return true;
    case T::Float: {   // a huge finite number clamps later; only NaN / infinity fall back to the default
      if (!v.is_number()) return false;
      const double d = v.as_number();
      *static_cast<float*>(f.ptr(s)) = std::isfinite(d) ? float(std::clamp(d, -3.0e38, 3.0e38)) : std::numeric_limits<float>::quiet_NaN();
      return true;
    }
    case T::Int: {
      if (!v.is_number() || !std::isfinite(v.as_number())) return false;
      *static_cast<int*>(f.ptr(s)) = int(std::clamp(std::round(v.as_number()), -2147483648.0, 2147483647.0));
      return true;
    }
    case T::UInt: {
      if (!v.is_number() || !std::isfinite(v.as_number())) return false;
      *static_cast<uint32_t*>(f.ptr(s)) = uint32_t(std::clamp(std::round(v.as_number()), 0.0, 4294967295.0));
      return true;
    }
    case T::Enum: {
      if (!v.is_string()) return false;
      for (size_t i = 0; f.options[i]; ++i)
        if (v.as_string() == f.options[i]) { *static_cast<uint32_t*>(f.ptr(s)) = uint32_t(i); return true; }
      return false;
    }
    case T::String: {
      if (!v.is_string() || v.as_string().size() > 256) return false;
      *static_cast<std::string*>(f.ptr(s)) = v.as_string();
      return true;
    }
  }
  return false;
}

std::string type_word(const SettingField& f) {
  switch (f.type) {
    case T::Bool: return "true / false";
    case T::Float: case T::Int: case T::UInt: return "a number";
    case T::String: return "a string (at most 256 bytes)";
    case T::Enum: {
      std::string o;
      for (size_t i = 0; f.options[i]; ++i) o += std::string(i ? ", " : "one of ") + "\"" + f.options[i] + "\"";
      return o;
    }
  }
  return "?";
}
}  // namespace

const std::vector<SettingField>& project_setting_fields() {
  static const std::vector<SettingField> fields = make_fields();
  return fields;
}

std::string setting_value_text(const SettingField& f, const ProjectSettings& s) {
  return field_to_json(f, const_cast<ProjectSettings&>(s)).dump(0);
}

const SettingField* find_setting_field(const std::string& id) {
  for (const SettingField& f : project_setting_fields())
    if (id.size() == std::strlen(f.section) + 1 + std::strlen(f.key) && id.compare(0, std::strlen(f.section), f.section) == 0 &&
        id[std::strlen(f.section)] == '.' && id.compare(std::strlen(f.section) + 1, std::string::npos, f.key) == 0)
      return &f;
  return nullptr;
}

bool set_setting_value_text(const SettingField& f, ProjectSettings& s, const std::string& text) {
  json::Value v;
  if (f.type == T::String) v = json::Value(text);
  else if (f.type == T::Enum) v = json::Value(text.size() >= 2 && text.front() == '"' && text.back() == '"' ? text.substr(1, text.size() - 2) : text);
  else {
    try { v = json::Value::parse(text); } catch (...) { return false; }
  }
  ProjectSettings t = s;
  if (!field_from_json(f, v, t)) return false;
  clamp_field(f, t, ProjectSettings{});
  s = std::move(t);
  return true;
}

bool setting_is_default(const SettingField& f, const ProjectSettings& s) {
  static const ProjectSettings d;
  return setting_value_text(f, s) == setting_value_text(f, d);
}

void reset_setting(const SettingField& f, ProjectSettings& s) {
  ProjectSettings d;
  switch (f.type) {
    case T::Bool: *static_cast<bool*>(f.ptr(s)) = *static_cast<bool*>(f.ptr(d)); break;
    case T::Float: *static_cast<float*>(f.ptr(s)) = *static_cast<float*>(f.ptr(d)); break;
    case T::Int: *static_cast<int*>(f.ptr(s)) = *static_cast<int*>(f.ptr(d)); break;
    case T::UInt: case T::Enum: *static_cast<uint32_t*>(f.ptr(s)) = *static_cast<uint32_t*>(f.ptr(d)); break;
    case T::String: *static_cast<std::string*>(f.ptr(s)) = *static_cast<std::string*>(f.ptr(d)); break;
  }
}

bool setting_text_matches(const std::string& haystack, const std::string& query) {
  auto lower = [](std::string t) { for (char& c : t) c = char(std::tolower(static_cast<unsigned char>(c))); return t; };
  const std::string h = lower(haystack);
  std::istringstream words(lower(query));
  std::string w;
  while (words >> w)
    if (h.find(w) == std::string::npos) return false;
  return true;
}

bool setting_matches(const SettingField& f, const std::string& query) {
  std::string all = std::string(f.label) + ' ' + f.help + ' ' + f.section + ' ' + f.key + ' ' + f.section + '.' + f.key + ' ' + f.category;
  if (f.type == T::Enum) for (size_t i = 0; f.options[i]; ++i) all += std::string(" ") + f.options[i];
  return setting_text_matches(all, query);
}

std::vector<std::string> project_setting_categories() {
  std::vector<std::string> c;
  for (const SettingField& f : project_setting_fields())
    if (std::find(c.begin(), c.end(), f.category) == c.end()) c.emplace_back(f.category);
  return c;
}

bool input_action_name_ok(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  for (unsigned char c : name)
    if (!(std::isalnum(c) || c == '_' || c == '.' || c == '-')) return false;
  return true;
}

void ProjectSettings::clamp() {
  const ProjectSettings d;
  for (const SettingField& f : project_setting_fields()) clamp_field(f, *this, d);
  if (window.title.size() > 256) window.title.resize(256);
  // the scene defaults: the same ranges as the renderer would accept
  RenderSettings& r = rendering.scene_defaults;
  auto c = [](float& v, float lo, float hi, float def) { v = std::isfinite(v) ? std::clamp(v, lo, hi) : def; };
  const RenderSettings rd;
  c(r.shadow_softness, 0.f, 20.f, rd.shadow_softness);
  c(r.ssao_radius, 0.01f, 10.f, rd.ssao_radius);
  c(r.ssao_strength, 0.f, 4.f, rd.ssao_strength);
  c(r.bloom_threshold, 0.f, 100.f, rd.bloom_threshold);
  c(r.bloom_intensity, 0.f, 10.f, rd.bloom_intensity);
  c(r.taa_blend, 0.01f, 1.f, rd.taa_blend);
  c(r.env_intensity, 0.f, 100.f, rd.env_intensity);
  for (int i = 0; i < 3; ++i) {
    c(r.sky_top[i], 0.f, 100.f, rd.sky_top[i]);
    c(r.sky_horizon[i], 0.f, 100.f, rd.sky_horizon[i]);
    c(r.ground[i], 0.f, 100.f, rd.ground[i]);
  }
  c(r.post.exposure, 0.f, 100.f, rd.post.exposure);
  c(r.post.contrast, 0.f, 4.f, rd.post.contrast);
  c(r.post.saturation, 0.f, 4.f, rd.post.saturation);
  c(r.post.vignette, 0.f, 1.f, rd.post.vignette);
  c(r.post.dof_focus, 0.f, 100000.f, rd.post.dof_focus);
  c(r.post.dof_range, 0.f, 100000.f, rd.post.dof_range);
  c(r.post.dof_blur, 0.f, 64.f, rd.post.dof_blur);
  // actions: valid unique names, at most kMaxKeys non-empty keys each
  std::vector<InputAction> kept;
  for (InputAction& a : input.actions) {
    if (!input_action_name_ok(a.name) || kept.size() >= kMaxActions) continue;
    if (std::any_of(kept.begin(), kept.end(), [&](const InputAction& k) { return k.name == a.name; })) continue;
    a.keys.erase(std::remove_if(a.keys.begin(), a.keys.end(), [](const std::string& k) { return k.empty() || k.size() > 32; }), a.keys.end());
    if (a.keys.size() > InputAction::kMaxKeys) a.keys.resize(InputAction::kMaxKeys);
    kept.push_back(std::move(a));
  }
  input.actions = std::move(kept);
}

const InputAction* ProjectSettings::find_action(const std::string& name) const {
  for (const InputAction& a : input.actions)
    if (a.name == name) return &a;
  return nullptr;
}

std::string project_settings_path(const std::string& project_dir) { return (fs::path(project_dir) / "config" / "settings.json").string(); }

std::string project_settings_to_json(const ProjectSettings& in) {
  ProjectSettings s = in;
  json::Value root = json::Value::object();
  root.set("format", "ignis-project-settings");
  root.set("version", ProjectSettings::kFormatVersion);
  for (const char* sec : kSections) {
    json::Value o = json::Value::object();
    for (const SettingField& f : project_setting_fields())
      if (!std::strcmp(f.section, sec)) o.set(f.key, field_to_json(f, s));
    if (!std::strcmp(sec, "rendering")) o.set("scene_defaults", render_settings_to_json(s.rendering.scene_defaults));
    if (!std::strcmp(sec, "input")) {
      json::Value acts = json::Value::object();
      for (const InputAction& a : s.input.actions) {
        json::Value keys = json::Value::array();
        for (const std::string& k : a.keys) keys.push(k);
        acts.set(a.name, keys);
      }
      o.set("actions", acts);
    }
    root.set(sec, o);
  }
  return root.dump(2) + "\n";
}

ProjectSettings project_settings_from_json(const std::string& text, std::vector<std::string>* warnings) {
  auto warn = [&](const std::string& w) { if (warnings) warnings->push_back("project settings: " + w); };
  const json::Value root = json::Value::parse(text);
  ProjectSettings s;
  if (!root.is_object()) { warn("not a JSON object; using the defaults"); return s; }
  if (const json::Value* f = root.find("format"); !f || !f->is_string() || f->as_string() != "ignis-project-settings")
    warn("missing or unknown \"format\"; reading it anyway");
  if (const json::Value* v = root.find("version"); v && v->is_number() && v->as_number() > ProjectSettings::kFormatVersion)
    warn("written by a newer engine (version " + std::to_string(int(v->as_number())) + "); unknown entries are ignored");
  for (const auto& [key, value] : root.as_object()) {
    if (key == "format" || key == "version") continue;
    if (std::find_if(std::begin(kSections), std::end(kSections), [&](const char* x) { return key == x; }) == std::end(kSections)) {
      warn("unknown section \"" + key + "\" ignored");
      continue;
    }
    if (!value.is_object()) { warn("\"" + key + "\" is not an object"); continue; }
    for (const auto& [k, v] : value.as_object()) {
      const std::string where = key + "." + k;
      if (key == "rendering" && k == "scene_defaults") {
        if (!v.is_object()) { warn("\"" + where + "\" is not an object"); continue; }
        for (const auto& [rk, rv] : v.as_object()) {   // key by key, so one bad entry does not lose the rest
          json::Value one = json::Value::object();
          one.set(rk, rv);
          RenderSettings r = s.rendering.scene_defaults;
          try {
            render_settings_from_json(one, r);
            s.rendering.scene_defaults = r;
          } catch (const std::exception& e) {
            warn("\"" + where + "." + rk + "\": " + e.what());
          }
        }
        continue;
      }
      if (key == "input" && k == "actions") {
        if (!v.is_object()) { warn("\"input.actions\" is not an object of name: [keys]"); continue; }
        for (const auto& [name, keys] : v.as_object()) {
          if (!input_action_name_ok(name)) { warn("action \"" + name + "\": a name is letters, digits, '_', '.' or '-' (at most 64)"); continue; }
          if (s.find_action(name)) { warn("action \"" + name + "\" is listed twice; the first is kept"); continue; }
          if (s.input.actions.size() >= ProjectSettings::kMaxActions) { warn("more than 256 actions; the rest are ignored"); break; }
          InputAction a;
          a.name = name;
          const json::Value::Array* arr = keys.is_array() ? &keys.as_array() : nullptr;
          auto add_key = [&](const std::string& k) {   // known names in their usual spelling; an unknown one is kept (it may be a typo to fix) but never matches
            const InputKey key = parse_input_key(k);
            if (key == InputKey::None) warn("action \"" + name + "\": unknown key \"" + k + "\" (see docs/PROJECTS.md for the key names)");
            a.keys.push_back(key == InputKey::None ? k : std::string(input_key_name(key)));
          };
          if (keys.is_string() && !keys.as_string().empty() && keys.as_string().size() <= 32) add_key(keys.as_string());
          else if (!arr) warn("action \"" + name + "\": not a list of key names");
          if (arr)
            for (const json::Value& kv : *arr) {
              if (kv.is_string() && !kv.as_string().empty() && kv.as_string().size() <= 32) add_key(kv.as_string());
              else warn("action \"" + name + "\": a key is not a name of at most 32 bytes");
            }
          if (a.keys.size() > InputAction::kMaxKeys) { warn("action \"" + name + "\": more than 8 keys; the rest are ignored"); a.keys.resize(InputAction::kMaxKeys); }
          s.input.actions.push_back(std::move(a));
        }
        continue;
      }
      const SettingField* f = nullptr;
      for (const SettingField& x : project_setting_fields())
        if (key == x.section && k == x.key) { f = &x; break; }
      if (!f) { warn("unknown setting \"" + where + "\" ignored"); continue; }
      if (!field_from_json(*f, v, s)) warn("\"" + where + "\" is not " + type_word(*f));
    }
  }
  const std::string before = project_settings_to_json(s);
  s.clamp();
  if (project_settings_to_json(s) != before) warn("some values were out of range and were adjusted");
  return s;
}

bool load_project_settings(const std::string& path, ProjectSettings* out, std::vector<std::string>* warnings) {
  *out = ProjectSettings();
  std::error_code ec;
  if (path.empty() || !fs::exists(path, ec)) return true;
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (warnings) warnings->push_back("project settings: cannot read " + path); return false; }
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    *out = project_settings_from_json(ss.str(), warnings);
  } catch (const std::exception& e) {
    if (warnings) warnings->push_back("project settings: " + path + " is not valid JSON (" + e.what() + "); using the defaults");
    *out = ProjectSettings();
    return false;
  }
  return true;
}

bool save_project_settings(const std::string& path, const ProjectSettings& s, std::string* error) {
  auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
  if (path.empty()) return fail("no settings path");
  std::error_code ec;
  const fs::path p(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  const fs::path tmp = p.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return fail("cannot write " + tmp.string());
    f << project_settings_to_json(s);
    f.flush();
    if (!f) { f.close(); fs::remove(tmp, ec); return fail("cannot write " + tmp.string()); }
  }
  fs::rename(tmp, p, ec);
  if (ec) { fs::remove(tmp, ec); return fail("cannot replace " + path + ": " + ec.message()); }
  return true;
}

}  // namespace ignis
