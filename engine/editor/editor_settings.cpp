#include "editor/editor_settings.h"
#include "scene/json.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace ignis::editor {
namespace fs = std::filesystem;

// ---- shortcuts -----------------------------------------------------------------------------------------------------------------
namespace {
struct ModName { uint8_t bit; const char* name; };
constexpr ModName kMods[] = {{Shortcut::kCtrl, "Ctrl"}, {Shortcut::kShift, "Shift"}, {Shortcut::kAlt, "Alt"}, {Shortcut::kSuper, "Super"}};

bool same_ci(const std::string& a, const char* b) {
  const size_t n = std::char_traits<char>::length(b);
  if (a.size() != n) return false;
  for (size_t i = 0; i < n; ++i)
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  return true;
}
std::string trim(const std::string& s) {
  const size_t b = s.find_first_not_of(" \t"), e = s.find_last_not_of(" \t");
  return b == std::string::npos ? std::string() : s.substr(b, e - b + 1);
}
}  // namespace

bool parse_shortcut(const std::string& text, Shortcut* out) {
  Shortcut s;
  const std::string t = trim(text);
  if (t.empty()) { *out = s; return true; }
  // split on '+', except a trailing '+' that is the key itself ("Ctrl++" is not used; "Keypad+" is ImGui's "KeypadAdd")
  std::vector<std::string> parts;
  size_t start = 0;
  for (size_t i = 0; i <= t.size(); ++i)
    if (i == t.size() || t[i] == '+') { parts.push_back(trim(t.substr(start, i - start))); start = i + 1; }
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    bool found = false;
    for (const ModName& m : kMods)
      if (same_ci(parts[i], m.name) || (m.bit == Shortcut::kCtrl && same_ci(parts[i], "Control"))) { s.mods |= m.bit; found = true; }
    if (!found) return false;
  }
  s.key = parts.back();
  if (s.key.empty()) return false;
  for (const ModName& m : kMods)
    if (same_ci(s.key, m.name)) return false;   // a modifier alone is no chord
  *out = s;
  return true;
}

std::string format_shortcut(const Shortcut& s) {
  if (!s.bound()) return {};
  std::string out;
  for (const ModName& m : kMods)
    if (s.mods & m.bit) { out += m.name; out += '+'; }
  return out + s.key;
}

const std::vector<EditorAction>& editor_actions() {
  static const std::vector<EditorAction> a = {
      {"file.new", "New Project", "File", "Ctrl+N"},
      {"file.open", "Open Project", "File", "Ctrl+O"},
      {"file.save", "Save", "File", "Ctrl+S"},
      {"file.save_as", "Save As", "File", "Ctrl+Shift+S"},
      {"edit.undo", "Undo", "Edit", "Ctrl+Z"},
      {"edit.redo", "Redo", "Edit", "Ctrl+Y"},
      {"edit.redo_alt", "Redo (second chord)", "Edit", "Ctrl+Shift+Z"},
      {"edit.cut", "Cut", "Edit", "Ctrl+X"},
      {"edit.copy", "Copy", "Edit", "Ctrl+C"},
      {"edit.paste", "Paste", "Edit", "Ctrl+V"},
      {"edit.paste_under", "Paste as children of the selection", "Edit", "Ctrl+Shift+V"},
      {"edit.duplicate", "Duplicate", "Edit", "Ctrl+D"},
      {"edit.delete", "Delete", "Edit", "Delete"},
      {"sim.play", "Play / resume", "Simulate", "F5"},
      {"sim.stop", "Stop", "Simulate", "Shift+F5"},
      {"sim.pause", "Pause", "Simulate", "F6"},
      {"sim.step", "Step", "Simulate", "F10"},
      {"tool.select", "Select tool", "Tools", "Q"},
      {"tool.translate", "Move tool", "Tools", "W"},
      {"tool.rotate", "Rotate tool", "Tools", "E"},
      {"tool.scale", "Scale tool", "Tools", "R"},
      {"tool.space", "Toggle local / world", "Tools", "X"},
      {"tool.box_select", "Box select tool", "Tools", "B"},
      {"tool.measure", "Measure tool", "Tools", "M"},
      {"tool.sculpt", "Terrain sculpt tool", "Tools", "Shift+S"},
      {"tool.paint", "Terrain paint tool", "Tools", "Shift+P"},
      {"tool.foliage", "Foliage brush", "Tools", "Shift+G"},
      {"tool.place", "Place tool", "Tools", "P"},
      {"tool.eyedropper", "Material eyedropper", "Tools", "I"},
      {"tool.brush", "Brush tool (level blockout)", "Tools", "Shift+B"},
      {"view.frame_selection", "Frame selection", "View", "F"},
      {"view.frame_all", "Frame all", "View", "Shift+F"},
      {"view.top", "Top view", "View", "Keypad7"},
      {"view.front", "Front view", "View", "Keypad1"},
      {"view.right", "Right view", "View", "Keypad3"},
      {"view.align_view", "Align view to selection", "View", "Alt+F"},
      {"view.align_selection", "Align selection to view", "View", "Ctrl+Alt+F"},
  };
  return a;
}

