// The chips along the top of the viewport (docs/EDITOR.md#viewport): view direction and field of view, what to show, camera bookmarks
// on the left; snapping, the snap steps, the fly speed and the gizmo space on the right. Each opens a small popup.
#include "editor_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>

#include <imgui_internal.h>

#include "editor_icons.h"
#include "theme.h"

namespace ignis::editor {

namespace {
struct ChipRow {
  ImVec2 min{1e30f, 1e30f}, max{-1e30f, -1e30f};
  void grow() {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    min = ImVec2(std::min(min.x, a.x), std::min(min.y, a.y));
    max = ImVec2(std::max(max.x, b.x), std::max(max.y, b.y));
  }
};

// A rounded, semi-opaque button over the scene. `on` tints it with the accent.
bool chip(const char* label, bool on, const char* tooltip, ChipRow* row) {
  ImGui::PushStyleColor(ImGuiCol_Button, on ? theme::accent(0.35f) : theme::col(0.086f, 0.094f, 0.11f, 0.82f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, on ? theme::accent(0.5f) : theme::col(0.17f, 0.19f, 0.22f, 0.92f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme::accent(0.6f));
  ImGui::PushStyleColor(ImGuiCol_Text, on ? theme::accent() : theme::text());
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.f);
  const bool pressed = ImGui::Button(label);
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(4);
  row->grow();
  if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tooltip);
  return pressed;
}

// Under the chip just drawn.
void popup_below(const char* id) {
  ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 4.f));
  ImGui::OpenPopup(id);
}
}  // namespace

