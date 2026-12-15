// Native plugins in the editor (Edit > Plugins, docs/PLUGINS.md): the Plugins window (on / off per project, status, errors) and each loaded
// plugin's own panel, drawn through an IgnisPluginUi table backed by ImGui so a plugin needs no UI library of its own.
#include <cstdio>
#include <string>

#include "editor_icons.h"
#include "editor_ui.h"
#include "imgui.h"
#include "theme.h"

namespace ignis::editor {

namespace {
// ---- IgnisPluginUi on ImGui ------------------------------------------------------------------------------------------------------------------
void ui_text(void*, const char* t) { ImGui::TextWrapped("%s", t ? t : ""); }
void ui_text_disabled(void*, const char* t) { ImGui::TextDisabled("%s", t ? t : ""); }
void ui_separator(void*, const char* title) {
  if (title && *title) ImGui::SeparatorText(title);
  else ImGui::Separator();
}
void ui_same_line(void*) { ImGui::SameLine(); }
uint32_t ui_button(void*, const char* label) { return ImGui::Button(label ? label : "?") ? 1u : 0u; }
uint32_t ui_checkbox(void*, const char* label, uint32_t* value) {
  if (!value) return 0;
  bool b = *value != 0;
  if (!ImGui::Checkbox(label ? label : "?", &b)) return 0;
  *value = b ? 1u : 0u;
  return 1;
}
uint32_t ui_slider_float(void*, const char* label, float* value, float lo, float hi) { return value && ImGui::SliderFloat(label ? label : "?", value, lo, hi) ? 1u : 0u; }
uint32_t ui_drag_int(void*, const char* label, int32_t* value, int32_t lo, int32_t hi) {
  if (!value) return 0;
  int v = *value;
  if (!ImGui::DragInt(label ? label : "?", &v, 0.2f, lo, hi)) return 0;
  *value = v;
  return 1;
}
uint32_t ui_input_text(void*, const char* label, char* buffer, uint32_t capacity) {
  return buffer && capacity > 0 && ImGui::InputText(label ? label : "?", buffer, capacity) ? 1u : 0u;
}
uint32_t ui_color_edit(void*, const char* label, float rgb[3]) { return rgb && ImGui::ColorEdit3(label ? label : "?", rgb) ? 1u : 0u; }

const IgnisPluginUi& imgui_table() {
  static const IgnisPluginUi t = [] {
    IgnisPluginUi u{};
    u.size = sizeof u;
    u.text = ui_text;
    u.text_disabled = ui_text_disabled;
    u.separator = ui_separator;
    u.same_line = ui_same_line;
    u.button = ui_button;
    u.checkbox = ui_checkbox;
    u.slider_float = ui_slider_float;
    u.drag_int = ui_drag_int;
    u.input_text = ui_input_text;
    u.color_edit = ui_color_edit;
    return u;
  }();
  return t;
}

const char* state_text(const PluginManager::Plugin& p) {
  switch (p.state) {
    case PluginManager::State::Loaded: return "Loaded";
    case PluginManager::State::Failed: return "Failed";
    case PluginManager::State::OtherContext: return "Game only";
    default: return p.enabled ? "On" : "Off";
  }
}
}  // namespace

// ---- manager ------------------------------------------------------------------------------------------------------------------------------

void EditorUi::set_engine_plugin_dir(const std::string& dir) {
  plugin_engine_dir_ = dir;
  plugins_scanned_ = false;
}

void EditorUi::scan_plugins() {
  if (!plugins_)
    plugins_ = std::make_unique<PluginManager>(IGNIS_PLUGIN_EDITOR, [this](uint32_t level, const std::string& msg) {
      log(level == IGNIS_LOG_ERROR ? "error: " + msg : level == IGNIS_LOG_WARNING ? "warning: " + msg : msg);
    });
  plugins_->scan(plugin_engine_dir_, ps_root_);
  plugins_root_ = ps_root_;
  plugins_scanned_ = true;
}

bool EditorUi::set_plugin_enabled(const std::string& id, bool on) {
  if (!plugins_scanned_) scan_plugins();
  if (!plugins_->find(id)) { log("plugins: no plugin " + id); return false; }
  return plugins_->set_enabled(id, on);
}

void EditorUi::shutdown_plugins() {
  if (plugins_) plugins_->unload_all();
}

// Once per frame from draw(): follows the project folder (another project has other plugins and choices), runs the frame hooks, draws.
void EditorUi::plugins_update(float dt) {
  if (!plugins_scanned_ || plugins_root_ != ps_root_) scan_plugins();
  plugins_->frame(dt, simulating());
  plugins_window();
  plugin_panels_drawn_ = 0;
  for (PluginManager::Plugin& p : plugins_->plugins()) {
    if (!p.lib || !p.has_panel || !p.panel_open) continue;
    {  // first time: down the right side of the viewport, one below another, clear of the Plugins window
      const ImGuiViewport* vp = ImGui::GetMainViewport();
      const float w = 340.f * dpi_, h = 260.f * dpi_;
      ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_FirstUseEver);
      ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - w - 20.f * dpi_, vp->WorkPos.y + 90.f * dpi_ + float(plugin_panels_drawn_) * 30.f * dpi_),
                              ImGuiCond_FirstUseEver);
    }
    const std::string title = std::string(ICON_PUZZLE "  ") + p.manifest.name + "###plugin." + p.manifest.id;
    if (ImGui::Begin(title.c_str(), &p.panel_open)) {
      ImGui::PushID(p.manifest.id.c_str());
      plugins_->draw_panel(p, imgui_table());
      ImGui::PopID();
      ++plugin_panels_drawn_;
    }
    ImGui::End();
  }
}

