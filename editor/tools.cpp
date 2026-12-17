// Viewport tools (docs/EDITOR.md#tools): the strip on the left of the window and what each tool does in the viewport. Select / Move / Rotate /
// Scale pick and transform (the gizmo shows for the last three), Box select drags a rectangle, Measure drags a distance between surface points,
// Sculpt / Paint / Foliage drive the terrain and scatter brushes (terrain_panel.cpp) with a brush bar along the top of the viewport, Place puts a
// primitive or the selected prefab where you click, and the Eyedropper takes the material of what you click.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include "editor_icons.h"
#include "editor_ui.h"
#include "terrain/scatter.h"
#include "terrain/terrain.h"
#include "terrain/voxel.h"
#include "theme.h"

namespace ignis::editor {
namespace fs = std::filesystem;

namespace {
struct ToolInfo {
  const char* id;
  const char* icon;
  const char* name;
  const char* action;   // editor_actions() id, for the chord in the tooltip
  const char* hint;
};
constexpr ToolInfo kTools[] = {
    {"select", ICON_MOUSE_POINTER_2, "Select", "tool.select", "Click to select, Ctrl+click to add; no gizmo"},
    {"move", ICON_MOVE, "Move", "tool.translate", "Move the selection with the gizmo"},
    {"rotate", ICON_ROTATE_3D, "Rotate", "tool.rotate", "Rotate the selection with the gizmo"},
    {"scale", ICON_SCALE_3D, "Scale", "tool.scale", "Scale the selection with the gizmo"},
    {"box_select", ICON_SQUARE_DASHED_MOUSE_POINTER, "Box select", "tool.box_select", "Drag a rectangle to select what is inside; Ctrl adds"},
    {"measure", ICON_RULER, "Measure", "tool.measure", "Drag between two surface points to measure the distance; Esc clears"},
    {"sculpt", ICON_MOUNTAIN, "Sculpt terrain", "tool.sculpt", "Raise, lower, smooth or flatten the terrain; Shift inverts"},
    {"paint", ICON_PAINTBRUSH, "Paint terrain", "tool.paint", "Paint a terrain material layer"},
    {"foliage", ICON_TREES, "Foliage", "tool.foliage", "Paint where a scatter grows; Shift erases"},
    {"place", ICON_MAP_PIN_PLUS, "Place", "tool.place", "Click a surface to put the chosen object there"},
    {"eyedropper", ICON_PIPETTE, "Eyedropper", "tool.eyedropper", "Click an object to give its material to the selection (nothing selected: open it in Materials)"},
    {"brush", ICON_HAMMER, "Brush", "tool.brush", "Drag on a surface to draw a brush; click a brush to pick it and a face; drag the face handles to resize"},
};
static_assert(sizeof(kTools) / sizeof(kTools[0]) == size_t(EditorUi::Tool::Count));

constexpr const char* kPlaceNames[] = {"Empty", "Cube", "Sphere", "Plane", "Camera", "Directional Light", "Point Light", "Spot Light"};
constexpr const char* kPlaceIcons[] = {ICON_MOVE_3D, ICON_BOX, ICON_GLOBE, ICON_SQUARE, ICON_VIDEO, ICON_SUN, ICON_LIGHTBULB, ICON_LIGHTBULB};

bool project(const Mat4& vp, const float p[3], ImVec2 origin, ImVec2 size, ImVec2* out) {
  float c[4];
  for (int r = 0; r < 4; ++r) c[r] = vp.at(r, 0) * p[0] + vp.at(r, 1) * p[1] + vp.at(r, 2) * p[2] + vp.at(r, 3);
  if (c[3] <= 1e-6f) return false;
  *out = ImVec2(origin.x + (c[0] / c[3] * 0.5f + 0.5f) * size.x, origin.y + (1.f - (c[1] / c[3] * 0.5f + 0.5f)) * size.y);
  return true;
}
}  // namespace

const char* EditorUi::tool_id(Tool t) { return t < Tool::Count ? kTools[size_t(t)].id : "?"; }

bool EditorUi::set_tool(const std::string& name) {
  for (size_t i = 0; i < size_t(Tool::Count); ++i)
    if (name == kTools[i].id) { set_tool(Tool(i)); return true; }
  return false;
}

void EditorUi::set_tool(Tool t) {
  if (t >= Tool::Count) return;
  tool_ = t;
  box_drag_ = measure_drag_ = false;
  if (t == Tool::Move) gizmo_op_ = 0;
  if (t == Tool::Rotate) gizmo_op_ = 1;
  if (t == Tool::Scale) gizmo_op_ = 2;
  if (!brush_tool()) { sculpt_ = false; return; }
  // a brush: work on the selection if it fits, else on the scene's first terrain / scatter
  const bool want_scatter = t == Tool::Foliage;
  const bool fits = want_scatter ? selected_scatter().valid() : (selected_terrain().valid() || (t == Tool::Sculpt && selected_voxel().valid()));
  if (!fits) {
    Entity found{};
    if (want_scatter) doc_.world.each<terrain::Scatter>([&](Entity e, terrain::Scatter&) { if (!found.valid() && doc_.uid_of(e)) found = e; });
    else doc_.world.each<terrain::Terrain>([&](Entity e, terrain::Terrain&) { if (!found.valid() && doc_.uid_of(e)) found = e; });
    if (!found.valid() && t == Tool::Sculpt) doc_.world.each<terrain::VoxelTerrain>([&](Entity e, terrain::VoxelTerrain&) { if (!found.valid() && doc_.uid_of(e)) found = e; });
    if (found.valid()) doc_.select(doc_.uid_of(found));
  }
  if (t == Tool::Paint) brush_.mode = terrain::BrushMode::Paint;
  else if (t == Tool::Sculpt && brush_.mode == terrain::BrushMode::Paint) brush_.mode = terrain::BrushMode::Raise;
  sculpt_ = true;
}

// The Terrain panel's own switches (sculpt / paint / edit mode) and brush modes move the strip along.
void EditorUi::tool_sync() {
  if (sculpt_ && !brush_tool()) tool_ = selected_scatter().valid() ? Tool::Foliage : brush_.mode == terrain::BrushMode::Paint ? Tool::Paint : Tool::Sculpt;
  else if (!sculpt_ && brush_tool()) tool_ = gizmo_op_ == 1 ? Tool::Rotate : gizmo_op_ == 2 ? Tool::Scale : Tool::Move;
  if (tool_ == Tool::Paint && brush_.mode != terrain::BrushMode::Paint) tool_ = Tool::Sculpt;
  else if (tool_ == Tool::Sculpt && brush_.mode == terrain::BrushMode::Paint) tool_ = Tool::Paint;
}

void EditorUi::tool_strip() {
  tool_sync();
  ImGuiViewport* vp = ImGui::GetMainViewport();
  const ImGuiStyle& st = ImGui::GetStyle();
  const float fh = ImGui::GetFrameHeight();
  const float pad = std::round(st.ItemSpacing.x * 0.75f);
  const float w = std::round(fh * 1.15f + pad * 2.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad * 1.5f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, std::round(st.ItemSpacing.y * 0.6f)));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, theme::panel_bg());
  const bool open = ImGui::BeginViewportSideBar("##ToolStrip", vp, ImGuiDir_Left, w,
                                                ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse |
                                                    ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoDocking);
  ImGui::PopStyleColor();
  if (open) {
    const ImVec2 sq(fh * 1.15f, fh * 1.15f);
    auto group_sep = [&] {
      const ImVec2 c = ImGui::GetCursorScreenPos();
      ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x + sq.x * 0.2f, c.y + 2.f), ImVec2(c.x + sq.x * 0.8f, c.y + 2.f), theme::border());
      ImGui::Dummy(ImVec2(sq.x, 5.f));
    };
    auto button = [&](size_t i) {
      const ToolInfo& ti = kTools[i];
      const std::string ch = chord(ti.action);
      const std::string tip = std::string(ti.name) + (ch.empty() ? "" : "  (" + ch + ")") + "\n" + ti.hint;
      ImGui::PushID(ti.id);
      if (theme::icon_button(ti.icon, tip.c_str(), tool_ == Tool(i), sq)) set_tool(tool_ == Tool(i) && brush_tool() ? Tool::Move : Tool(i));
      ImGui::PopID();
    };
    for (size_t i = 0; i <= size_t(Tool::Scale); ++i) button(i);
    group_sep();
    button(size_t(Tool::BoxSelect));
    button(size_t(Tool::Measure));
    group_sep();
    button(size_t(Tool::Sculpt));
    button(size_t(Tool::Paint));
    button(size_t(Tool::Foliage));
    group_sep();
    button(size_t(Tool::Place));
    button(size_t(Tool::Eyedropper));
    group_sep();
    button(size_t(Tool::Brush));
    // snaps and gizmo space at the bottom
    const float bottom_h = sq.y * 2.f + ImGui::GetStyle().ItemSpacing.y * 2.f + 5.f;
    const float y = ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - st.WindowPadding.y - bottom_h;
    if (y > ImGui::GetCursorScreenPos().y) ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, y));
    group_sep();
    if (theme::icon_button(ICON_MAGNET, settings_.snap ? "Snapping on (hold Ctrl to invert)" : "Snapping off (hold Ctrl to invert)", settings_.snap, sq)) {
      settings_.snap = !settings_.snap;
      settings_dirty_ = true;
    }
    const bool local = gizmo_local_ || gizmo_op_ == 2;
    if (theme::icon_button(local ? ICON_BOX : ICON_GLOBE, local ? "Local space (X switches)" : "World space (X switches)", false, sq) && gizmo_op_ != 2)
      gizmo_local_ = !gizmo_local_;
  }
  ImGui::End();
  ImGui::PopStyleVar(3);
}

