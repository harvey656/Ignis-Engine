// The bars around the editor's dock space (docs/EDITOR.md#window): the title bar (drawn by the editor when the window has no system frame),
// the main toolbar under the menus, and the status bar at the bottom. Each is a Dear ImGui viewport side bar, so the dock space fills what is left.
#include "editor_ui.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

#include <imgui_internal.h>

#include "editor_icons.h"
#include "theme.h"

namespace fs = std::filesystem;

namespace ignis::editor {

namespace {
constexpr ImGuiWindowFlags kBarFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse;

ImU32 bar_bg() { return theme::col(0.086f, 0.094f, 0.110f); }   // #16181C, darker than the panels

// A flat button the full height of a bar, for the window controls. Returns true when clicked.
bool caption_button(const char* id, const char* icon, float w, float h, bool danger, std::vector<std::array<float, 4>>* rects) {
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
  const bool hovered = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (hovered || held)
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), danger ? theme::col(0.91f, 0.07f, 0.14f, held ? 0.8f : 1.f) : theme::col(1, 1, 1, held ? 0.14f : 0.08f));
  const ImVec2 ts = ImGui::CalcTextSize(icon);
  dl->AddText(ImVec2(std::floor(p.x + (w - ts.x) * 0.5f), std::floor(p.y + (h - ts.y) * 0.5f)), hovered && danger ? theme::col(1, 1, 1) : theme::text(), icon);
  rects->push_back({p.x, p.y, p.x + w, p.y + h});
  return pressed;
}

// A read-out on the toolbar: dim label, bright value.
void stat(const char* icon, const char* label, const char* value, const char* tooltip) {
  ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%s %s", icon, label);
  ImGui::SameLine(0, 4);
  ImGui::TextUnformatted(value);
  if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tooltip);
  ImGui::SameLine(0, ImGui::GetStyle().ItemSpacing.x * 3);
}

float text_width_of_stats(const char* const* parts, int n) {
  float w = 0;
  for (int i = 0; i < n; ++i) w += ImGui::CalcTextSize(parts[i]).x;
  return w;
}
}  // namespace

bool EditorUi::title_bar_drag_at(float x, float y) const {
  if (!(x >= title_rect_[0] && x < title_rect_[2] && y >= title_rect_[1] && y < title_rect_[3])) return false;
  for (const auto& r : title_items_)
    if (x >= r[0] && x < r[2] && y >= r[1] && y < r[3]) return false;
  return true;
}

void EditorUi::title_bar() {
  title_items_.clear();
  std::fill(std::begin(title_rect_), std::end(title_rect_), 0.f);
  if (win_state_.real && !win_state_.custom_frame) return;   // the system draws the title bar
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const float h = std::round(ImGui::GetFrameHeight() * 1.5f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, bar_bg());
  const bool open = ImGui::BeginViewportSideBar("##TitleBar", vp, ImGuiDir_Up, h, kBarFlags | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoDocking);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  if (open) {
    const ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
    title_rect_[0] = p.x; title_rect_[1] = p.y; title_rect_[2] = p.x + sz.x; title_rect_[3] = p.y + sz.y;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = ImGui::GetStyle().ItemSpacing.x * 1.5f;
    const float ty = std::floor(p.y + (h - ImGui::GetFontSize()) * 0.5f);
    // logo + name
    float x = p.x + pad;
    dl->AddText(ImVec2(x, ty), theme::accent(), ICON_FLAME);
    x += ImGui::CalcTextSize(ICON_FLAME).x + ImGui::GetStyle().ItemSpacing.x;
    ImGui::PushFont(theme::bold(), 0.f);
    dl->AddText(ImVec2(x, ty), theme::text(), "IGNIS ENGINE");
    x += ImGui::CalcTextSize("IGNIS ENGINE").x;
    ImGui::PopFont();
    // the project, centred
    const std::string& path = doc_.project_path();
    std::string project = path.empty() ? "Untitled" : fs::path(path).filename().string();
    if (doc_.dirty()) project += "  \xe2\x80\xa2";   // a bullet: unsaved changes
    const float pw = ImGui::CalcTextSize(project.c_str()).x;
    const float buttons_w = std::round(h * 1.4f) * 3.f;
    float px = std::floor(p.x + (sz.x - pw) * 0.5f);
    px = std::max(px, x + pad * 2);
    if (px + pw < p.x + sz.x - buttons_w - pad) {
      dl->AddText(ImVec2(px, ty), theme::text_dim(), project.c_str());
      if (!path.empty() && ImGui::IsMouseHoveringRect(ImVec2(px, p.y), ImVec2(px + pw, p.y + h)) && ImGui::IsWindowHovered()) ImGui::SetTooltip("%s", path.c_str());
    }
    // window controls
    const float bw = std::round(h * 1.4f);
    ImGui::SetCursorScreenPos(ImVec2(p.x + sz.x - bw * 3.f, p.y));
    if (caption_button("##min", ICON_MINUS, bw, h, false, &title_items_)) win_cmd_ = WindowCommand::Minimize;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Minimise");
    ImGui::SameLine(0, 0);
    if (caption_button("##max", win_state_.maximized ? ICON_COPY : ICON_SQUARE, bw, h, false, &title_items_)) win_cmd_ = WindowCommand::ToggleMaximize;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip(win_state_.maximized ? "Restore" : "Maximise");
    ImGui::SameLine(0, 0);
    if (caption_button("##close", ICON_X, bw, h, true, &title_items_)) request_quit();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("Close");
  }
  ImGui::End();
}