const EditorAction* find_action(const std::string& id) {
  for (const EditorAction& a : editor_actions())
    if (id == a.id) return &a;
  return nullptr;
}

// ---- settings -----------------------------------------------------------------------------------------------------------------
Shortcut EditorSettings::shortcut(const std::string& action) const {
  if (auto it = shortcuts.find(action); it != shortcuts.end()) return it->second;
  Shortcut s;
  if (const EditorAction* a = find_action(action)) parse_shortcut(a->default_chord, &s);
  return s;
}

void EditorSettings::set_shortcut(const std::string& action, const Shortcut& s) {
  const EditorAction* a = find_action(action);
  if (!a) return;
  Shortcut def;
  parse_shortcut(a->default_chord, &def);
  if (s == def) shortcuts.erase(action);
  else shortcuts[action] = s;
}

std::vector<std::pair<std::string, std::string>> EditorSettings::conflicts() const {
  std::vector<std::pair<std::string, std::string>> out;
  const auto& acts = editor_actions();
  for (size_t i = 0; i < acts.size(); ++i) {
    const Shortcut a = shortcut(acts[i].id);
    if (!a.bound()) continue;
    for (size_t j = i + 1; j < acts.size(); ++j)
      if (shortcut(acts[j].id) == a) out.emplace_back(acts[i].id, acts[j].id);
  }
  return out;
}