bool EditorUi::surface_hit(const ViewSpec& v, ImVec2 mouse, float out[3], uint64_t* uid, bool skip_locked) {
  Ray ray;
  if (!ray_from_viewport(v.view, v.proj, (mouse.x - vp_origin_.x) / vp_size_.x, (mouse.y - vp_origin_.y) / vp_size_.y, &ray)) return false;
  PickHit hit = pick(doc_, ray, [&](uint64_t u) { return hidden(u) || (skip_locked && locked(u)); });
  float t = hit.uid ? hit.distance : 1e30f;
  uint64_t u = hit.uid;
  terrain::TerrainHit th;
  if (terrain_.raycast(doc_.world, ray.origin, ray.dir, std::min(t, 1e6f), &th) && th.t < t) { t = th.t; u = doc_.uid_of(th.terrain); }
  if (t >= 1e30f) {   // nothing: the ground plane
    if (ray.dir[1] > -1e-4f) return false;
    t = -ray.origin[1] / ray.dir[1];
    if (t < 0.f) return false;
    u = 0;
  }
  for (int i = 0; i < 3; ++i) out[i] = ray.origin[i] + ray.dir[i] * t;
  if (uid) *uid = u;
  return true;
}

void EditorUi::tool_viewport(ImDrawList* dl, const ViewSpec& v) {
  ImGuiIO& io = ImGui::GetIO();
  const Mat4 vpm = v.proj * v.view;
  const bool free_click = vp_hovered_ && !looking_ && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing() && !doc_.locked();
  char buf[160];

  // ---- box select ----
  if (tool_ == Tool::BoxSelect) {
    if (!box_drag_ && free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) { box_drag_ = true; box_a_ = io.MousePos; }
    if (box_drag_) {
      const ImVec2 b = io.MousePos;
      const ImVec2 lo(std::min(box_a_.x, b.x), std::min(box_a_.y, b.y)), hi(std::max(box_a_.x, b.x), std::max(box_a_.y, b.y));
      const bool big = hi.x - lo.x >= 4.f || hi.y - lo.y >= 4.f;
      if (big) {
        dl->AddRectFilled(lo, hi, theme::accent(0.12f));
        dl->AddRect(lo, hi, theme::accent(0.9f), 0.f, 0, 1.f);
      }
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        box_drag_ = false;
        if (big) {   // a click (no drag) falls through to the ordinary picking
          std::vector<uint64_t> picked;
          doc_.world.each<WorldMatrix>([&](Entity e, WorldMatrix&) {
            const uint64_t u = doc_.uid_of(e);
            if (!u || hidden(u) || locked(u)) return;
            float blo[3], bhi[3];
            if (!entity_bounds(u, blo, bhi)) return;
            const float c[3] = {(blo[0] + bhi[0]) * 0.5f, (blo[1] + bhi[1]) * 0.5f, (blo[2] + bhi[2]) * 0.5f};
            float cc[4];
            for (int r = 0; r < 4; ++r) cc[r] = vpm.at(r, 0) * c[0] + vpm.at(r, 1) * c[1] + vpm.at(r, 2) * c[2] + vpm.at(r, 3);
            if (cc[3] <= 1e-6f) return;   // behind the camera
            ImVec2 s;
            if (project(vpm, c, vp_origin_, vp_size_, &s) && s.x >= lo.x && s.x <= hi.x && s.y >= lo.y && s.y <= hi.y) picked.push_back(u);
          });
          // only the top-most picked ancestor of each picked group: selecting a parent covers its children
          std::vector<uint64_t> roots;
          for (uint64_t u : picked) {
            bool covered = false;
            for (uint64_t p = doc_.parent_of(u); p && !covered; p = doc_.parent_of(p)) covered = std::find(picked.begin(), picked.end(), p) != picked.end();
            if (!covered) roots.push_back(u);
          }
          if (io.KeyCtrl) {
            for (uint64_t u : roots)
              if (!doc_.is_selected(u)) doc_.select(u, true);
          } else {
            doc_.select_only(roots);
          }
          std::snprintf(buf, sizeof buf, "box-select: %zu selected", doc_.selection().size());
          tool_report_ = buf;
        }
      }
    }
  } else {
    box_drag_ = false;
  }

  // ---- measure ----
  if (tool_ == Tool::Measure) {
    float p[3];
    if (!measure_drag_ && free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && surface_hit(v, io.MousePos, p, nullptr, false)) {
      std::copy(p, p + 3, measure_a_);
      std::copy(p, p + 3, measure_b_);
      measure_drag_ = measure_has_ = true;
    }
    if (measure_drag_) {
      if (surface_hit(v, io.MousePos, p, nullptr, false)) std::copy(p, p + 3, measure_b_);
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        measure_drag_ = false;
        const float d = std::sqrt((measure_b_[0] - measure_a_[0]) * (measure_b_[0] - measure_a_[0]) + (measure_b_[1] - measure_a_[1]) * (measure_b_[1] - measure_a_[1]) +
                                  (measure_b_[2] - measure_a_[2]) * (measure_b_[2] - measure_a_[2]));
        std::snprintf(buf, sizeof buf, "measure: %.2f m", d);
        tool_report_ = buf;
      }
    }
  }
  if (measure_has_ && (tool_ == Tool::Measure || measure_drag_)) {
    ImVec2 a, b;
    if (project(vpm, measure_a_, vp_origin_, vp_size_, &a) && project(vpm, measure_b_, vp_origin_, vp_size_, &b)) {
      const float dx = measure_b_[0] - measure_a_[0], dy = measure_b_[1] - measure_a_[1], dz = measure_b_[2] - measure_a_[2];
      const float d = std::sqrt(dx * dx + dy * dy + dz * dz), flat = std::sqrt(dx * dx + dz * dz);
      const ImU32 c = theme::col(1.f, 0.85f, 0.25f);
      dl->AddLine(a, b, theme::col(0, 0, 0, 0.6f), 4.f);
      dl->AddLine(a, b, c, 2.f);
      dl->AddCircleFilled(a, 4.f, c);
      dl->AddCircleFilled(b, 4.f, c);
      std::snprintf(buf, sizeof buf, "%.2f m   (horizontal %.2f, height %+.2f)", d, flat, dy);
      const ImVec2 ts = ImGui::CalcTextSize(buf);
      const ImVec2 m((a.x + b.x) * 0.5f - ts.x * 0.5f, (a.y + b.y) * 0.5f - ts.y - 10.f);
      dl->AddRectFilled(ImVec2(m.x - 6, m.y - 3), ImVec2(m.x + ts.x + 6, m.y + ts.y + 3), theme::col(0.07f, 0.08f, 0.1f, 0.9f), 4.f);
      dl->AddText(m, theme::text(), buf);
    }
  }

  // ---- place ----
  if (tool_ == Tool::Place) {
    float p[3];
    const bool hit = vp_hovered_ && !looking_ && surface_hit(v, io.MousePos, p, nullptr, false);
    if (hit) {   // a marker where it would go
      ImVec2 s;
      if (project(vpm, p, vp_origin_, vp_size_, &s)) {
        dl->AddCircle(s, 9.f, theme::accent(), 24, 2.f);
        dl->AddLine(ImVec2(s.x - 14, s.y), ImVec2(s.x + 14, s.y), theme::accent(0.7f));
        dl->AddLine(ImVec2(s.x, s.y - 14), ImVec2(s.x, s.y + 14), theme::accent(0.7f));
      }
    }
    if (hit && free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      std::copy(p, p + 3, place_pos_);
      place_at_ = true;
      uint64_t u = 0;
      const std::string ext = fs::path(files_selected_).extension().string();
      if (place_kind_ < 0 && ext == ".prefab") {
        u = instantiate_prefab(files_selected_);
      } else {
        const int k = std::clamp(place_kind_, 0, 7);
        create_primitive(kPlaceNames[k], k);
        u = doc_.primary();
      }
      place_at_ = false;
      std::snprintf(buf, sizeof buf, "place: %s at %.2f %.2f %.2f", u ? doc_.name_of(u).c_str() : "(failed)", p[0], p[1], p[2]);
      tool_report_ = buf;
    }
  }

  if (tool_ == Tool::Brush) brush_tool_viewport(dl, v);
  else { brush_press_ = brush_drawing_ = false; }

  // ---- eyedropper ----
  if (tool_ == Tool::Eyedropper) {
    if (vp_hovered_ && !looking_) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    float p[3];
    uint64_t src = 0;
    if (free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && surface_hit(v, io.MousePos, p, &src, false) && src) {
      const Entity se = doc_.find(src);
      const MeshRenderer* mr = se.valid() ? doc_.world.get<MeshRenderer>(se) : nullptr;
      uint32_t mat = kNoAsset;
      if (mr) {
        mat = mr->material;
        if (mat == kNoAsset && mr->mesh < doc_.assets.meshes.size() && !doc_.assets.meshes[mr->mesh].submeshes.empty())
          mat = doc_.assets.meshes[mr->mesh].submeshes[0].material;
      }
      if (mat == kNoAsset || mat >= doc_.assets.materials.size()) {
        tool_report_ = "eyedropper: " + doc_.name_of(src) + " has no material";
        log(tool_report_);
      } else {
        size_t applied = 0;
        std::vector<uint64_t> targets;
        for (uint64_t u : doc_.selection())
          if (u != src) targets.push_back(u);
        if (!targets.empty()) {
          doc_.begin_edit("Apply material");
          for (uint64_t u : targets) {
            const Entity e = doc_.find(u);
            const MeshRenderer* t = e.valid() ? doc_.world.get<MeshRenderer>(e) : nullptr;
            if (!t) continue;
            MeshRenderer nm = *t;
            nm.material = mat;
            if (doc_.set_component(u, doc_.core.mesh_renderer, &nm)) ++applied;
          }
          doc_.end_edit();
        } else {
          material_sel_ = mat;
          focus_panel("Materials");
        }
        std::snprintf(buf, sizeof buf, "eyedropper: material %u from %s, applied to %zu", mat, doc_.name_of(src).c_str(), applied);
        tool_report_ = buf;
        log(tool_report_);
      }
    }
  }
}