void EditorUi::toolbar() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImGuiStyle& st = ImGui::GetStyle();
  const float h = std::round(ImGui::GetFrameHeight() + st.WindowPadding.y * 1.2f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(st.ItemSpacing.x * 1.5f, std::round((h - ImGui::GetFrameHeight()) * 0.5f)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, bar_bg());
  const bool open = ImGui::BeginViewportSideBar("##Toolbar", vp, ImGuiDir_Up, h, kBarFlags | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoDocking);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  if (open) {
    const float fh = ImGui::GetFrameHeight();
    const ImVec2 sq(fh, fh);
    auto sep = [&] {
      ImGui::SameLine(0, st.ItemSpacing.x * 1.5f);
      const ImVec2 c = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x, c.y + fh * 0.2f), ImVec2(c.x, c.y + fh * 0.8f), theme::border());
      ImGui::Dummy(ImVec2(1, fh));
      ImGui::SameLine(0, st.ItemSpacing.x * 1.5f);
    };
    // file + history
    if (theme::icon_button(ICON_SAVE, ("Save  " + chord("file.save")).c_str(), false, sq)) save_project();
    ImGui::SameLine();
    ImGui::BeginDisabled(!doc_.can_undo());
    if (theme::icon_button(ICON_UNDO_2, ("Undo " + doc_.undo_label() + "  " + chord("edit.undo")).c_str(), false, sq)) doc_.undo();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!doc_.can_redo());
    if (theme::icon_button(ICON_REDO_2, ("Redo " + doc_.redo_label() + "  " + chord("edit.redo")).c_str(), false, sq)) doc_.redo();
    ImGui::EndDisabled();
    sep();
    // simulation
    const bool on = doc_.simulating();
    const bool running = on && !sim_paused_;
    {
      ImGui::PushStyleColor(ImGuiCol_Button, running ? theme::accent(0.85f) : theme::frame_bg());
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme::accent(running ? 1.f : 0.45f));
      ImGui::PushStyleColor(ImGuiCol_Text, running ? theme::col(0.08f, 0.08f, 0.09f) : theme::text());
      const char* label = running ? ICON_PLAY "  Simulating" : on ? ICON_PLAY "  Resume" : ICON_PLAY "  Simulate";
      if (ImGui::Button(label) && !running) play_simulation();
      ImGui::PopStyleColor(3);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Play the scene in the editor  %s", chord("sim.play").c_str());
    }
    ImGui::SameLine(0, 2);
    if (ImGui::ArrowButton("##simopts", ImGuiDir_Down)) ImGui::OpenPopup("sim_options");
    if (ImGui::BeginPopup("sim_options")) {
      const std::string& sp = doc_.script_path();
      ImGui::TextDisabled("Script: %s", sp.empty() ? "(none)" : fs::path(sp).filename().string().c_str());
      if (ImGui::MenuItem("Choose script plugin...", nullptr, false, !on))
        dialog_.open(FileDialog::Mode::Open, "Script plugin", files_.dir(), {".so", ".dll", ".dylib"}, "", [this](const std::string& p) { choose_script(p); });
      ImGui::Separator();
      ImGui::MenuItem(ICON_USERS "  Multiplayer test", nullptr, &net_enabled_, !on);
      ImGui::MenuItem(ICON_NETWORK "  Lockstep test", nullptr, &ls_enabled_, !on);
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!running);
    if (theme::icon_button(ICON_PAUSE, ("Pause  " + chord("sim.pause")).c_str(), on && sim_paused_, sq)) pause_simulation();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (theme::icon_button(ICON_STEP_FORWARD, ("Step one physics tick  " + chord("sim.step")).c_str(), false, sq)) step_simulation();
    ImGui::SameLine();
    ImGui::BeginDisabled(!on);
    if (theme::icon_button(ICON_SQUARE, ("Stop and restore the scene  " + chord("sim.stop")).c_str(), false, sq)) stop_simulation();
    ImGui::EndDisabled();
    if (on) {
      ImGui::SameLine(0, st.ItemSpacing.x * 2);
      ImGui::AlignTextToFramePadding();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::accent()), "%s", sim_paused_ ? "PAUSED" : "PLAYING");
      ImGui::SameLine(0, 6);
      ImGui::AlignTextToFramePadding();
      ImGui::TextDisabled("%llu ticks", static_cast<unsigned long long>(sim_steps_));
    }

    // stats, right-aligned
    const float dt = ImGui::GetIO().DeltaTime;
    if (dt > 0.f) frame_ms_ = frame_ms_ <= 0.f ? dt * 1000.f : frame_ms_ + (dt * 1000.f - frame_ms_) * 0.05f;
    char fps[32], ms[32], draws[48], ents[32];
    std::snprintf(fps, sizeof fps, "%.0f", fps_);
    std::snprintf(ms, sizeof ms, "%.1f ms", frame_ms_);
    std::snprintf(draws, sizeof draws, "%u", stats_.draws);
    std::snprintf(ents, sizeof ents, "%zu", doc_.world.entity_count());
    const char* parts[] = {ICON_GAUGE " FPS ", fps, ICON_CLOCK " Frame ", ms, ICON_LAYERS " Draws ", draws, ICON_BOX " Entities ", ents, ICON_CPU " ", backend_.c_str()};
    const float want = text_width_of_stats(parts, 10) + st.ItemSpacing.x * 3 * 5 + 8;
    const float right = ImGui::GetWindowContentRegionMax().x + ImGui::GetWindowPos().x;
    ImGui::SameLine();
    const float here = ImGui::GetCursorScreenPos().x;
    if (right - want > here) {
      ImGui::SetCursorScreenPos(ImVec2(right - want, ImGui::GetCursorScreenPos().y));
      ImGui::AlignTextToFramePadding();
      char culled[64];
      std::snprintf(culled, sizeof culled, "%u draws, %u culled", stats_.draws, stats_.culled);
      stat(ICON_GAUGE, "FPS", fps, nullptr);
      stat(ICON_CLOCK, "Frame", ms, "CPU frame time (smoothed)");
      stat(ICON_LAYERS, "Draws", draws, culled);
      stat(ICON_BOX, "Entities", ents, nullptr);
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%s", ICON_CPU);
      ImGui::SameLine(0, 4);
      const float room = right - ImGui::GetCursorScreenPos().x;
      std::string b = backend_;
      while (!b.empty() && ImGui::CalcTextSize(b.c_str()).x > room) b.pop_back();
      ImGui::TextUnformatted(b.c_str());
      if (b.size() != backend_.size() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", backend_.c_str());
    }
  }
  ImGui::End();
}