void EditorUi::viewport_header(ImVec2 origin, ImVec2 avail) {
  const ImGuiStyle& st = ImGui::GetStyle();
  const float pad = 6.f, gap = 4.f;
  ChipRow row;
  ImGui::PushID("vp_header");
  ImGui::SetCursorScreenPos(ImVec2(origin.x + pad, origin.y + pad));

  // ---- left: view, show, bookmarks ----
  char buf[96];
  std::snprintf(buf, sizeof buf, "%s  Perspective  %s", ICON_VIDEO, ICON_CHEVRON_DOWN);
  if (chip(buf, false, "View direction and field of view", &row)) popup_below("vp_view");
  ImGui::SameLine(0, gap);
  std::snprintf(buf, sizeof buf, "%s  Show  %s", ICON_EYE, ICON_CHEVRON_DOWN);
  if (chip(buf, false, "Grid, overlays and gizmos", &row)) popup_below("vp_show");
  ImGui::SameLine(0, gap);
  std::snprintf(buf, sizeof buf, "%s  %zu  %s", ICON_CAMERA, doc_.bookmarks.size(), ICON_CHEVRON_DOWN);
  if (chip(buf, false, "Camera bookmarks (Alt+1..9 recall, Alt+Shift+1..9 store)", &row)) popup_below("vp_bookmarks");

  // ---- right: snapping, speed, space (laid out from the right edge) ----
  char snap_move[32], snap_rot[32], snap_scale[32], speed[32];
  std::snprintf(snap_move, sizeof snap_move, "%s %g m##sm", ICON_GRID_3X3, double(settings_.snap_move));
  std::snprintf(snap_rot, sizeof snap_rot, "%s %g\xc2\xb0##sr", ICON_ROTATE_CW, double(settings_.snap_rotate));
  std::snprintf(snap_scale, sizeof snap_scale, "%s %g##ss", ICON_SCALE_3D, double(settings_.snap_scale));
  std::snprintf(speed, sizeof speed, "%s %.1f m/s##cs", ICON_GAUGE, double(fly_.speed));
  const bool local = gizmo_local_ || gizmo_op_ == 2;
  const char* space = local ? ICON_BOX "  Local##sp" : ICON_GLOBE "  World##sp";
  const char* labels[] = {ICON_MAGNET "##snap", snap_move, snap_rot, snap_scale, speed, space};
  float total = 0.f;
  for (const char* l : labels) total += ImGui::CalcTextSize(l, nullptr, true).x + st.FramePadding.x * 2.f + gap;
  const float x_right = origin.x + avail.x - pad - total + gap;
  if (x_right > row.max.x + 12.f) {
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(ImVec2(x_right, origin.y + pad));
    if (chip(labels[0], settings_.snap, settings_.snap ? "Snapping on (Ctrl inverts it while dragging)" : "Snapping off (Ctrl snaps while dragging)", &row)) {
      settings_.snap = !settings_.snap;
      settings_dirty_ = true;
    }
    ImGui::SameLine(0, gap);
    if (chip(snap_move, false, "Move snap step", &row)) popup_below("vp_snap_move");
    ImGui::SameLine(0, gap);
    if (chip(snap_rot, false, "Rotation snap step", &row)) popup_below("vp_snap_rot");
    ImGui::SameLine(0, gap);
    if (chip(snap_scale, false, "Scale snap step", &row)) popup_below("vp_snap_scale");
    ImGui::SameLine(0, gap);
    if (chip(speed, false, "Fly speed (the mouse wheel changes it while flying)", &row)) popup_below("vp_speed");
    ImGui::SameLine(0, gap);
    if (chip(space, local, gizmo_op_ == 2 ? "Scale is always local" : "Gizmo space: click to switch (X)", &row) && gizmo_op_ != 2) gizmo_local_ = !gizmo_local_;
  }

  // ---- popups ----
  if (ImGui::BeginPopup("vp_view")) {
    ImGui::TextDisabled("Look along");
    if (ImGui::MenuItem("Top", chord("view.top").c_str())) view_preset(0);
    if (ImGui::MenuItem("Front", chord("view.front").c_str())) view_preset(1);
    if (ImGui::MenuItem("Right", chord("view.right").c_str())) view_preset(2);
    ImGui::Separator();
    if (ImGui::MenuItem("Frame selection", chord("view.frame_selection").c_str(), false, !doc_.selection().empty())) frame_selection();
    if (ImGui::MenuItem("Frame all", chord("view.frame_all").c_str())) frame_all();
    ImGui::Separator();
    ImGui::SetNextItemWidth(160.f);
    ImGui::SliderFloat("Field of view", &fov_deg_, 20.f, 120.f, "%.0f\xc2\xb0");
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("vp_show")) {
    show_flag_items();
    ImGui::Separator();
    ImGui::MenuItem("Shadows", nullptr, &shadows_);
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("vp_bookmarks")) {
    bookmark_items();
    ImGui::EndPopup();
  }
  auto step_popup = [&](const char* id, const char* label, float* v, float speed_, float lo, float hi, const char* fmt, std::initializer_list<float> presets) {
    if (!ImGui::BeginPopup(id)) return;
    for (float p : presets) {
      char t[32];
      std::snprintf(t, sizeof t, fmt, double(p));
      if (ImGui::MenuItem(t, nullptr, std::fabs(*v - p) < 1e-5f)) { *v = p; settings_dirty_ = true; }
    }
    ImGui::Separator();
    ImGui::SetNextItemWidth(120.f);
    if (ImGui::DragFloat(label, v, speed_, lo, hi, fmt, ImGuiSliderFlags_AlwaysClamp)) settings_dirty_ = true;
    ImGui::EndPopup();
  };
  step_popup("vp_snap_move", "Move step", &settings_.snap_move, 0.01f, 0.001f, 100.f, "%g m", {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.f, 5.f, 10.f});
  step_popup("vp_snap_rot", "Rotation step", &settings_.snap_rotate, 0.1f, 0.1f, 180.f, "%g\xc2\xb0", {1.f, 5.f, 10.f, 15.f, 30.f, 45.f, 90.f});
  step_popup("vp_snap_scale", "Scale step", &settings_.snap_scale, 0.01f, 0.001f, 10.f, "%g", {0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.f});
  if (ImGui::BeginPopup("vp_speed")) {
    for (float p : {0.5f, 1.f, 2.f, 4.f, 8.f, 16.f, 32.f, 64.f}) {
      char t[32];
      std::snprintf(t, sizeof t, "%g m/s", double(p));
      if (ImGui::MenuItem(t, nullptr, std::fabs(fly_.speed - p) < 1e-4f)) fly_.speed = p;
    }
    ImGui::Separator();
    ImGui::SetNextItemWidth(120.f);
    ImGui::DragFloat("Fly speed", &fly_.speed, 0.05f, 0.2f, 200.f, "%.1f m/s", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
    ImGui::EndPopup();
  }
  ImGui::PopID();
  vp_header_min_ = row.min;
  vp_header_max_ = row.max;
}

}  // namespace ignis::editor