// Along the top of the viewport, under the header chips: the brush settings while a brush tool is on, the object to place for Place.
void EditorUi::brush_bar(ImVec2 origin, ImVec2 avail) {
  brush_bar_min_ = brush_bar_max_ = ImVec2(0, 0);
  if (!brush_tool() && tool_ != Tool::Place && tool_ != Tool::Brush) return;
  const ImGuiStyle& st = ImGui::GetStyle();
  const float fh = ImGui::GetFrameHeight();
  const float y = std::max(origin.y, vp_header_max_.y) + 6.f;
  const float w = std::min(avail.x - 16.f, fh * (tool_ == Tool::Brush ? 34.f : 26.f));
  const ImVec2 p0(std::round(origin.x + (avail.x - w) * 0.5f), y);
  ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(st.ItemSpacing.x, 4.f));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, theme::col(0.07f, 0.08f, 0.1f, 0.88f));
  const bool vis = ImGui::BeginChild("##brushbar", ImVec2(w, fh + 8.f), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoScrollbar);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  if (vis) {
    const float sw = fh * 4.2f;
    auto label = [&](const char* t) { ImGui::AlignTextToFramePadding(); ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%s", t); ImGui::SameLine(); };
    if (tool_ == Tool::Brush) {
      brush_tool_bar();
    } else if (tool_ == Tool::Place) {
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(ICON_MAP_PIN_PLUS "  Place");
      ImGui::SameLine();
      const bool prefab = fs::path(files_selected_).extension() == ".prefab";
      const std::string cur = place_kind_ < 0 ? (prefab ? fs::path(files_selected_).stem().string() + " (prefab)" : "(select a prefab in Assets)")
                                              : std::string(kPlaceIcons[std::clamp(place_kind_, 0, 7)]) + "  " + kPlaceNames[std::clamp(place_kind_, 0, 7)];
      ImGui::SetNextItemWidth(fh * 9.f);
      if (ImGui::BeginCombo("##what", cur.c_str())) {
        for (int k = 0; k < 8; ++k)
          if (ImGui::Selectable((std::string(kPlaceIcons[k]) + "  " + kPlaceNames[k]).c_str(), place_kind_ == k)) place_kind_ = k;
        ImGui::Separator();
        if (ImGui::Selectable(ICON_PUZZLE "  Selected prefab (Assets)", place_kind_ < 0)) place_kind_ = -1;
        ImGui::EndCombo();
      }
      ImGui::SameLine();
      label("Click a surface to place it");
    } else {
      const Entity te = selected_terrain(), se = selected_scatter(), ve = selected_voxel();
      const bool ok = tool_ == Tool::Foliage ? se.valid() : (te.valid() || (tool_ == Tool::Sculpt && ve.valid()));
      ImGui::AlignTextToFramePadding();
      ImGui::TextUnformatted(kTools[size_t(tool_)].icon);
      ImGui::SameLine();
      if (!ok) {
        label(tool_ == Tool::Foliage ? "No scatter in the scene: Create > Terrain > Scatter" : "No terrain in the scene: Create > Terrain");
      } else {
        if (tool_ == Tool::Sculpt && !ve.valid()) {
          static const char* kModes[] = {"Raise", "Lower", "Smooth", "Flatten"};
          for (int i = 0; i < 4; ++i) {
            if (i) ImGui::SameLine(0, 2.f);
            const bool on = int(brush_.mode) == i;
            if (on) ImGui::PushStyleColor(ImGuiCol_Button, theme::accent(0.45f));
            if (ImGui::Button(kModes[i])) brush_.mode = terrain::BrushMode(i);
            if (on) ImGui::PopStyleColor();
          }
          ImGui::SameLine();
        } else if (tool_ == Tool::Paint) {
          label("Layer");
          int layer = int(brush_.layer);
          ImGui::SetNextItemWidth(fh * 2.6f);
          if (ImGui::SliderInt("##layer", &layer, 0, 3)) brush_.layer = uint32_t(layer);
          ImGui::SameLine();
        }
        label("Radius");
        ImGui::SetNextItemWidth(sw);
        if (tool_ == Tool::Sculpt && ve.valid()) {   // voxel volumes dig / place a sphere of cells: only its radius
          ImGui::SliderFloat("##radius", &voxel_radius_, 0.5f, 20.f, "%.1f m");
          ImGui::SameLine();
          label("Left digs, Shift places");
          ImGui::EndChild();
          brush_bar_min_ = p0;
          brush_bar_max_ = ImVec2(p0.x + w, p0.y + fh + 8.f);
          return;
        }
        ImGui::SliderFloat("##radius", &brush_.radius, 0.5f, 200.f, "%.1f m", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine();
        label("Strength");
        ImGui::SetNextItemWidth(sw);
        ImGui::SliderFloat("##strength", &brush_.strength, 0.01f, 20.f, "%.2f", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine();
        label("Falloff");
        ImGui::SetNextItemWidth(sw);
        float soft = 1.f - brush_.hardness;
        if (ImGui::SliderFloat("##falloff", &soft, 0.f, 1.f, "%.2f")) brush_.hardness = 1.f - soft;
      }
    }
  }
  ImGui::EndChild();
  brush_bar_min_ = p0;
  brush_bar_max_ = ImVec2(p0.x + w, p0.y + fh + 8.f);
}

}  // namespace ignis::editor