void EditorUi::status_bar() {
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImGuiStyle& st = ImGui::GetStyle();
  const float h = std::round(ImGui::GetTextLineHeight() + st.FramePadding.y * 2.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(st.ItemSpacing.x * 1.5f, st.FramePadding.y));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleColor(ImGuiCol_WindowBg, bar_bg());
  const bool open = ImGui::BeginViewportSideBar("##StatusBar", vp, ImGuiDir_Down, h, kBarFlags | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoDocking);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  if (open) {
    // right side first, so the message can take what is left
    const std::string& path = doc_.project_path();
    const bool dirty = doc_.dirty();
    char sel[48] = "";
    if (const size_t n = doc_.selection().size()) std::snprintf(sel, sizeof sel, "%zu selected", n);
    const std::string file = path.empty() ? std::string("not saved yet") : fs::path(path).filename().string();
    const std::string saved = dirty ? std::string(ICON_CIRCLE_ALERT " Unsaved changes") : std::string(ICON_CIRCLE_CHECK " Saved");
    const float gap = st.ItemSpacing.x * 3;
    const float right_w = (sel[0] ? ImGui::CalcTextSize(sel).x + gap : 0.f) + ImGui::CalcTextSize(saved.c_str()).x + gap + ImGui::CalcTextSize((ICON_FILE " " + file).c_str()).x;
    const float x1 = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;

    // the last console line; a click opens the console
    std::string msg = log_.empty() ? std::string("Ready") : log_.back();
    const bool warn = msg.find("cannot") != std::string::npos || msg.find("could not") != std::string::npos || msg.find("failed") != std::string::npos ||
                      msg.find("error") != std::string::npos || msg.find("warning") != std::string::npos;
    const char* icon = warn ? ICON_TRIANGLE_ALERT : ICON_INFO;
    const float room = x1 - right_w - gap - ImGui::GetCursorScreenPos().x - ImGui::CalcTextSize(icon).x - 8;
    const std::string full = msg;
    if (room > 0)
      while (msg.size() > 1 && ImGui::CalcTextSize(msg.c_str()).x > room) { msg.pop_back(); while (!msg.empty() && (msg.back() & 0xC0) == 0x80) msg.pop_back(); }
    ImGui::PushStyleColor(ImGuiCol_Text, warn ? theme::col(0.96f, 0.74f, 0.3f) : theme::text_dim());
    ImGui::TextUnformatted(icon);
    ImGui::SameLine(0, 6);
    ImGui::TextUnformatted(room > 0 ? msg.c_str() : "");
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) {
      if (msg.size() != full.size()) ImGui::SetTooltip("%s", full.c_str());
      if (ImGui::IsMouseClicked(0)) focus_panel("Console");
    }

    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(x1 - right_w, ImGui::GetCursorScreenPos().y));
    if (sel[0]) {
      ImGui::TextDisabled("%s", sel);
      ImGui::SameLine(0, gap);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, dirty ? theme::accent() : theme::text_dim());
    ImGui::TextUnformatted(saved.c_str());
    ImGui::PopStyleColor();
    ImGui::SameLine(0, gap);
    ImGui::TextDisabled("%s %s", ICON_FILE, file.c_str());
    if (!path.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", path.c_str());
  }
  ImGui::End();
}

}  // namespace ignis::editor