void EditorUi::plugins_window() {
  if (!plugins_open_) return;
  ImGui::SetNextWindowSize(ImVec2(720.f * dpi_, 420.f * dpi_), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin(ICON_PUZZLE "  Plugins###Plugins", &plugins_open_, ImGuiWindowFlags_NoDocking)) { ImGui::End(); return; }
  if (theme::icon_button(ICON_REFRESH_CW, "Look for plugins again (unloads and reloads the ones that are on)")) scan_plugins();
  ImGui::SameLine();
  ImGui::PushStyleColor(ImGuiCol_Text, theme::text_dim());
  if (ps_root_.empty()) ImGui::TextUnformatted("No project folder yet: plugins can be tried, but the choice is remembered once the project is saved.");
  else ImGui::Text("Choices are kept in %s", plugins_config_path(ps_root_).c_str());
  ImGui::PopStyleColor();

  std::vector<PluginManager::Plugin>& list = plugins_->plugins();
  if (list.empty()) {
    ImGui::Spacing();
    ImGui::TextWrapped("No plugins found. Put a plugin folder (a .ignisplugin manifest and its library) in %s or in the project's plugins/ folder.",
                       plugin_engine_dir_.empty() ? "the engine's plugins/ folder" : plugin_engine_dir_.c_str());
    ImGui::End();
    return;
  }
  const float details_h = ImGui::GetTextLineHeightWithSpacing() * 6.5f;
  const ImGuiTableFlags tf = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
  if (ImGui::BeginTable("##plugins", 5, tf, ImVec2(0, -details_h))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("On", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("Plugin", ImGuiTableColumnFlags_WidthStretch, 3.f);
    ImGui::TableSetupColumn("From", ImGuiTableColumnFlags_WidthStretch, 1.f);
    ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthStretch, 1.f);
    ImGui::TableSetupColumn("Panel", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    for (size_t i = 0; i < list.size(); ++i) {
      PluginManager::Plugin& p = list[i];
      ImGui::PushID(p.manifest.id.c_str());
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      bool on = p.enabled;
      if (ImGui::Checkbox("##on", &on)) { set_plugin_enabled(p.manifest.id, on); plugins_selected_ = p.manifest.id; }
      ImGui::TableNextColumn();
      const std::string label = p.manifest.name + (p.manifest.plugin_version.empty() ? "" : "  " + p.manifest.plugin_version);
      if (ImGui::Selectable(label.c_str(), plugins_selected_ == p.manifest.id, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
        plugins_selected_ = p.manifest.id;
      ImGui::TableNextColumn();
      ImGui::TextDisabled("%s", p.source == PluginManager::Source::Project ? "Project" : "Engine");
      ImGui::TableNextColumn();
      if (p.state == PluginManager::State::Failed) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), ICON_CIRCLE_ALERT " %s", state_text(p));
      else if (p.state == PluginManager::State::Loaded) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.f), ICON_CIRCLE_CHECK " %s", state_text(p));
      else ImGui::TextDisabled("%s", state_text(p));
      ImGui::TableNextColumn();
      if (p.has_panel) {
        if (theme::icon_button(ICON_LAYOUT_TEMPLATE, p.panel_open ? "Hide its panel" : "Show its panel", p.panel_open)) p.panel_open = !p.panel_open;
      }
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  // details of the selected plugin
  ImGui::Separator();
  const PluginManager::Plugin* sel = plugins_->find(plugins_selected_);
  if (!sel) sel = &list.front();
  ImGui::Text("%s", sel->manifest.name.c_str());
  ImGui::SameLine();
  ImGui::TextDisabled("%s%s%s", sel->manifest.id.c_str(), sel->manifest.author.empty() ? "" : "  by ", sel->manifest.author.c_str());
  if (!sel->manifest.description.empty()) ImGui::TextWrapped("%s", sel->manifest.description.c_str());
  ImGui::TextDisabled("Folder: %s   Made for Ignis %s   Runs in: %s%s%s", sel->dir.c_str(), sel->manifest.engine.c_str(),
                      (sel->manifest.contexts & IGNIS_PLUGIN_EDITOR) ? "editor" : "",
                      (sel->manifest.contexts & IGNIS_PLUGIN_EDITOR) && (sel->manifest.contexts & IGNIS_PLUGIN_RUNTIME) ? ", " : "",
                      (sel->manifest.contexts & IGNIS_PLUGIN_RUNTIME) ? "game" : "");
  if (!sel->error.empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s", sel->error.c_str());
  else if (sel->lib) ImGui::TextDisabled("Loaded for %llu frames", static_cast<unsigned long long>(sel->frames));
  ImGui::End();
}

}  // namespace ignis::editor
