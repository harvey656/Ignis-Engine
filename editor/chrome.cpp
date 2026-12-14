// The bars around the editor's dock space (docs/EDITOR.md#window): the title bar (drawn by the editor when the window has no system frame),
// the main toolbar under the menus, and the status bar at the bottom. Each is a Dear ImGui viewport side bar, so the dock space fills what is left.
#include "editor_ui.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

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