// ---- workspaces ------------------------------------------------------------------------------------------------------------------
namespace ignis::editor {

const Workspace& EditorUi::current_workspace() const {
  const Workspace* w = find_workspace(settings_.workspace);
  return w ? *w : workspaces()[0];
}

void EditorUi::set_workspace(const std::string& id) {
  if (!find_workspace(id) || id == current_workspace().id) return;
  settings_.workspace = id;
  settings_dirty_ = true;
}

std::string EditorUi::check_workspace() const {
  const Workspace& ws = current_workspace();
  std::string bad;
  auto check = [&](const char* const* list, size_t n) {
    for (size_t i = 0; i < n && list[i]; ++i) {
      const char* name = std::string_view(list[i]) == "*" ? ws.label : list[i];
      const ImGuiWindow* w = ImGui::FindWindowByName(panel_id(name).c_str());
      if (!w) bad += std::string(bad.empty() ? "" : ", ") + name + " missing";
      else if (!w->DockIsActive) bad += std::string(bad.empty() ? "" : ", ") + name + " not docked";
    }
  };
  check(ws.left, 3);
  check(ws.right, 4);
  check(ws.bottom, 5);
  check(ws.center, 2);
  return bad;
}

std::string EditorUi::panel_id(const char* name) const {
  return std::string(name) + "###" + current_workspace().id + "/" + name;
}

void EditorUi::draw_workspace_panels(const Workspace& ws) {
  using Draw = void (EditorUi::*)();
  static const std::pair<std::string_view, Draw> kPanels[] = {
      {"Viewport", &EditorUi::viewport_panel},   {"Hierarchy", &EditorUi::hierarchy_panel}, {"Inspector", &EditorUi::inspector_panel},
      {"Assets", &EditorUi::assets_panel},       {"Meshes", &EditorUi::meshes_panel},       {"Materials", &EditorUi::material_panel},
      {"Console", &EditorUi::console_panel},     {"Animation", &EditorUi::animation_panel}, {"Audio", &EditorUi::audio_panel},
      {"Particles", &EditorUi::vfx_panel},       {"UI Designer", &EditorUi::ui_designer_panel}, {"Terrain", &EditorUi::terrain_panel},
      {"Navigation", &EditorUi::nav_panel},      {"AI", &EditorUi::ai_panel},               {"Network", &EditorUi::net_panel},
      {"Lockstep", &EditorUi::lockstep_panel},     {"Layers", &EditorUi::layers_panel},       {"Sky & Weather", &EditorUi::sky_panel},
  };
  auto draw = [&](const char* const* list, size_t n) {
    for (size_t i = 0; i < n && list[i]; ++i) {
      if (std::string_view(list[i]) == "*") { stub_panel(ws); continue; }
      for (const auto& [name, fn] : kPanels)
        if (name == list[i]) { (this->*fn)(); break; }
    }
  };
  draw(ws.center, 2);   // the viewport first: other panels read what it measured this frame (hover, size)
  draw(ws.left, 3);
  draw(ws.right, 4);
  draw(ws.bottom, 5);
}

void EditorUi::build_layout(const Workspace& ws, ImGuiID dock) {
  ImGui::DockBuilderRemoveNode(dock);
  ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
  ImGui::DockBuilderSetNodeSize(dock, ImGui::GetMainViewport()->WorkSize);
  ImGuiID center = dock, left = 0, right = 0, bottom = 0;
  if (ws.left[0] && ws.left_w > 0.f) left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, ws.left_w, nullptr, &center);
  if (ws.right[0] && ws.right_w > 0.f) right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, ws.right_w, nullptr, &center);
  if (ws.bottom[0] && ws.bottom_h > 0.f) bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, ws.bottom_h, nullptr, &center);
  pending_focus_.clear();
  auto place = [&](const char* const* list, size_t n, ImGuiID node) {
    for (size_t i = 0; i < n && list[i] && node; ++i) {
      const char* name = std::string_view(list[i]) == "*" ? ws.label : list[i];
      ImGui::DockBuilderDockWindow(panel_id(name).c_str(), node);
      if (i == 0) pending_focus_.push_back(name);
    }
  };
  place(ws.left, 3, left);
  place(ws.right, 4, right);
  place(ws.bottom, 5, bottom);
  place(ws.center, 2, center);   // last: it ends up with the keyboard focus
  pending_focus_frames_ = 2;
  ImGui::DockBuilderFinish(dock);
}

