// The Brush tool and the brush inspector (docs/BRUSHES.md#in-the-editor). Drag on a surface to draw a brush of the shape chosen in the bar (added
// solid, or a subtraction that digs down from the surface); a click picks a brush and the face under the mouse; the selected brush shows a handle on each
// face, dragged to move the face along its normal (snapped to the grid, Ctrl for free moves). The inspector edits the operation, the CSG order, the
// collider switch, and the selected face's material and texture alignment.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <imgui.h>
#include <ImGuizmo.h>

#include "brush/brush_scene.h"
#include "brush_view.h"
#include "editor_icons.h"
#include "editor_ui.h"
#include "theme.h"

namespace ignis::editor {
using brush::Brush;
using namespace brushview;

namespace {

std::string face_label(const Brush& b, uint32_t f) {
  const float* n = b.planes + f * 4;
  static const char* kAxis[] = {"X", "Y", "Z"};
  for (int a = 0; a < 3; ++a)
    if (std::fabs(n[a]) > 0.999f) return std::string(n[a] > 0 ? "+" : "-") + kAxis[a] + (a == 1 ? (n[a] > 0 ? " (top)" : " (bottom)") : "");
  char buf[48];
  std::snprintf(buf, sizeof buf, "(%.2f, %.2f, %.2f)", n[0], n[1], n[2]);
  return buf;
}

constexpr float kGrids[] = {0.125f, 0.25f, 0.5f, 1.f, 2.f, 4.f};

}  // namespace

uint64_t EditorUi::create_brush(int shape, bool subtract, const float mn[3], const float mx[3]) {
  float lo[3], hi[3], c[3];
  for (int a = 0; a < 3; ++a) {
    lo[a] = std::min(mn[a], mx[a]);
    hi[a] = std::max(mn[a], mx[a]);
    if (hi[a] - lo[a] < 1e-3f) return 0;
    c[a] = 0.5f * (lo[a] + hi[a]);
  }
  const float llo[3] = {lo[0] - c[0], lo[1] - c[1], lo[2] - c[2]}, lhi[3] = {hi[0] - c[0], hi[1] - c[1], hi[2] - c[2]};
  const brush::BrushShape s = brush::BrushShape(std::clamp(shape, 0, int(brush::BrushShape::Count) - 1));
  std::vector<Brush> parts = brush::make_shape(s, llo, lhi, uint32_t(std::clamp(brush_sides_, 3, 30)), uint32_t(std::clamp(brush_steps_, 1, 64)));
  if (parts.empty()) return 0;
  uint32_t order = 0;
  bool any = false;
  doc_.world.each<Brush>([&](Entity, Brush& b) { order = std::max(order, b.order); any = true; });
  if (any) ++order;   // drawn last: cuts (or fills) everything before it
  const std::string name = std::string(brush::shape_name(s)) + (subtract ? " cut" : "");
  doc_.begin_edit("Create brush");
  uint64_t first = 0;
  std::vector<uint64_t> made;
  for (Brush& b : parts) {
    b.op = subtract ? uint32_t(brush::BrushOp::Subtract) : uint32_t(brush::BrushOp::Add);
    b.order = order;
    float bmn[3], bmx[3], bc[3] = {0, 0, 0};
    if (brush::brush_bounds(b, bmn, bmx))   // each piece centred on its own entity, so the gizmo sits in its middle
      for (int a = 0; a < 3; ++a) bc[a] = 0.5f * (bmn[a] + bmx[a]);
    const float back[3] = {-bc[0], -bc[1], -bc[2]};
    brush::translate_brush(b, back);
    Transform t;
    for (int a = 0; a < 3; ++a) t.position[a] = c[a] + bc[a];
    const uint64_t u = doc_.create_entity(name, 0, &t);
    if (!u) continue;
    doc_.add_component(u, doc_.brush.brush);
    doc_.set_component(u, doc_.brush.brush, &b);
    made.push_back(u);
    if (!first) first = u;
  }
  doc_.end_edit();
  if (first) {
    if (made.size() == 1) doc_.select(first);
    else doc_.select_only(made);
    face_uid_ = first;
    face_sel_ = -1;
  }
  return first;
}

bool EditorUi::brush_pick(const ViewSpec& v, ImVec2 mouse, uint64_t* uid, int* face, float* tout) {
  Ray ray;
  if (!ray_from_viewport(v.view, v.proj, (mouse.x - vp_origin_.x) / vp_size_.x, (mouse.y - vp_origin_.y) / vp_size_.y, &ray)) return false;
  const PickHit hit = pick(doc_, ray, [&](uint64_t u) {
    if (hidden(u) || locked(u)) return true;
    const Entity e = doc_.find(u);
    return !e.valid() || !doc_.world.has<Brush>(e);
  });
  if (!hit.uid) return false;
  const Entity e = doc_.find(hit.uid);
  const Brush* b = doc_.world.get<Brush>(e);
  const WorldMatrix* wm = doc_.world.get<WorldMatrix>(e);
  Mat4 inv;
  if (!b || !wm || !invert(wm->m, &inv)) return false;
  // the face whose plane the hit point lies on
  const float pw[3] = {ray.origin[0] + ray.dir[0] * hit.distance, ray.origin[1] + ray.dir[1] * hit.distance, ray.origin[2] + ray.dir[2] * hit.distance};
  float pl[3];
  xform(inv, pw, pl);
  int best = -1;
  float best_d = 1e30f;
  for (uint32_t f = 0; f < b->face_count; ++f) {
    const float* n = b->planes + f * 4;
    const float d = std::fabs(n[0] * pl[0] + n[1] * pl[1] + n[2] * pl[2] - n[3]);
    if (d < best_d && !brush::face_polygon(*b, f).empty()) { best_d = d; best = int(f); }
  }
  *uid = hit.uid;
  *face = best;
  if (tout) *tout = hit.distance;
  return true;
}

void EditorUi::brush_tool_viewport(ImDrawList* dl, const ViewSpec& v) {
  ImGuiIO& io = ImGui::GetIO();
  Proj pj;
  pj.vp = v.proj * v.view;
  pj.origin = vp_origin_;
  pj.size = vp_size_;
  const bool free_click = vp_hovered_ && !looking_ && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing() && !doc_.locked();
  const float grid = io.KeyCtrl ? 0.f : brush_grid_;
  char buf[160];

  // every brush's outline: subtractions in orange (they show only as holes), additions faint
  const uint64_t prim = doc_.primary();
  doc_.world.each<Brush, WorldMatrix>([&](Entity e, Brush& b, WorldMatrix& wm) {
    const uint64_t u = doc_.uid_of(e);
    if (!u || hidden(u) || u == prim) return;
    const bool sub = b.op == uint32_t(brush::BrushOp::Subtract);
    const ImU32 col = sub ? theme::col(1.f, 0.6f, 0.2f, 0.75f) : theme::col(0.6f, 0.75f, 1.f, 0.35f);
    for (const auto& poly : world_faces(b, wm.m))
      for (size_t i = 0; i < poly.size(); ++i) pj.line(dl, poly[i].data(), poly[(i + 1) % poly.size()].data(), col, sub ? 1.5f : 1.f);
  });

  if (brush_mode_ == BrushMode::Vertices || brush_mode_ == BrushMode::Edges) { brush_edit_viewport(dl, v); return; }
  if (brush_mode_ == BrushMode::Clip) { brush_clip_viewport(dl, v); return; }

  // the selected brush: outline, the selected face, a handle per face
  face_hover_ = -1;
  const Entity pe = prim ? doc_.find(prim) : Entity{};
  Brush* pb = pe.valid() ? doc_.world.get<Brush>(pe) : nullptr;
  const WorldMatrix* pwm = pe.valid() ? doc_.world.get<WorldMatrix>(pe) : nullptr;
  if (face_uid_ != prim) { face_uid_ = prim; face_sel_ = -1; }
  if (pb && pwm && !locked(prim)) {
    const auto faces = world_faces(*pb, pwm->m);
    for (size_t f = 0; f < faces.size(); ++f) {
      const auto& poly = faces[f];
      if (poly.empty()) continue;
      if (int(f) == face_sel_) {
        std::vector<ImVec2> pts;
        for (const auto& p : poly) { ImVec2 s; if (pj.point(p.data(), &s)) pts.push_back(s); }
        if (pts.size() == poly.size()) dl->AddConvexPolyFilled(pts.data(), int(pts.size()), theme::accent(0.22f));
      }
      for (size_t i = 0; i < poly.size(); ++i) pj.line(dl, poly[i].data(), poly[(i + 1) % poly.size()].data(), int(f) == face_sel_ ? theme::accent() : theme::col(1.f, 1.f, 1.f, 0.85f), int(f) == face_sel_ ? 2.f : 1.5f);
    }
    if (!brush_drawing_) {
      for (size_t f = 0; f < faces.size(); ++f) {
        if (faces[f].empty()) continue;
        float c[3] = {0, 0, 0};
        for (const auto& p : faces[f]) for (int a = 0; a < 3; ++a) c[a] += p[a] / float(faces[f].size());
        ImVec2 s;
        if (!pj.point(c, &s)) continue;
        const float dx = io.MousePos.x - s.x, dy = io.MousePos.y - s.y;
        const bool hov = face_drag_ < 0 && vp_hovered_ && dx * dx + dy * dy < 64.f;
        if (hov) face_hover_ = int(f);
        const bool act = face_drag_ == int(f) || hov;
        const float r = act ? 6.f : 4.5f;
        dl->AddRectFilled(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), act ? theme::accent() : theme::col(1.f, 1.f, 1.f, 0.95f), 1.5f);
        dl->AddRect(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), theme::col(0, 0, 0, 0.7f), 1.5f);
      }
    }
  }

  // dragging a face
  if (face_drag_ >= 0) {
    const Entity e = doc_.find(face_uid_);
    if (!e.valid() || !doc_.world.has<Brush>(e) || face_drag_start_.size() != sizeof(Brush)) {
      face_drag_ = -1;
      extrude_ = false;
      extrude_uid_ = 0;
      if (doc_.in_edit()) doc_.end_edit();
    } else {
      const float px = (io.MousePos.x - face_drag_px_[0]) * face_drag_dir_[0] + (io.MousePos.y - face_drag_px_[1]) * face_drag_dir_[1];
      const float delta = snap(px / face_drag_units_, grid);
      Brush b;
      std::memcpy(&b, face_drag_start_.data(), sizeof b);
      if (extrude_) {
        // Shift+drag: a new brush grows out of the face (made at the first step, updated after; centred on release)
        Brush x;
        if (delta != face_drag_done_ && brush::extrude_face(b, uint32_t(face_drag_), delta, &x)) {
          if (!doc_.in_edit()) doc_.begin_edit("Extrude brush face");
          if (!extrude_uid_) {
            Transform t;
            if (const Transform* st = doc_.world.get<Transform>(e)) t = *st;
            extrude_uid_ = doc_.create_entity(doc_.name_of(face_uid_), doc_.parent_of(face_uid_), &t);
            if (extrude_uid_) doc_.add_component(extrude_uid_, doc_.brush.brush);
          }
          if (extrude_uid_) doc_.set_component(extrude_uid_, doc_.brush.brush, &x);
          face_drag_done_ = delta;
        }
      } else if (delta != face_drag_done_ && brush::move_face(b, uint32_t(face_drag_), delta)) {
        if (!doc_.in_edit()) doc_.begin_edit("Move brush face");
        face_drag_done_ = delta;
        doc_.set_component(face_uid_, doc_.brush.brush, &b);
      }
      std::snprintf(buf, sizeof buf, extrude_ ? "extrude %+.2f m" : "%+.2f m", face_drag_done_);
      dl->AddText(ImVec2(io.MousePos.x + 14, io.MousePos.y - 18), theme::text(), buf);
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (extrude_ && extrude_uid_) recentre_brush(doc_, extrude_uid_);
        if (doc_.in_edit()) doc_.end_edit();
        if (extrude_ && extrude_uid_) {
          std::snprintf(buf, sizeof buf, "brush: face %d extruded %.2f m", face_drag_, face_drag_done_);
          doc_.select(extrude_uid_);
          face_uid_ = extrude_uid_;
          face_sel_ = -1;
        } else {
          std::snprintf(buf, sizeof buf, "brush: face %d moved %.2f m", face_drag_, face_drag_done_);
          face_sel_ = face_drag_;
        }
        tool_report_ = buf;
        face_drag_ = -1;
        extrude_ = false;
        extrude_uid_ = 0;
      }
    }
    return;
  }

  // press: a handle starts a face drag, anything else may become a drawn brush or a click
  if (free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (face_hover_ >= 0 && pb && pwm) {
      // pixels per local unit along the face normal, at the face's centre
      const std::vector<brush::Vec3d> poly = brush::face_polygon(*pb, uint32_t(face_hover_));
      float c[3] = {0, 0, 0};
      for (const auto& p : poly) { c[0] += float(p.x) / float(poly.size()); c[1] += float(p.y) / float(poly.size()); c[2] += float(p.z) / float(poly.size()); }
      const float* n = pb->planes + face_hover_ * 4;
      const float c1[3] = {c[0] + n[0], c[1] + n[1], c[2] + n[2]};
      float w0[3], w1[3];
      xform(pwm->m, c, w0);
      xform(pwm->m, c1, w1);
      ImVec2 s0, s1;
      if (pj.point(w0, &s0) && pj.point(w1, &s1)) {
        const float dx = s1.x - s0.x, dy = s1.y - s0.y, l = std::sqrt(dx * dx + dy * dy);
        if (l > 1.f) {   // a face seen edge-on along its normal cannot be dragged
          face_drag_ = face_hover_;
          face_sel_ = face_hover_;
          face_drag_px_[0] = io.MousePos.x; face_drag_px_[1] = io.MousePos.y;
          face_drag_dir_[0] = dx / l; face_drag_dir_[1] = dy / l;
          face_drag_units_ = l;
          face_drag_done_ = 0.f;
          face_drag_start_.resize(sizeof(Brush));
          std::memcpy(face_drag_start_.data(), pb, sizeof(Brush));
          extrude_ = io.KeyShift;   // Shift: extrude a new brush; the edit opens at the first real change
          extrude_uid_ = 0;
          return;
        }
      }
    }
    brush_press_ = true;
    brush_drawing_ = false;
    brush_press_pos_ = io.MousePos;
    float p[3];
    uint64_t on = 0;
    if (surface_hit(v, io.MousePos, p, &on, false)) {
      brush_a_[0] = snap(p[0], grid);
      brush_a_[1] = std::round(p[1] * 1000.f) / 1000.f;
      brush_a_[2] = snap(p[2], grid);
      std::copy(brush_a_, brush_a_ + 3, brush_b_);
    } else {
      brush_a_[1] = NAN;   // no surface: a click only
    }
  }
  if (!brush_press_) return;
  const float mdx = io.MousePos.x - brush_press_pos_.x, mdy = io.MousePos.y - brush_press_pos_.y;
  if (!brush_drawing_ && std::isfinite(brush_a_[1]) && mdx * mdx + mdy * mdy > 25.f) brush_drawing_ = true;
  const bool down_dir = brush_subtract_ != io.KeyShift;   // a subtraction digs down from the surface, an addition rises; Shift swaps
  if (brush_drawing_) {
    Ray ray;
    if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - vp_origin_.x) / vp_size_.x, (io.MousePos.y - vp_origin_.y) / vp_size_.y, &ray) && std::fabs(ray.dir[1]) > 1e-5f) {
      const float t = (brush_a_[1] - ray.origin[1]) / ray.dir[1];
      if (t > 0.f) {
        brush_b_[0] = snap(ray.origin[0] + ray.dir[0] * t, grid);
        brush_b_[1] = brush_a_[1];
        brush_b_[2] = snap(ray.origin[2] + ray.dir[2] * t, grid);
      }
    }
    const float y0 = brush_a_[1], y1 = brush_a_[1] + (down_dir ? -brush_height_ : brush_height_);
    const float x0 = brush_a_[0], x1 = brush_b_[0], z0 = brush_a_[2], z1 = brush_b_[2];
    const float cs[8][3] = {{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}};
    const ImU32 col = brush_subtract_ ? theme::col(1.f, 0.6f, 0.2f) : theme::accent();
    for (int i = 0; i < 4; ++i) {
      pj.line(dl, cs[i], cs[(i + 1) % 4], col, 2.f);
      pj.line(dl, cs[4 + i], cs[4 + (i + 1) % 4], col, 1.5f);
      pj.line(dl, cs[i], cs[4 + i], col, 1.f);
    }
    std::snprintf(buf, sizeof buf, "%.2f x %.2f x %.2f m", std::fabs(x1 - x0), brush_height_, std::fabs(z1 - z0));
    dl->AddText(ImVec2(io.MousePos.x + 14, io.MousePos.y + 8), theme::text(), buf);
  }
  if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
  brush_press_ = false;
  if (brush_drawing_) {
    brush_drawing_ = false;
    const float mn[3] = {std::min(brush_a_[0], brush_b_[0]), down_dir ? brush_a_[1] - brush_height_ : brush_a_[1], std::min(brush_a_[2], brush_b_[2])};
    const float mx[3] = {std::max(brush_a_[0], brush_b_[0]), down_dir ? brush_a_[1] : brush_a_[1] + brush_height_, std::max(brush_a_[2], brush_b_[2])};
    const uint64_t u = create_brush(brush_shape_, brush_subtract_, mn, mx);
    if (u) std::snprintf(buf, sizeof buf, "brush: %s %s %.2f x %.2f x %.2f", brush::shape_name(brush::BrushShape(brush_shape_)), brush_subtract_ ? "subtract" : "add",
                         mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]);
    else std::snprintf(buf, sizeof buf, "brush: too small (drag a footprint of at least one grid step)");
    tool_report_ = buf;
    return;
  }
  // a click: a brush and its face, else whatever is there
  uint64_t u = 0;
  int f = -1;
  if (brush_pick(v, io.MousePos, &u, &f, nullptr)) {
    doc_.select(u, io.KeyCtrl);
    face_uid_ = doc_.primary();
    face_sel_ = face_uid_ == u ? f : -1;
    if (pb == nullptr || prim != u) focus_panel("Inspector");
    std::snprintf(buf, sizeof buf, "brush: picked %s face %d", doc_.name_of(u).c_str(), f);
    tool_report_ = buf;
  } else {
    Ray ray;
    if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - vp_origin_.x) / vp_size_.x, (io.MousePos.y - vp_origin_.y) / vp_size_.y, &ray)) {
      const PickHit hit = pick(doc_, ray, [this](uint64_t q) { return hidden(q) || locked(q); });
      if (hit.uid) doc_.select(hit.uid, io.KeyCtrl);
      else if (!io.KeyCtrl) doc_.clear_selection();
    }
    face_sel_ = -1;
  }
}