namespace {
std::string path_key(const std::string& p) {   // how two recent entries are compared: the normalised path, case-blind on Windows
  std::string k = fs::path(p).lexically_normal().generic_string();
#ifdef _WIN32
  std::transform(k.begin(), k.end(), k.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
  return k;
}
float clampf(float v, float lo, float hi, float fallback) { return std::isnan(v) ? fallback : std::min(std::max(v, lo), hi); }   // NaN: the default; infinities: the limit
}  // namespace

void EditorSettings::add_recent(const std::string& path) {
  if (path.empty()) return;
  remove_recent(path);
  recent_projects.insert(recent_projects.begin(), path);
  if (recent_projects.size() > kMaxRecent) recent_projects.resize(kMaxRecent);
}

void EditorSettings::remove_recent(const std::string& path) {
  const std::string k = path_key(path);
  recent_projects.erase(std::remove_if(recent_projects.begin(), recent_projects.end(), [&](const std::string& p) { return path_key(p) == k; }),
                        recent_projects.end());
}

void EditorSettings::clamp() {
  const EditorSettings d;
  if (present_mode > 2) present_mode = d.present_mode;
  if (asset_cache_gib > 1024) asset_cache_gib = 1024;
  for (int i = 0; i < 3; ++i) accent[i] = clampf(accent[i], 0.f, 1.f, d.accent[i]);
  ui_scale = clampf(ui_scale, kMinScale, kMaxScale, d.ui_scale);
  snap_move = clampf(snap_move, 0.001f, 100.f, d.snap_move);
  snap_rotate = clampf(snap_rotate, 0.1f, 180.f, d.snap_rotate);
  snap_scale = clampf(snap_scale, 0.001f, 10.f, d.snap_scale);
  camera_speed = clampf(camera_speed, 0.1f, 1000.f, d.camera_speed);
  if (recent_projects.size() > kMaxRecent) recent_projects.resize(kMaxRecent);
  if (workspace.empty()) workspace = d.workspace;
}

// ---- JSON ----------------------------------------------------------------------------------------------------------------------
std::string settings_to_json(const EditorSettings& s) {
  using json::Value;
  Value root = Value::object();
  root.set("format", "ignis-editor-settings");
  root.set("version", EditorSettings::kFormatVersion);
  Value accent = Value::array();
  for (float c : s.accent) accent.push(double(c));
  root.set("accent", accent);
  root.set("ui_scale", double(s.ui_scale));
  Value snap = Value::object();
  snap.set("enabled", s.snap);
  snap.set("move", double(s.snap_move));
  snap.set("rotate", double(s.snap_rotate));
  snap.set("scale", double(s.snap_scale));
  root.set("snap", snap);
  root.set("camera_speed", double(s.camera_speed));
  root.set("custom_title_bar", s.custom_title_bar);
  root.set("auto_reimport", s.auto_reimport);
  root.set("asset_cache_gib", double(s.asset_cache_gib));
  root.set("present", std::string(s.present_mode == 1 ? "fast" : s.present_mode == 2 ? "off" : "vsync"));
  Value recent = Value::array();
  for (const std::string& p : s.recent_projects) recent.push(p);
  root.set("recent_projects", recent);
  Value keys = Value::object();
  for (const auto& [id, sc] : s.shortcuts) keys.set(id, format_shortcut(sc));
  root.set("shortcuts", keys);
  root.set("workspace", s.workspace);
  Value layouts = Value::object();
  for (const auto& [id, ini] : s.layouts) layouts.set(id, ini);
  root.set("layouts", layouts);
  return root.dump(2) + "\n";
}

EditorSettings settings_from_json(const std::string& text, std::vector<std::string>* warnings) {
  auto warn = [&](const std::string& w) { if (warnings) warnings->push_back(w); };
  const json::Value root = json::Value::parse(text);
  EditorSettings s;
  if (!root.is_object()) { warn("settings: not a JSON object; using the defaults"); return s; }
  if (const json::Value* f = root.find("format"); !f || !f->is_string() || f->as_string() != "ignis-editor-settings")
    warn("settings: missing or unknown \"format\"; reading it anyway");
  if (const json::Value* v = root.find("version"); v && v->is_number() && v->as_number() > EditorSettings::kFormatVersion)
    warn("settings: written by a newer editor (version " + std::to_string(int(v->as_number())) + "); unknown entries are ignored");
  auto num = [&](const json::Value* obj, const char* key, float* out) {
    const json::Value* v = obj ? obj->find(key) : nullptr;
    if (!v) return;
    if (v->is_number()) *out = float(v->as_number());
    else warn(std::string("settings: \"") + key + "\" is not a number");
  };
  if (const json::Value* a = root.find("accent")) {
    if (a->is_array() && a->as_array().size() == 3 && std::all_of(a->as_array().begin(), a->as_array().end(), [](const json::Value& c) { return c.is_number(); }))
      for (int i = 0; i < 3; ++i) s.accent[i] = float(a->as_array()[size_t(i)].as_number());
    else warn("settings: \"accent\" is not three numbers");
  }
  num(&root, "ui_scale", &s.ui_scale);
  if (const json::Value* sn = root.find("snap")) {
    if (sn->is_object()) {
      if (const json::Value* e = sn->find("enabled")) { if (e->is_bool()) s.snap = e->as_bool(); else warn("settings: \"snap.enabled\" is not true / false"); }
      num(sn, "move", &s.snap_move);
      num(sn, "rotate", &s.snap_rotate);
      num(sn, "scale", &s.snap_scale);
    } else {
      warn("settings: \"snap\" is not an object");
    }
  }
  num(&root, "camera_speed", &s.camera_speed);
  if (const json::Value* t = root.find("custom_title_bar")) { if (t->is_bool()) s.custom_title_bar = t->as_bool(); else warn("settings: \"custom_title_bar\" is not true / false"); }
  if (const json::Value* t = root.find("asset_cache_gib")) {
    if (t->is_number() && t->as_number() >= 0) s.asset_cache_gib = uint32_t(std::min(t->as_number(), 4096.0));
    else warn("settings: \"asset_cache_gib\" is not a number of GiB");
  }
  if (const json::Value* t = root.find("auto_reimport")) { if (t->is_bool()) s.auto_reimport = t->as_bool(); else warn("settings: \"auto_reimport\" is not true / false"); }
  if (const json::Value* t = root.find("present")) {
    const std::string v = t->is_string() ? t->as_string() : std::string();
    if (v == "vsync") s.present_mode = 0;
    else if (v == "fast") s.present_mode = 1;
    else if (v == "off") s.present_mode = 2;
    else warn("settings: \"present\" is not \"vsync\", \"fast\" or \"off\"");
  }
  if (const json::Value* r = root.find("recent_projects")) {
    if (r->is_array()) {
      for (const json::Value& p : r->as_array()) {
        if (p.is_string() && !p.as_string().empty()) {
          const std::string path = p.as_string();
          const std::string key = path_key(path);
          if (std::none_of(s.recent_projects.begin(), s.recent_projects.end(), [&](const std::string& q) { return path_key(q) == key; })) s.recent_projects.push_back(path);
        }
      }
    } else {
      warn("settings: \"recent_projects\" is not a list");
    }
  }
  if (const json::Value* k = root.find("shortcuts")) {
    if (k->is_object()) {
      for (const auto& [id, v] : k->as_object()) {
        Shortcut sc;
        if (!find_action(id)) warn("settings: unknown shortcut action \"" + id + "\"");
        else if (!v.is_string() || !parse_shortcut(v.as_string(), &sc)) warn("settings: bad shortcut for \"" + id + "\"");
        else s.set_shortcut(id, sc);
      }
    } else {
      warn("settings: \"shortcuts\" is not an object");
    }
  }
  if (const json::Value* w = root.find("workspace")) { if (w->is_string()) s.workspace = w->as_string(); else warn("settings: \"workspace\" is not a string"); }
  if (const json::Value* l = root.find("layouts")) {
    if (l->is_object()) {
      for (const auto& [id, v] : l->as_object()) {
        if (v.is_string()) s.layouts[id] = v.as_string();
        else warn("settings: layout \"" + id + "\" is not a string");
      }
    } else {
      warn("settings: \"layouts\" is not an object");
    }
  }
  const EditorSettings before = s;
  s.clamp();
  if (before.ui_scale != s.ui_scale || before.snap_move != s.snap_move || before.snap_rotate != s.snap_rotate || before.snap_scale != s.snap_scale ||
      before.camera_speed != s.camera_speed || before.recent_projects.size() != s.recent_projects.size() ||
      !std::equal(std::begin(before.accent), std::end(before.accent), std::begin(s.accent)))
    warn("settings: some values were out of range and were adjusted");
  return s;
}

// ---- files ---------------------------------------------------------------------------------------------------------------------
std::string default_settings_path() {
  if (const char* p = std::getenv("IGNIS_EDITOR_SETTINGS"); p && *p) return p;
#ifdef _WIN32
  if (const char* a = std::getenv("APPDATA"); a && *a) return (fs::path(a) / "Ignis" / "editor.json").string();
#else
  if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x == '/') return (fs::path(x) / "ignis" / "editor.json").string();
  if (const char* h = std::getenv("HOME"); h && *h) return (fs::path(h) / ".config" / "ignis" / "editor.json").string();
#endif
  return {};
}

