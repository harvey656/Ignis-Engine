// The Project Settings window (Edit > Project Settings, docs/EDITOR.md#project-settings): the engine's core values for this project, like Unreal's.
// A category list on the left, the values on the right, a search over every label and description. The rows come from project_setting_fields()
// (engine/scene/project_settings.h), so a new field shows up here on its own; the scene defaults and the input actions are drawn by hand.
// Every change applies at once and is written to <project>/config/settings.json a moment later.
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>

#include "editor_icons.h"
#include "editor_ui.h"
#include "theme.h"

namespace fs = std::filesystem;

namespace ignis::editor {

namespace {
constexpr const char* kSceneDefaults = "Scene defaults";

const char* category_icon(const std::string& c) {
  if (c == "Rendering") return ICON_MONITOR;
  if (c == "Effects") return ICON_SPARKLES;
  if (c == "Performance") return ICON_GAUGE;
  if (c == "Engine") return ICON_CPU;
  if (c == "Streaming") return ICON_HARD_DRIVE;
  if (c == "Window") return ICON_LAYOUT_TEMPLATE;
  if (c == "Audio") return ICON_VOLUME_2;
  if (c == "Input") return ICON_KEYBOARD;
  if (c == kSceneDefaults) return ICON_SUN;
  return ICON_SETTINGS;
}

// Where the category takes effect: one line under its title.
const char* category_note(const std::string& c) {
  if (c == "Rendering") return "Used by the game (ignis_run). The editor's own frame presentation is in Preferences > Appearance.";
  if (c == "Effects") return "Switches: off turns the effect off in every scene, in the game and in the editor's viewport.";
  if (c == "Engine") return "Simulate in the editor runs with the physics rate, steps, time scale and longest frame. Worker threads apply to the game.";
  if (c == kSceneDefaults) return "What a scene gets when its own \"render\" block leaves a key out (ignis_run).";
  if (c == "Input") return "Mouse look is used by the game (ignis_run). The actions work in the game and in the editor's Simulate while the viewport has focus.";
  if (c == "Audio") return "Simulate in the editor plays with these bus volumes. Output, channels and binaural apply to the game (ignis_run).";
  return "Used by the game (ignis_run).";
}

std::string option_label(const char* o) {
  std::string s = o;
  if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
  return s;
}

// One row: label (help as tooltip), the widget, a reset button while the value differs from the default. Returns whether the value changed.
bool row(const char* label, const char* help, bool is_default, const std::function<bool()>& widget, const std::function<void()>& reset) {
  bool changed = false;
  ImGui::PushID(label);
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  if (!is_default) ImGui::PushFont(theme::bold(), 0.f);
  ImGui::TextUnformatted(label);
  if (!is_default) ImGui::PopFont();
  if (help && *help && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", help);
  ImGui::TableNextColumn();
  ImGui::SetNextItemWidth(-1);
  changed |= widget();
  if (help && *help) ImGui::SetItemTooltip("%s", help);
  ImGui::TableNextColumn();
  if (!is_default && theme::icon_button(ICON_ROTATE_CCW, "Back to the default")) { reset(); changed = true; }
  ImGui::PopID();
  return changed;
}

bool begin_rows(const char* id) {
  if (!ImGui::BeginTable(id, 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) return false;
  const float f = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
  ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthFixed, 230.f * f);
  ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
  return true;
}
}  // namespace

// ---- project folder ---------------------------------------------------------------------------------------------------------------------

std::string EditorUi::project_settings_file() const { return ps_root_.empty() ? std::string() : project_settings_path(ps_root_); }

void EditorUi::load_project_settings_from(const std::string& dir) {
  if (ps_dirty_) save_project_settings();   // what was edited for the old folder goes there first
  ps_root_ = dir;
  ps_dirty_ = false;
  ps_save_timer_ = 0.f;
  std::vector<std::string> warnings;
  const std::string path = project_settings_file();
  if (!load_project_settings(path, &project_, &warnings)) ps_status_ = "could not read " + path + "; using the defaults";
  else ps_status_.clear();
  for (const std::string& w : warnings) log(w);
  std::error_code ec;
  if (!path.empty() && fs::exists(path, ec)) log("project settings: " + path);
}

void EditorUi::set_project_root(const std::string& dir) {
  std::error_code ec;
  const fs::path abs = fs::absolute(dir, ec);
  ps_root_fixed_ = true;
  load_project_settings_from((ec ? fs::path(dir) : abs).lexically_normal().string());
}

// The editor project was opened (loading) or saved under `project_file`: without a fixed .ignisproject folder, its folder holds the settings.
void EditorUi::project_settings_follow(const std::string& project_file, bool loading) {
  if (ps_root_fixed_) return;
  if (project_file.empty()) {   // a new project: back to the defaults, in memory
    if (ps_dirty_) save_project_settings();
    ps_root_.clear();
    project_ = ProjectSettings();
    ps_dirty_ = false;
    ps_status_.clear();
    return;
  }
  std::error_code ec;
  const std::string dir = fs::absolute(project_file, ec).parent_path().lexically_normal().string();
  if (dir == ps_root_) return;
  if (loading) { load_project_settings_from(dir); return; }
  // saved under a new folder: what was set so far goes with it (an existing file there is kept unless something was changed)
  ps_root_ = dir;
  if (!fs::exists(project_settings_file(), ec) || ps_dirty_) save_project_settings();
  else load_project_settings_from(dir);
}

bool EditorUi::save_project_settings() {
  ps_save_timer_ = 0.f;
  const std::string path = project_settings_file();
  if (path.empty()) return false;   // stays dirty: written once the project has a folder
  std::string err;
  if (!::ignis::save_project_settings(path, project_, &err)) {
    ps_status_ = "not saved: " + err;
    log("project settings: " + err);
    return false;
  }
  ps_dirty_ = false;
  ps_status_.clear();
  return true;
}

void EditorUi::open_project_settings(const std::string& category) {
  ps_open_ = true;
  if (!category.empty()) {
    auto lower = [](std::string t) { for (char& ch : t) ch = char(std::tolower(static_cast<unsigned char>(ch))); return t; };
    std::vector<std::string> cats = project_setting_categories();
    cats.emplace_back(kSceneDefaults);
    for (const std::string& c : cats)
      if (lower(c) == lower(category) || (c == kSceneDefaults && lower(category) == "scene_defaults")) ps_category_ = c;
  }
}

Simulation::Timing EditorUi::simulation_timing() const {
  Simulation::Timing t;
  t.physics_hz = project_.engine.physics_hz;
  t.max_physics_steps = project_.engine.max_physics_steps;
  t.time_scale = project_.engine.time_scale;
  t.max_frame_time = project_.engine.max_frame_time;
  return t;
}

// ---- rows ---------------------------------------------------------------------------------------------------------------------------------

bool EditorUi::ps_field_row(const SettingField& f) {
  ++ps_rows_;
  using T = SettingField::Type;
  void* p = f.ptr(project_);
  const bool def = setting_is_default(f, project_);
  return row(f.label, f.help, def, [&]() -> bool {
    switch (f.type) {
      case T::Bool: return ImGui::Checkbox("##v", static_cast<bool*>(p));
      case T::Float: {
        const float lo = float(f.min), hi = float(f.max);
        const float speed = std::max((hi - lo) / 1000.f, 0.001f);
        return ImGui::DragFloat("##v", static_cast<float*>(p), speed, lo, hi, "%.3g", ImGuiSliderFlags_AlwaysClamp);
      }
      case T::Int: return ImGui::DragInt("##v", static_cast<int*>(p), 0.2f, int(f.min), int(f.max), "%d", ImGuiSliderFlags_AlwaysClamp);
      case T::UInt: {
        const uint32_t lo = uint32_t(f.min), hi = uint32_t(f.max);
        return ImGui::DragScalar("##v", ImGuiDataType_U32, p, std::max(float(hi - lo) / 2000.f, 0.2f), &lo, &hi, "%u", ImGuiSliderFlags_AlwaysClamp);
      }
      case T::Enum: {
        uint32_t* v = static_cast<uint32_t*>(p);
        bool ch = false;
        if (ImGui::BeginCombo("##v", option_label(f.options[*v]).c_str())) {
          for (uint32_t i = 0; f.options[i]; ++i)
            if (ImGui::Selectable(option_label(f.options[i]).c_str(), *v == i)) { *v = i; ch = true; }
          ImGui::EndCombo();
        }
        return ch;
      }
      case T::String: {
        std::string* s = static_cast<std::string*>(p);
        char buf[257];
        std::snprintf(buf, sizeof buf, "%s", s->c_str());
        if (!ImGui::InputText("##v", buf, sizeof buf)) return false;
        *s = buf;
        return true;
      }
    }
    return false;
  }, [&] { reset_setting(f, project_); });
}

bool EditorUi::ps_scene_defaults(const std::string& query, size_t* count_only) {
  ::ignis::RenderSettings& r = project_.rendering.scene_defaults;
  const ::ignis::RenderSettings d;
  bool changed = false, any = false;
  auto show = [&](const char* label, const char* help) {
    if (!setting_text_matches(std::string(label) + ' ' + help + " scene defaults render", query)) return false;
    if (count_only) { ++*count_only; return false; }
    if (!any) {
      any = true;
      if (!query.empty()) { ImGui::PushFont(theme::bold(), 0.f); ImGui::SeparatorText(kSceneDefaults); ImGui::PopFont(); }
      if (!begin_rows("scene_defaults")) return false;
    }
    ++ps_rows_;
    return true;
  };
  auto flag = [&](const char* label, const char* help, uint32_t& v, uint32_t dv) {
    if (!show(label, help)) return;
    changed |= row(label, help, (v != 0) == (dv != 0), [&] { bool b = v != 0; if (!ImGui::Checkbox("##v", &b)) return false; v = b ? 1u : 0u; return true; }, [&] { v = dv; });
  };
  auto num = [&](const char* label, const char* help, float& v, float dv, float lo, float hi, const char* fmt) {
    if (!show(label, help)) return;
    changed |= row(label, help, v == dv, [&] { return ImGui::DragFloat("##v", &v, std::max((hi - lo) / 1000.f, 0.001f), lo, hi, fmt, ImGuiSliderFlags_AlwaysClamp); }, [&] { v = dv; });
  };
  auto colour = [&](const char* label, const char* help, float* v, const float* dv) {
    if (!show(label, help)) return;
    changed |= row(label, help, v[0] == dv[0] && v[1] == dv[1] && v[2] == dv[2],
                   [&] { return ImGui::ColorEdit3("##v", v, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR); }, [&] { for (int i = 0; i < 3; ++i) v[i] = dv[i]; });
  };
  flag("Shadows", "Sun shadows in scenes that do not say.", r.shadows, d.shadows);
  num("Shadow softness", "Penumbra width of the sun's shadows.", r.shadow_softness, d.shadow_softness, 0.f, 20.f, "%.2f");
  flag("Ambient occlusion", "Screen-space ambient occlusion.", r.ssao, d.ssao);
  num("AO radius (m)", "How far occlusion reaches.", r.ssao_radius, d.ssao_radius, 0.01f, 10.f, "%.2f");
  num("AO strength", "How dark occluded corners get.", r.ssao_strength, d.ssao_strength, 0.f, 4.f, "%.2f");
  flag("Bloom", "Glow around bright pixels.", r.bloom, d.bloom);
  num("Bloom threshold", "Brightness where bloom starts.", r.bloom_threshold, d.bloom_threshold, 0.f, 100.f, "%.2f");
  num("Bloom intensity", "How strong the glow is.", r.bloom_intensity, d.bloom_intensity, 0.f, 10.f, "%.2f");
  flag("Temporal anti-aliasing", "Smooths edges over frames.", r.taa, d.taa);
  num("TAA blend", "Share of the new frame (lower is smoother, slower to react).", r.taa_blend, d.taa_blend, 0.01f, 1.f, "%.2f");
  colour("Sky top", "Colour of the simple sky overhead (without a Sky entity).", r.sky_top, d.sky_top);
  colour("Sky horizon", "Colour of the simple sky at the horizon.", r.sky_horizon, d.sky_horizon);
  colour("Ground", "Colour below the horizon.", r.ground, d.ground);
  num("Environment intensity", "Brightness of the sky's light and reflections.", r.env_intensity, d.env_intensity, 0.f, 100.f, "%.2f");
  flag("Implicit sun", "A sun light when the scene has no directional light.", r.implicit_sun, d.implicit_sun);
  flag("Draw background", "Draw the simple sky behind the scene.", r.draw_background, d.draw_background);
  num("Exposure", "Brightness multiplier before tone mapping.", r.post.exposure, d.post.exposure, 0.f, 100.f, "%.2f");
  num("Contrast", "Tone-mapping contrast.", r.post.contrast, d.post.contrast, 0.f, 4.f, "%.2f");
  num("Saturation", "Colour saturation (0 is grey).", r.post.saturation, d.post.saturation, 0.f, 4.f, "%.2f");
  num("Vignette", "Darkening towards the corners.", r.post.vignette, d.post.vignette, 0.f, 1.f, "%.2f");
  flag("Depth of field", "Blur away from the focus distance.", r.post.dof, d.post.dof);
  num("Focus distance (m)", "Where the image is sharp.", r.post.dof_focus, d.post.dof_focus, 0.01f, 10000.f, "%.2f");
  num("Sharp range (m)", "Depth around the focus that stays sharp.", r.post.dof_range, d.post.dof_range, 0.f, 10000.f, "%.2f");
  num("Blur radius (px)", "Largest blur.", r.post.dof_blur, d.post.dof_blur, 0.f, 64.f, "%.1f");
  if (any) ImGui::EndTable();
  return changed;
}

// ---- input actions -----------------------------------------------------------------------------------------------------------------------

namespace {
// The ImGui key for a named key (None for the mouse buttons and the modifiers, which are read separately).
ImGuiKey imgui_key(InputKey k) {
  using K = InputKey;
  if (k >= K::A && k <= K::Z) return ImGuiKey(ImGuiKey_A + (int(k) - int(K::A)));
  if (k >= K::Num0 && k <= K::Num9) return ImGuiKey(ImGuiKey_0 + (int(k) - int(K::Num0)));
  if (k >= K::F1 && k <= K::F12) return ImGuiKey(ImGuiKey_F1 + (int(k) - int(K::F1)));
  if (k >= K::Keypad0 && k <= K::Keypad9) return ImGuiKey(ImGuiKey_Keypad0 + (int(k) - int(K::Keypad0)));
  switch (k) {
    case K::Space: return ImGuiKey_Space;
    case K::Enter: return ImGuiKey_Enter;
    case K::Escape: return ImGuiKey_Escape;
    case K::Tab: return ImGuiKey_Tab;
    case K::Backspace: return ImGuiKey_Backspace;
    case K::Insert: return ImGuiKey_Insert;
    case K::Delete: return ImGuiKey_Delete;
    case K::Home: return ImGuiKey_Home;
    case K::End: return ImGuiKey_End;
    case K::PageUp: return ImGuiKey_PageUp;
    case K::PageDown: return ImGuiKey_PageDown;
    case K::Up: return ImGuiKey_UpArrow;
    case K::Down: return ImGuiKey_DownArrow;
    case K::Left: return ImGuiKey_LeftArrow;
    case K::Right: return ImGuiKey_RightArrow;
    case K::Minus: return ImGuiKey_Minus;
    case K::Equals: return ImGuiKey_Equal;
    case K::LeftBracket: return ImGuiKey_LeftBracket;
    case K::RightBracket: return ImGuiKey_RightBracket;
    case K::Semicolon: return ImGuiKey_Semicolon;
    case K::Apostrophe: return ImGuiKey_Apostrophe;
    case K::Comma: return ImGuiKey_Comma;
    case K::Period: return ImGuiKey_Period;
    case K::Slash: return ImGuiKey_Slash;
    case K::Backslash: return ImGuiKey_Backslash;
    case K::Grave: return ImGuiKey_GraveAccent;
    case K::KeypadPlus: return ImGuiKey_KeypadAdd;
    case K::KeypadMinus: return ImGuiKey_KeypadSubtract;
    case K::KeypadEnter: return ImGuiKey_KeypadEnter;
    default: return ImGuiKey_None;
  }
}

bool imgui_down(InputKey k) {
  using K = InputKey;
  switch (k) {
    case K::Shift: return ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift);
    case K::Ctrl: return ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
    case K::Alt: return ImGui::IsKeyDown(ImGuiKey_LeftAlt) || ImGui::IsKeyDown(ImGuiKey_RightAlt);
    case K::MouseLeft: return ImGui::IsMouseDown(ImGuiMouseButton_Left);
    case K::MouseRight: return ImGui::IsMouseDown(ImGuiMouseButton_Right);
    case K::MouseMiddle: return ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    case K::MouseX1: return ImGui::IsMouseDown(3);
    case K::MouseX2: return ImGui::IsMouseDown(4);
    default: { const ImGuiKey ik = imgui_key(k); return ik != ImGuiKey_None && ImGui::IsKeyDown(ik); }
  }
}

// The first named key pressed this frame (capture of a new key for an action); None if there is none.
InputKey pressed_key() {
  for (size_t i = 1; i < size_t(InputKey::Count); ++i) {
    const InputKey k = InputKey(i);
    if (k >= InputKey::MouseLeft) break;   // mouse buttons come from the list (a click is how the capture was started)
    bool hit = false;
    if (k == InputKey::Shift) hit = ImGui::IsKeyPressed(ImGuiKey_LeftShift, false) || ImGui::IsKeyPressed(ImGuiKey_RightShift, false);
    else if (k == InputKey::Ctrl) hit = ImGui::IsKeyPressed(ImGuiKey_LeftCtrl, false) || ImGui::IsKeyPressed(ImGuiKey_RightCtrl, false);
    else if (k == InputKey::Alt) hit = ImGui::IsKeyPressed(ImGuiKey_LeftAlt, false) || ImGui::IsKeyPressed(ImGuiKey_RightAlt, false);
    else if (const ImGuiKey ik = imgui_key(k); ik != ImGuiKey_None && k != InputKey::Escape) hit = ImGui::IsKeyPressed(ik, false);
    if (hit) return k;
  }
  return InputKey::None;
}
}  // namespace

void EditorUi::update_input_actions() {
  input_map_.set_actions(project_.input.actions);
  if (scripted_keys_) input_map_.update(scripted_keys_);
  else if (ImGui::GetCurrentContext() && vp_focused_ && !looking_ && !ImGui::GetIO().WantTextInput) input_map_.update(imgui_down);
  else input_map_.update(nullptr);   // the viewport does not have focus (or the camera is being flown): the game sees no keys
}

void EditorUi::apply_project_audio(bool simulating) {
  static const char* const kBus[5] = {"master", "sfx_bus", "music_bus", "voice_bus", "ambient_bus"};
  const ProjectSettings::Audio& a = project_.audio;
  const float want[5] = {a.master_db, a.sfx_db, a.music_db, a.voice_db, a.ambient_db};
  for (int i = 0; i < 5; ++i) {
    const float db = simulating ? want[i] : 0.f;   // the project's mix while Simulate runs; the editor's own (0 dB) otherwise
    if (db == applied_bus_db_[i]) continue;
    audio_->engine().set_bus_volume_db(kBus[i], db);   // false when a custom mixer has no such bus: not asked again until the value changes
    applied_bus_db_[i] = db;
  }
}

bool EditorUi::ps_action_editor(const std::string& query) {
  auto& acts = project_.input.actions;
  std::vector<size_t> shown;
  for (size_t i = 0; i < acts.size(); ++i) {
    std::string keys;
    for (const std::string& k : acts[i].keys) keys += k + ' ';
    if (setting_text_matches(acts[i].name + ' ' + keys + " input action", query)) shown.push_back(i);
  }
  if (!query.empty() && shown.empty()) return false;
  bool changed = false;
  ImGui::PushFont(theme::bold(), 0.f);
  ImGui::SeparatorText("Input actions");
  ImGui::PopFont();
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
  ImGui::TextWrapped("Named actions a script asks for (input_action / ctx.action): held while any of their keys is. Click a key to remove it, + to add one.");
  ImGui::PopStyleColor();
  const float f = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
  size_t erase = ~size_t(0);
  if (!shown.empty() && ImGui::BeginTable("actions", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) {
    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 230.f * f);
    ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##del", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
    ImGui::TableHeadersRow();
    for (const size_t i : shown) {
      ++ps_rows_;
      InputAction& a = acts[i];
      ImGui::PushID(int(i));
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      char buf[65];
      std::snprintf(buf, sizeof buf, "%s", a.name.c_str());
      ImGui::SetNextItemWidth(-1);
      ImGui::InputText("##name", buf, sizeof buf, ImGuiInputTextFlags_CharsNoBlank);
      if (ImGui::IsItemDeactivatedAfterEdit() && buf != a.name) {
        const std::string n = buf;
        if (!input_action_name_ok(n)) error("action name \"" + n + "\": use letters, digits, '_', '.' or '-'");
        else if (project_.find_action(n)) error("there is already an action \"" + n + "\"");
        else { a.name = n; changed = true; }
      }
      ImGui::TableNextColumn();
      size_t remove_key = ~size_t(0);
      for (size_t k = 0; k < a.keys.size(); ++k) {
        ImGui::PushID(int(k));
        const bool known = parse_input_key(a.keys[k]) != InputKey::None;
        if (!known) ImGui::PushStyleColor(ImGuiCol_Text, theme::lin(ImVec4(0.95f, 0.55f, 0.25f, 1)));
        if (ImGui::SmallButton((a.keys[k] + "  " ICON_X).c_str())) remove_key = k;
        if (!known) { ImGui::PopStyleColor(); ImGui::SetItemTooltip("Unknown key name: it never matches"); }
        ImGui::SameLine();
        ImGui::PopID();
      }
      if (remove_key != ~size_t(0)) { a.keys.erase(a.keys.begin() + std::ptrdiff_t(remove_key)); changed = true; }
      ImGui::BeginDisabled(a.keys.size() >= InputAction::kMaxKeys);
      if (ImGui::SmallButton(ICON_PLUS "##add")) ImGui::OpenPopup("add_key");
      ImGui::EndDisabled();
      ImGui::SetItemTooltip("Add a key: press it, or pick one (mouse buttons too) from the list");
      if (ImGui::BeginPopup("add_key")) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::accent()), "Press a key for \"%s\"...", a.name.c_str());
        ImGui::TextDisabled("or pick one (Esc closes):");
        InputKey pick = pressed_key();
        if (ImGui::BeginListBox("##keys", ImVec2(220.f * f, 200.f * f))) {
          for (size_t k = 1; k < size_t(InputKey::Count); ++k)
            if (ImGui::Selectable(input_key_name(InputKey(k)))) pick = InputKey(k);
          ImGui::EndListBox();
        }
        if (pick != InputKey::None) {
          const std::string name = input_key_name(pick);
          if (std::find(a.keys.begin(), a.keys.end(), name) == a.keys.end() && a.keys.size() < InputAction::kMaxKeys) { a.keys.push_back(name); changed = true; }
          ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
      }
      ImGui::TableNextColumn();
      if (theme::icon_button(ICON_TRASH_2, "Remove this action")) erase = i;
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  if (erase != ~size_t(0)) { acts.erase(acts.begin() + std::ptrdiff_t(erase)); changed = true; }
  ImGui::BeginDisabled(acts.size() >= ProjectSettings::kMaxActions);
  if (ImGui::Button(ICON_PLUS "  Add action")) {
    std::string n = "action";
    for (int k = 2; project_.find_action(n); ++k) n = "action" + std::to_string(k);
    acts.push_back(InputAction{n, {}});
    changed = true;
  }
  ImGui::EndDisabled();
  return changed;
}

// ---- the window -------------------------------------------------------------------------------------------------------------------------

void EditorUi::project_settings_window() {
  if (ps_dirty_ && !ps_root_.empty()) {   // a moment after the last change: dragging a slider does not write the file every frame
    ps_save_timer_ -= ImGui::GetIO().DeltaTime;
    if (ps_save_timer_ <= 0.f) save_project_settings();
  }
  ps_rows_ = 0;
  if (!ps_open_) return;
  const float f = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
  ImGui::SetNextWindowSize(ImVec2(900 * f, 620 * f), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin(ICON_SETTINGS "  Project Settings###ProjectSettings", &ps_open_, ImGuiWindowFlags_NoDocking)) { ImGui::End(); return; }

  // top: search, where the file is, reset / reload
  ImGui::SetNextItemWidth(300.f * f);
  ImGui::InputTextWithHint("##search", ICON_SEARCH "  Search settings", ps_search_, sizeof ps_search_);
  const std::string query = ps_search_;
  ImGui::SameLine();
  const std::string file = project_settings_file();
  if (file.empty()) ImGui::TextDisabled(ICON_INFO "  No project folder yet: kept in memory until the project is saved.");
  else if (!ps_status_.empty()) ImGui::TextColored(theme::lin(ImVec4(0.95f, 0.55f, 0.25f, 1)), ICON_TRIANGLE_ALERT "  %s", ps_status_.c_str());
  else ImGui::TextDisabled("%s  %s", ps_dirty_ ? ICON_PENCIL : ICON_CIRCLE_CHECK, fs::path(file).lexically_relative(ps_root_).generic_string().c_str());
  if (!file.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s%s", file.c_str(), ps_dirty_ ? " (saving...)" : "");
  bool changed = false;
  {
    const float bw = ImGui::GetFrameHeight();
    ImGui::SameLine(ImGui::GetContentRegionMax().x - 2 * bw - ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginDisabled(file.empty());
    if (theme::icon_button(ICON_REFRESH_CW, "Reload from the file (drops changes not saved yet)")) { ps_dirty_ = false; load_project_settings_from(ps_root_); }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (theme::icon_button(ICON_ROTATE_CCW, "Reset every setting to its default (the input actions stay)")) ImGui::OpenPopup("reset_all");
    if (ImGui::BeginPopup("reset_all")) {
      ImGui::TextUnformatted("Reset every project setting to its default?");
      if (ImGui::Button("Reset all")) {
        auto actions = std::move(project_.input.actions);
        project_ = ProjectSettings();
        project_.input.actions = std::move(actions);
        changed = true;
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
  }
  ImGui::Separator();

  std::vector<std::string> cats = project_setting_categories();
  cats.insert(std::find(cats.begin(), cats.end(), "Engine"), kSceneDefaults);   // next to the other rendering pages
  auto field_count = [&](const std::string& c) {
    size_t n = 0;
    for (const SettingField& sf : project_setting_fields()) n += c == sf.category && setting_matches(sf, query);
    return n;
  };

  // left: categories
  if (ImGui::BeginChild("cats", ImVec2(200.f * f, 0), ImGuiChildFlags_Borders)) {
    ImGui::PushFont(theme::bold(), 0.f);
    ImGui::TextDisabled("PROJECT");
    ImGui::PopFont();
    for (const std::string& c : cats) {
      size_t scene_hits = 0;
      if (c == kSceneDefaults && !query.empty()) ps_scene_defaults(query, &scene_hits);
      const bool hit = query.empty() || (c == kSceneDefaults ? scene_hits > 0 : field_count(c) > 0);
      if (!hit) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
      const std::string label = std::string(category_icon(c)) + "  " + c;
      if (ImGui::Selectable(label.c_str(), query.empty() && ps_category_ == c)) { ps_category_ = c; ps_search_[0] = 0; }
      if (!hit) ImGui::PopStyleColor();
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();

  // right: the values
  if (ImGui::BeginChild("values", ImVec2(0, 0))) {
    auto page = [&](const std::string& c, bool heading) {
      if (c == kSceneDefaults) {
        if (heading) { changed |= ps_scene_defaults(query); return; }
        changed |= ps_scene_defaults("");
        return;
      }
      bool open = false;
      for (const SettingField& sf : project_setting_fields()) {
        if (c != sf.category || !setting_matches(sf, query)) continue;
        if (!open) {
          if (heading) { ImGui::PushFont(theme::bold(), 0.f); ImGui::SeparatorText(c.c_str()); ImGui::PopFont(); }
          if (!begin_rows(c.c_str())) return;
          open = true;
        }
        ImGui::PushID(sf.key);
        changed |= ps_field_row(sf);
        ImGui::PopID();
      }
      if (open) ImGui::EndTable();
      if (c == "Input") changed |= ps_action_editor(query);
    };
    if (query.empty()) {
      ImGui::PushFont(theme::bold(), theme::base_font_size() * 1.3f);
      ImGui::Text("%s  %s", category_icon(ps_category_), ps_category_.c_str());
      ImGui::PopFont();
      ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
      ImGui::TextWrapped("%s", category_note(ps_category_));
      ImGui::PopStyleColor();
      ImGui::Spacing();
      page(ps_category_, false);
    } else {
      for (const std::string& c : cats) page(c, true);
      if (ps_rows_ == 0) ImGui::TextDisabled("No setting matches \"%s\".", query.c_str());
    }
  }
  ImGui::EndChild();
  ImGui::End();
  if (changed) project_settings_changed();
}

}  // namespace ignis::editor