void EditorUi::workspace_tabs() {
  const ImGuiStyle& st = ImGui::GetStyle();
  const Workspace* all = workspaces();
  const Workspace& cur = current_workspace();
  const float pad = std::round(st.FramePadding.x * 1.6f), gap = std::round(st.ItemSpacing.x * 0.6f);
  float full = 0.f, compact = 0.f;
  for (size_t i = 0; i < kWorkspaceCount; ++i) {
    const float iw = ImGui::CalcTextSize(all[i].icon).x;
    full += iw + gap + ImGui::CalcTextSize(all[i].label).x + pad * 2.f;
    compact += iw + pad * 2.f;
  }
  ImGui::SameLine();
  const float x0 = ImGui::GetCursorScreenPos().x + st.ItemSpacing.x * 2.f;
  const float x1 = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - st.WindowPadding.x;
  const float y0 = ImGui::GetWindowPos().y, h = ImGui::GetWindowHeight();
  ImDrawList* dl = ImGui::GetWindowDrawList();
  if (compact > x1 - x0) {   // not even the icons fit: one menu
    const std::string label = std::string(cur.icon) + "  " + cur.label;
    const float w = ImGui::CalcTextSize(label.c_str()).x + st.FramePadding.x * 2.f + 20.f;
    ImGui::SetCursorScreenPos(ImVec2(std::max(x0, x1 - w), ImGui::GetCursorScreenPos().y));
    if (ImGui::BeginMenu((label + "###workspace_menu").c_str())) {
      for (size_t i = 0; i < kWorkspaceCount; ++i)
        if (ImGui::MenuItem((std::string(all[i].icon) + "  " + all[i].label).c_str(), nullptr, &all[i] == &cur)) set_workspace(all[i].id);
      ImGui::EndMenu();
    }
    return;
  }
  const bool labels = full <= x1 - x0;
  float x = x1 - (labels ? full : compact);
  dl->AddLine(ImVec2(x - st.ItemSpacing.x, y0 + h * 0.25f), ImVec2(x - st.ItemSpacing.x, y0 + h * 0.75f), theme::border());
  for (size_t i = 0; i < kWorkspaceCount; ++i) {
    const Workspace& w = all[i];
    const bool active = &w == &cur;
    const float iw = ImGui::CalcTextSize(w.icon).x;
    const float tw = labels ? iw + gap + ImGui::CalcTextSize(w.label).x + pad * 2.f : iw + pad * 2.f;
    ImGui::SetCursorScreenPos(ImVec2(x, y0));
    ImGui::PushID(w.id);
    if (ImGui::InvisibleButton("##ws", ImVec2(tw, h))) set_workspace(w.id);
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (active) dl->AddRectFilled(ImVec2(x, y0), ImVec2(x + tw, y0 + h), theme::accent(0.12f));
    else if (hovered) dl->AddRectFilled(ImVec2(x, y0), ImVec2(x + tw, y0 + h), theme::col(1, 1, 1, 0.05f));
    if (active) dl->AddRectFilled(ImVec2(x, y0 + h - 2.f), ImVec2(x + tw, y0 + h), theme::accent());
    const float ty = std::floor(y0 + (h - ImGui::GetFontSize()) * 0.5f);
    const ImU32 ic = active ? theme::accent() : w.stub ? theme::text_dim() : theme::text();
    dl->AddText(ImVec2(x + pad, ty), ic, w.icon);
    if (labels) dl->AddText(ImVec2(x + pad + iw + gap, ty), active ? theme::text() : w.stub ? theme::text_dim() : theme::text(), w.label);
    if (hovered && ImGui::IsMouseHoveringRect(ImVec2(x, y0), ImVec2(x + tw, y0 + h)))
      ImGui::SetTooltip("%s%s\n%s", w.label, w.stub ? "  (preview)" : "", w.hint);
    x += tw;
  }
}