bool load_settings(const std::string& path, EditorSettings* out, std::vector<std::string>* warnings) {
  *out = EditorSettings();
  std::error_code ec;
  if (path.empty() || !fs::exists(path, ec)) return true;   // first run: the defaults
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (warnings) warnings->push_back("settings: cannot read " + path); return false; }
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    *out = settings_from_json(ss.str(), warnings);
  } catch (const std::exception& e) {
    if (warnings) warnings->push_back("settings: " + path + " is not valid JSON (" + e.what() + "); using the defaults");
    *out = EditorSettings();
    return false;
  }
  return true;
}

bool save_settings(const std::string& path, const EditorSettings& s, std::string* error) {
  auto fail = [&](const std::string& m) { if (error) *error = m; return false; };
  if (path.empty()) return fail("no settings path");
  std::error_code ec;
  const fs::path p(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  const fs::path tmp = p.string() + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return fail("cannot write " + tmp.string());
    f << settings_to_json(s);
    f.flush();
    if (!f) { f.close(); fs::remove(tmp, ec); return fail("cannot write " + tmp.string()); }
  }
  fs::rename(tmp, p, ec);   // replaces an existing file atomically on POSIX; on Windows rename over an existing file also succeeds (MoveFileEx)
  if (ec) { fs::remove(tmp, ec); return fail("cannot replace " + path + ": " + ec.message()); }
  return true;
}

}  // namespace ignis::editor