void EditorUi::brush_tool_bar() {
  const float fh = ImGui::GetFrameHeight();
  auto label = [&](const char* t) { ImGui::AlignTextToFramePadding(); ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%s", t); ImGui::SameLine(); };
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(ICON_HAMMER "  Brush");
  ImGui::SameLine();
  static const char* kModes[] = {"Faces", "Vertices", "Edges", "Clip"};
  static const char* kModeTips[] = {"Draw brushes, pick faces, drag face handles (Shift+drag: extrude a new brush)", "Drag the selected brush's corners",
                                    "Drag the selected brush's edges", "Drag a line across the selected brush to cut it"};
  for (int i = 0; i < int(BrushMode::Count); ++i) {
    if (i) ImGui::SameLine(0, 2.f);
    const bool on = int(brush_mode_) == i;
    if (on) ImGui::PushStyleColor(ImGuiCol_Button, theme::accent(0.45f));
    if (ImGui::Button(kModes[i])) set_brush_mode(BrushMode(i));
    if (on) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", kModeTips[i]);
  }
  ImGui::SameLine();
  auto grid_combo = [&] {
    label("Grid");
    ImGui::SetNextItemWidth(fh * 3.f);
    char cur[16];
    std::snprintf(cur, sizeof cur, "%g m", brush_grid_);
    if (ImGui::BeginCombo("##grid", cur)) {
      for (float g : kGrids) {
        char t[16];
        std::snprintf(t, sizeof t, "%g m", g);
        if (ImGui::Selectable(t, brush_grid_ == g)) brush_grid_ = g;
      }
      ImGui::EndCombo();
    }
  };
  if (brush_mode_ == BrushMode::Vertices || brush_mode_ == BrushMode::Edges) {
    grid_combo();
    ImGui::SameLine();
    label("Drag: move on the plane facing you   Shift: add   Ctrl: free");
    return;
  }
  if (brush_mode_ == BrushMode::Clip) {
    grid_combo();
    ImGui::SameLine();
    label("Keep");
    ImGui::SetNextItemWidth(fh * 3.4f);
    static const char* kKeep[] = {"Both", "Back", "Front"};
    ImGui::Combo("##keep", &clip_keep_, kKeep, 3);
    ImGui::SameLine();
    ImGui::BeginDisabled(!clip_has_);
    if (ImGui::Button("Cut")) brush_clip_apply();
    ImGui::EndDisabled();
    ImGui::SameLine();
    label("Drag a line   Enter: cut   Tab: keep");
    return;
  }
  ImGui::SetNextItemWidth(fh * 4.6f);
  if (ImGui::BeginCombo("##shape", brush::shape_name(brush::BrushShape(brush_shape_)))) {
    for (int k = 0; k < int(brush::BrushShape::Count); ++k)
      if (ImGui::Selectable(brush::shape_name(brush::BrushShape(k)), brush_shape_ == k)) brush_shape_ = k;
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  for (int i = 0; i < 2; ++i) {
    if (i) ImGui::SameLine(0, 2.f);
    const bool on = brush_subtract_ == (i == 1);
    if (on) ImGui::PushStyleColor(ImGuiCol_Button, i ? theme::col(0.75f, 0.4f, 0.1f, 0.7f) : theme::accent(0.45f));
    if (ImGui::Button(i ? ICON_MINUS " Subtract" : ICON_PLUS " Add")) brush_subtract_ = i == 1;
    if (on) ImGui::PopStyleColor();
  }
  ImGui::SameLine();
  label("Height");
  ImGui::SetNextItemWidth(fh * 3.4f);
  ImGui::DragFloat("##h", &brush_height_, 0.05f, 0.05f, 100.f, "%.2f m");
  brush_height_ = std::clamp(brush_height_, 0.05f, 1000.f);
  ImGui::SameLine();
  grid_combo();
  const brush::BrushShape s = brush::BrushShape(brush_shape_);
  if (s == brush::BrushShape::Cylinder || s == brush::BrushShape::Cone || s == brush::BrushShape::Stairs) {
    ImGui::SameLine();
    label(s == brush::BrushShape::Stairs ? "Steps" : "Sides");
    ImGui::SetNextItemWidth(fh * 2.6f);
    int& n = s == brush::BrushShape::Stairs ? brush_steps_ : brush_sides_;
    ImGui::DragInt("##n", &n, 0.2f, s == brush::BrushShape::Stairs ? 1 : 3, s == brush::BrushShape::Stairs ? 64 : 30);
  }
  ImGui::SameLine();
  label("Drag: draw   Shift: flip / extrude   Ctrl: free");
}

void EditorUi::brush_inspector(uint64_t uid, void* bytes, bool* changed, bool* begin, bool* end) {
  Brush& b = *static_cast<Brush*>(bytes);
  auto track = [&](bool edited) {
    if (ImGui::IsItemActivated()) *begin = true;
    if (edited) *changed = true;
    if (ImGui::IsItemDeactivated()) *end = true;
  };
  auto once = [&] { *changed = *begin = *end = true; };   // a button: one complete edit
  const bool valid = brush::brush_valid(b);
  int op = b.op == uint32_t(brush::BrushOp::Subtract) ? 1 : 0;
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Operation");
  ImGui::SameLine();
  if (ImGui::RadioButton("Add", op == 0)) { b.op = uint32_t(brush::BrushOp::Add); once(); }
  ImGui::SameLine();
  if (ImGui::RadioButton("Subtract", op == 1)) { b.op = uint32_t(brush::BrushOp::Subtract); once(); }
  int order = int(b.order);
  ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 5.f);
  const bool oe = ImGui::InputInt("Order", &order);
  if (oe) { b.order = uint32_t(std::max(order, 0)); once(); }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("CSG order: brushes go from low to high; a subtraction cuts only the brushes before it");
  bool col = b.collide != 0;
  if (ImGui::Checkbox("Collide", &col)) { b.collide = col ? 1u : 0u; once(); }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Its visible faces become a static mesh collider (in the game, and while simulating)");
  float mn[3], mx[3];
  if (valid && brush::brush_bounds(b, mn, mx)) ImGui::TextDisabled("%u faces, %.2f x %.2f x %.2f (local)", b.face_count, mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]);
  else ImGui::TextColored(ImVec4(1.f, 0.55f, 0.4f, 1.f), "Not a closed solid: it is skipped");
  if (ImGui::Button("Fit textures (all faces)")) {
    for (uint32_t f = 0; f < b.face_count; ++f) brush::set_face_uv(b, f, brush::fit_face_uv(b, f));
    once();
  }
  ImGui::SameLine();
  if (ImGui::Button("World-aligned (all)")) {
    for (uint32_t f = 0; f < b.face_count; ++f) brush::set_face_uv(b, f, brush::FaceUV{});
    once();
  }

  if (ImGui::Button(ICON_BOX " Convert to static mesh")) convert_pending_ = true;
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
    ImGui::SetTooltip("Bakes the visible faces of the selected brushes into one mesh (saved as a glTF in the project's meshes folder) and deletes the brushes");

  // the face
  if (face_uid_ != uid) { face_uid_ = uid; face_sel_ = -1; }
  ImGui::SeparatorText("Face");
  const std::string cur = face_sel_ >= 0 && uint32_t(face_sel_) < b.face_count ? std::to_string(face_sel_) + "  " + face_label(b, uint32_t(face_sel_)) : "(click one with the Brush tool)";
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##face", cur.c_str())) {
    for (uint32_t f = 0; f < b.face_count; ++f) {
      const std::string l = std::to_string(f) + "  " + face_label(b, f) + (brush::face_polygon(b, f).empty() ? "  (unused)" : "");
      if (ImGui::Selectable(l.c_str(), int(f) == face_sel_)) face_sel_ = int(f);
    }
    ImGui::EndCombo();
  }
  if (face_sel_ < 0 || uint32_t(face_sel_) >= b.face_count) return;
  const uint32_t f = uint32_t(face_sel_);
  // material
  const uint32_t def = brushes_.default_material();
  auto mat_name = [&](uint32_t m) -> std::string {
    if (m == kNoAsset || m >= doc_.assets.materials.size() || m == def) return "Default grid";
    return "Material " + std::to_string(m);
  };
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##mat", (ICON_LAYERS "  " + mat_name(b.materials[f])).c_str())) {
    if (ImGui::Selectable("Default grid", b.materials[f] == kNoAsset)) { b.materials[f] = kNoAsset; once(); }
    for (uint32_t m = 0; m < doc_.assets.materials.size(); ++m) {
      if (m == def) continue;
      ImGui::PushID(int(m));
      if (ImGui::Selectable(mat_name(m).c_str(), b.materials[f] == m)) { b.materials[f] = m; once(); }
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  // alignment
  brush::FaceUV fu = brush::face_uv(b, f);
  float sh[2] = {fu.shift[0], fu.shift[1]}, sc[2] = {fu.scale[0], fu.scale[1]}, rot = fu.rotation;
  bool e1 = ImGui::DragFloat2("Shift", sh, 0.01f, -100.f, 100.f, "%.3f");
  track(e1);
  bool e2 = ImGui::DragFloat2("Scale (m)", sc, 0.01f, -100.f, 100.f, "%.3f");
  track(e2);
  bool e3 = ImGui::DragFloat("Rotation", &rot, 0.5f, -360.f, 360.f, "%.1f deg");
  track(e3);
  if (e1 || e2 || e3) {
    for (int k = 0; k < 2; ++k) { fu.shift[k] = sh[k]; fu.scale[k] = std::fabs(sc[k]) < 1e-3f ? (sc[k] < 0 ? -1e-3f : 1e-3f) : sc[k]; }
    fu.rotation = rot;
    brush::set_face_uv(b, f, fu);
  }
  if (ImGui::Button("Fit")) { brush::set_face_uv(b, f, brush::fit_face_uv(b, f)); once(); }
  ImGui::SameLine();
  if (ImGui::Button("Reset")) { brush::set_face_uv(b, f, brush::FaceUV{}); once(); }
  ImGui::SameLine();
  if (ImGui::Button("Rotate 90")) { fu.rotation = std::fmod(fu.rotation + 90.f, 360.f); brush::set_face_uv(b, f, fu); once(); }
  ImGui::SameLine();
  if (ImGui::Button("To all faces")) {
    for (uint32_t g = 0; g < b.face_count; ++g) { b.materials[g] = b.materials[f]; brush::set_face_uv(b, g, fu); }
    once();
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Give every face this face's material and alignment");
  ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 4.f);
  ImGui::DragFloat("##exd", &extrude_dist_, 0.05f, -100.f, 100.f, "%.2f m");
  ImGui::SameLine();
  if (ImGui::Button("Extrude face")) extrude_request_ = int(f);
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("A new brush pulled out of this face by the distance on the left");
}

}  // namespace ignis::editor