void EditorUi::stub_panel(const Workspace& ws) {
  if (!ImGui::Begin(panel_id(ws.label).c_str())) { ImGui::End(); return; }
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float wrap = std::min(avail.x - 40.f, 460.f * ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi);
  const float big = ImGui::GetFontSize() * 3.f;
  ImGui::PushFont(nullptr, big);
  const ImVec2 isz = ImGui::CalcTextSize(ws.icon);
  ImGui::PopFont();
  ImGui::PushFont(theme::bold(), ImGui::GetFontSize() * 1.35f / (ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi));
  const ImVec2 tsz = ImGui::CalcTextSize(ws.label);
  ImGui::PopFont();
  const ImVec2 hsz = ImGui::CalcTextSize(ws.hint, nullptr, false, wrap);
  const float total = isz.y + tsz.y + hsz.y + ImGui::GetTextLineHeight() * 3.f;
  const ImVec2 o = ImGui::GetCursorScreenPos();
  float y = o.y + std::max(0.f, (avail.y - total) * 0.45f);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddText(nullptr, big, ImVec2(std::floor(o.x + (avail.x - isz.x) * 0.5f), y), theme::accent(0.85f), ws.icon);
  y += isz.y + ImGui::GetTextLineHeight() * 0.6f;
  ImGui::SetCursorScreenPos(ImVec2(std::floor(o.x + (avail.x - tsz.x) * 0.5f), y));
  ImGui::PushFont(theme::bold(), ImGui::GetFontSize() * 1.35f / (ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi));
  ImGui::TextUnformatted(ws.label);
  ImGui::PopFont();
  y += tsz.y + ImGui::GetTextLineHeight() * 0.5f;
  const char* chip = "PREVIEW  \xc2\xb7  coming in a later version";
  const ImVec2 csz = ImGui::CalcTextSize(chip);
  const ImVec2 c0(std::floor(o.x + (avail.x - csz.x) * 0.5f) - 8.f, y);
  dl->AddRectFilled(c0, ImVec2(c0.x + csz.x + 16.f, y + csz.y + 6.f), theme::accent(0.16f), 4.f);
  dl->AddText(ImVec2(c0.x + 8.f, y + 3.f), theme::accent(), chip);
  y += csz.y + ImGui::GetTextLineHeight() * 1.2f;
  ImGui::SetCursorScreenPos(ImVec2(std::floor(o.x + (avail.x - hsz.x) * 0.5f), y));
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
  ImGui::PushStyleColor(ImGuiCol_Text, theme::text_dim());
  ImGui::TextUnformatted(ws.hint);
  ImGui::PopStyleColor();
  ImGui::PopTextWrapPos();
  ImGui::End();
}

}  // namespace ignis::editor
