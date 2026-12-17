// BSP visibility in the editor (brush/bsp.h, docs/BRUSHES.md#visibility-bsp-portals-pvs): the tree is rebuilt whenever the brushes change while
// culling or the portal view is on; View > BSP visibility switches both and shows what the tree looks like.
#include <imgui.h>

#include "brush_view.h"
#include "editor_ui.h"

namespace ignis::editor {

void EditorUi::set_pvs(bool cull, bool show) {
  pvs_cull_ = cull;
  pvs_show_ = show;
}

OcclusionCuller* EditorUi::occlusion_culler() {
  return pvs_cull_ && pvs_.tree() && !pvs_.tree()->empty() ? &pvs_ : nullptr;
}

void EditorUi::update_pvs(bool brushes_changed) {
  if (!pvs_cull_ && !pvs_show_) return;
  if (pvs_built_ && !brushes_changed && !pvs_dirty_) return;
  const uint64_t sig = brush::brushes_signature(doc_.world);
  if (pvs_built_ && sig == pvs_sig_ && !pvs_dirty_) return;
  auto tree = std::make_shared<brush::BspTree>();
  if (brush::build_world_bsp(doc_.world, tree.get())) pvs_.set_tree(tree);
  else pvs_.set_tree(nullptr);
  pvs_sig_ = sig;
  pvs_built_ = true;
  pvs_dirty_ = false;
  ++pvs_builds_;
}

void EditorUi::pvs_menu() {
  if (!ImGui::BeginMenu("BSP visibility")) return;
  ImGui::MenuItem("Cull with the PVS", nullptr, &pvs_cull_);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Skip what no portal lets the camera see (brush levels). Same result as in the game; a leaking area sees all of itself.");
  ImGui::MenuItem("Show portals", nullptr, &pvs_show_);
  if (ImGui::MenuItem("Rebuild now")) { pvs_dirty_ = true; if (!pvs_cull_ && !pvs_show_) pvs_show_ = true; }
  ImGui::Separator();
  const auto& t = pvs_.tree();
  if (!t || t->empty()) {
    ImGui::TextDisabled(pvs_built_ ? "No brush faces to build from." : "Not built (turn on culling or portals).");
  } else {
    const brush::BspStats& s = t->stats();
    ImGui::Text("%u leaves (%u empty), %u portals", s.leaves, s.empty_leaves, s.portals);
    ImGui::Text("%u areas, %u open to the outside", s.areas, s.leaked_areas);
    ImGui::Text("Built in %.1f ms (tree %.1f, PVS %.1f)", s.tree_ms + s.vis_ms, s.tree_ms, s.vis_ms);
    ImGui::Text("Each leaf sees %.1f leaves on average", s.average_visible);
    const int32_t cl = pvs_.camera_leaf();
    if (cl >= 0) ImGui::Text("Camera leaf %d sees %u; %u of %u draws culled", cl, t->visible_count(uint32_t(cl)), pvs_.stats().culled, pvs_.stats().tested);
    else ImGui::TextDisabled("Camera outside the tree or in solid space: nothing culled.");
  }
  ImGui::EndMenu();
}

void EditorUi::pvs_overlays(const brushview::Proj& pj, ImDrawList* dl) {
  if (!pvs_show_) return;
  const auto& t = pvs_.tree();
  if (!t || t->empty()) return;
  const ViewSpec v = view();
  const int32_t cam = t->leaf_at(v.position);
  const bool cam_ok = cam >= 0 && !t->leaves()[size_t(cam)].solid;
  for (const brush::BspPortal& p : t->portals()) {
    ImU32 col;
    float th = 1.f;
    if (!cam_ok) col = IM_COL32(150, 160, 190, 110);
    else if (p.leaf[0] == uint32_t(cam) || p.leaf[1] == uint32_t(cam)) { col = IM_COL32(255, 210, 60, 230); th = 2.f; }
    else if (t->leaf_sees(uint32_t(cam), p.leaf[0]) && t->leaf_sees(uint32_t(cam), p.leaf[1])) col = IM_COL32(90, 220, 120, 170);
    else col = IM_COL32(220, 80, 80, 90);
    const size_t n = p.winding.size();
    for (size_t i = 0; i < n; ++i) {
      const brush::Vec3d a = p.winding[i], b = p.winding[(i + 1) % n];
      const float fa[3] = {float(a.x), float(a.y), float(a.z)}, fb[3] = {float(b.x), float(b.y), float(b.z)};
      pj.line(dl, fa, fb, col, th);
    }
  }
}

}  // namespace ignis::editor
