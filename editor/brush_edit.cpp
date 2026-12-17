// Brush editing beyond whole faces (docs/BRUSHES.md#editing-corners-edges-and-cuts): the Brush tool's Vertices, Edges and Clip modes, extruding a face into
// a new brush, and turning brushes into a static mesh. The geometry is in brush/brush.h (move_vertices, extrude_face, clip_brush) and
// brush/brush_scene.h (bake_brushes); this file is the editor side: handles, drags, previews and undo steps.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include <imgui.h>
#include <ImGuizmo.h>

#include "asset/gltf_write.h"
#include "brush/brush_scene.h"
#include "brush_view.h"
#include "editor_icons.h"
#include "editor_ui.h"
#include "theme.h"

namespace ignis::editor {
using brush::Brush;
using namespace brushview;

namespace {

// A world direction in the local space of `inv` (the inverse of a world matrix): no translation.
void dir_to_local(const Mat4& inv, const float w[3], float l[3]) {
  for (int r = 0; r < 3; ++r) l[r] = inv.m[r] * w[0] + inv.m[4 + r] * w[1] + inv.m[8 + r] * w[2];
}

// A new brush entity next to `like` (same parent, local transform and name); its uid. Part of the open edit.
uint64_t sibling_brush(Document& doc, uint64_t like, const Brush& b) {
  const Entity e = doc.find(like);
  Transform t;
  if (const Transform* lt = e.valid() ? doc.world.get<Transform>(e) : nullptr) t = *lt;
  const uint64_t u = doc.create_entity(doc.name_of(like), doc.parent_of(like), &t);
  if (!u) return 0;
  doc.add_component(u, doc.brush.brush);
  doc.set_component(u, doc.brush.brush, &b);
  recentre_brush(doc, u);
  return u;
}

std::string file_safe(std::string s) {
  for (char& c : s)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')) c = '_';
  return s.empty() ? std::string("brushes") : s;
}

constexpr float kHandlePx = 7.f;

}  // namespace

namespace brushview {
void recentre_brush(Document& doc, uint64_t uid) {
  const Entity e = doc.find(uid);
  const Brush* b = e.valid() ? doc.world.get<Brush>(e) : nullptr;
  const Transform* t = e.valid() ? doc.world.get<Transform>(e) : nullptr;
  float mn[3], mx[3];
  if (!b || !t || !brush::brush_bounds(*b, mn, mx)) return;
  const float c[3] = {0.5f * (mn[0] + mx[0]), 0.5f * (mn[1] + mx[1]), 0.5f * (mn[2] + mx[2])};
  if (std::fabs(c[0]) + std::fabs(c[1]) + std::fabs(c[2]) < 1e-6f) return;
  Brush nb = *b;
  const float back[3] = {-c[0], -c[1], -c[2]};
  brush::translate_brush(nb, back);
  Transform nt = *t;
  xform(compose(*t), c, nt.position);
  doc.set_component(uid, doc.core.transform, &nt);
  doc.set_component(uid, doc.brush.brush, &nb);
}

}  // namespace brushview

void EditorUi::set_brush_mode(BrushMode m) {
  if (m == brush_mode_) return;
  if (doc_.in_edit() && (face_drag_ >= 0 || vert_drag_ >= 0)) doc_.end_edit();
  brush_mode_ = m;
  vert_sel_.clear();
  vert_drag_ = vert_hover_ = -1;
  face_drag_ = -1;
  clip_has_ = clip_dragging_ = false;
  brush_press_ = brush_drawing_ = false;
}

bool EditorUi::brush_move_vertices(uint64_t uid, const std::vector<uint32_t>& corners, const float world_delta[3]) {
  if (doc_.locked() || corners.empty()) return false;
  const Entity e = doc_.find(uid);
  const Brush* b = e.valid() ? doc_.world.get<Brush>(e) : nullptr;
  const WorldMatrix* wm = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
  Mat4 inv;
  if (!b || !wm || !invert(wm->m, &inv)) return false;
  float ld[3];
  dir_to_local(inv, world_delta, ld);
  Brush t = *b;
  if (!brush::move_vertices(t, corners, ld)) return false;
  const bool own = !doc_.in_edit();
  if (own) doc_.begin_edit("Move brush corners");
  doc_.set_component(uid, doc_.brush.brush, &t);
  if (own) doc_.end_edit();
  return true;
}

uint64_t EditorUi::brush_extrude(uint64_t uid, int face, float distance) {
  if (doc_.locked() || face < 0) return 0;
  const Entity e = doc_.find(uid);
  const Brush* b = e.valid() ? doc_.world.get<Brush>(e) : nullptr;
  Brush out;
  if (!b || !brush::extrude_face(*b, uint32_t(face), distance, &out)) return 0;
  const bool own = !doc_.in_edit();
  if (own) doc_.begin_edit("Extrude brush face");
  const uint64_t u = sibling_brush(doc_, uid, out);
  if (own) doc_.end_edit();
  return u;
}

int EditorUi::brush_clip(uint64_t uid, const float nw[3], float dw, int keep) {
  if (doc_.locked()) return 0;
  const Entity e = doc_.find(uid);
  const Brush* b = e.valid() ? doc_.world.get<Brush>(e) : nullptr;
  const WorldMatrix* wm = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
  if (!b || !wm) return 0;
  // n_w . (M p + t) = d_w  =>  (M^T n_w) . p = d_w - n_w . t
  float nl[3];
  for (int c = 0; c < 3; ++c) nl[c] = wm->m.m[c * 4] * nw[0] + wm->m.m[c * 4 + 1] * nw[1] + wm->m.m[c * 4 + 2] * nw[2];
  const float dl = dw - (nw[0] * wm->m.m[12] + nw[1] * wm->m.m[13] + nw[2] * wm->m.m[14]);
  Brush back, front;
  if (brush::clip_brush(*b, nl, dl, &back, &front) != 3) return 0;
  doc_.begin_edit("Clip brush");
  int left = 1;
  if (keep == 2) doc_.set_component(uid, doc_.brush.brush, &front);
  else doc_.set_component(uid, doc_.brush.brush, &back);
  if (keep == 0 && sibling_brush(doc_, uid, front)) left = 2;
  doc_.end_edit();
  return left;
}

uint64_t EditorUi::convert_brushes_to_mesh(const std::vector<uint64_t>& uids, std::string* error) {
  auto fail = [&](const std::string& m) { if (error) *error = m; return uint64_t(0); };
  if (doc_.locked()) return fail("stop the simulation first");
  std::vector<Entity> ents;
  std::vector<uint64_t> brush_uids;
  float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
  for (uint64_t u : uids) {
    const Entity e = doc_.find(u);
    const Brush* b = e.valid() ? doc_.world.get<Brush>(e) : nullptr;
    const WorldMatrix* wm = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
    float lo[3], hi[3];
    if (!b || !wm || !brush::brush_bounds(*b, lo, hi)) continue;
    ents.push_back(e);
    brush_uids.push_back(u);
    for (int k = 0; k < 8; ++k) {
      const float p[3] = {(k & 1) ? hi[0] : lo[0], (k & 2) ? hi[1] : lo[1], (k & 4) ? hi[2] : lo[2]};
      float w[3];
      xform(wm->m, p, w);
      for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], w[a]); mx[a] = std::max(mx[a], w[a]); }
    }
  }
  if (ents.empty()) return fail("select one or more brushes to convert");
  if (doc_.project_path().empty()) return fail("save the project first: the mesh is written to a meshes folder next to it");
  // the mesh's origin: the middle of the brushes' footprint, at their lowest point
  const float c[3] = {0.5f * (mn[0] + mx[0]), mn[1], 0.5f * (mn[2] + mx[2])};
  Mat4 to_mesh;
  to_mesh.m[12] = -c[0]; to_mesh.m[13] = -c[1]; to_mesh.m[14] = -c[2];
  const MeshData md = brush::bake_brushes(doc_.world, ents, to_mesh, uint32_t(doc_.assets.materials.size()), brushes_.default_material());
  if (md.indices.empty()) return fail("the brushes show no faces (all hidden or cut away)");
  const std::string name = brush_uids.size() == 1 ? doc_.name_of(brush_uids[0]) : std::string("Brushes");
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path dir = fs::absolute(fs::path(doc_.project_path())).parent_path() / "meshes";
  fs::create_directories(dir, ec);
  fs::path path = dir / (file_safe(name) + ".gltf");
  for (int k = 2; fs::exists(path, ec) && k < 10000; ++k) path = dir / (file_safe(name) + "_" + std::to_string(k) + ".gltf");
  std::string err;
  if (!gltf::write_mesh_gltf(path.string(), md, doc_.assets, name, &err)) return fail(err);
  // generated assets sit at the end of the lists: take them away so the import's indices are what a reload gives (as import_gltf does)
  scatter_.detach(doc_.world, doc_.assets);
  voxel_.detach(doc_.world, doc_.assets);
  water_.detach(doc_.world, doc_.assets);
  brushes_.detach(doc_.world, doc_.assets);
  terrain_.detach(doc_.world, doc_.assets);
  doc_.mesh_names.resize(doc_.assets.meshes.size());
  doc_.begin_edit("Convert brushes to mesh");
  const uint64_t root = doc_.import_gltf(path.string(), 0, &err);
  if (root) {
    const Entity re = doc_.find(root);
    Transform t;
    if (const Transform* rt = doc_.world.get<Transform>(re)) t = *rt;
    for (int a = 0; a < 3; ++a) t.position[a] = c[a];
    doc_.set_component(root, doc_.core.transform, &t);
    Name nm;
    std::snprintf(nm.text, sizeof nm.text, "%s", name.c_str());
    doc_.set_component(root, doc_.core.name, &nm);
    doc_.destroy(brush_uids);
  }
  doc_.end_edit();
  if (!root) return fail(err);
  doc_.select(root);
  log("converted " + std::to_string(brush_uids.size()) + " brush(es) to " + path.string());
  return root;
}

// ---- vertex and edge modes ----------------------------------------------------------------------------------------------------------------------

void EditorUi::brush_edit_viewport(ImDrawList* dl, const ViewSpec& v) {
  ImGuiIO& io = ImGui::GetIO();
  Proj pj;
  pj.vp = v.proj * v.view;
  pj.origin = vp_origin_;
  pj.size = vp_size_;
  const bool edges_mode = brush_mode_ == BrushMode::Edges;
  const bool free_click = vp_hovered_ && !looking_ && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing() && !doc_.locked();
  const float grid = io.KeyCtrl ? 0.f : brush_grid_;
  char buf[160];
  const uint64_t prim = doc_.primary();
  if (vert_uid_ != prim) { vert_uid_ = prim; vert_sel_.clear(); vert_drag_ = -1; }
  const Entity pe = prim ? doc_.find(prim) : Entity{};
  const Brush* pb = pe.valid() ? doc_.world.get<Brush>(pe) : nullptr;
  const WorldMatrix* pwm = pe.valid() ? doc_.world.get<WorldMatrix>(pe) : nullptr;
  const bool editable = pb && pwm && !locked(prim) && brush::brush_valid(*pb);

  // the corners (or edge midpoints) of the selected brush, in world space
  std::vector<brush::Vec3d> verts;
  std::vector<brush::BrushEdge> edges;
  std::vector<std::array<float, 3>> wv, handles;
  if (editable) {
    verts = brush::brush_vertices(*pb);
    edges = brush::brush_edges(*pb, verts);
    for (const brush::Vec3d& p : verts) {
      const float l[3] = {float(p.x), float(p.y), float(p.z)};
      std::array<float, 3> w;
      xform(pwm->m, l, w.data());
      wv.push_back(w);
    }
    if (edges_mode)
      for (const brush::BrushEdge& e : edges) handles.push_back({0.5f * (wv[e.a][0] + wv[e.b][0]), 0.5f * (wv[e.a][1] + wv[e.b][1]), 0.5f * (wv[e.a][2] + wv[e.b][2])});
    else handles = wv;
    vert_sel_.erase(std::remove_if(vert_sel_.begin(), vert_sel_.end(), [&](uint32_t i) { return i >= handles.size(); }), vert_sel_.end());
  }
  auto selected = [&](uint32_t i) { return std::find(vert_sel_.begin(), vert_sel_.end(), i) != vert_sel_.end(); };
  // outline and handles
  if (editable) {
    for (uint32_t i = 0; i < edges.size(); ++i) {
      const bool sel = edges_mode && selected(i);
      pj.line(dl, wv[edges[i].a].data(), wv[edges[i].b].data(), sel ? theme::accent() : theme::col(1.f, 1.f, 1.f, 0.85f), sel ? 2.5f : 1.5f);
    }
    if (vert_drag_ < 0) {
      vert_hover_ = -1;
      float best = kHandlePx * kHandlePx;
      for (uint32_t i = 0; i < handles.size() && vp_hovered_; ++i) {
        ImVec2 s;
        if (!pj.point(handles[i].data(), &s)) continue;
        const float dx = io.MousePos.x - s.x, dy = io.MousePos.y - s.y, d2 = dx * dx + dy * dy;
        if (d2 < best) { best = d2; vert_hover_ = int(i); }
      }
    }
    for (uint32_t i = 0; i < handles.size(); ++i) {
      ImVec2 s;
      if (!pj.point(handles[i].data(), &s)) continue;
      const bool sel = selected(i), hov = vert_hover_ == int(i);
      const float r = hov ? 6.f : sel ? 5.f : 4.f;
      const ImU32 fill = sel ? theme::accent() : hov ? theme::col(1.f, 0.85f, 0.5f) : theme::col(1.f, 1.f, 1.f, 0.95f);
      if (edges_mode) dl->AddRectFilled(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), fill, 1.5f);
      else dl->AddCircleFilled(s, r, fill);
      if (edges_mode) dl->AddRect(ImVec2(s.x - r, s.y - r), ImVec2(s.x + r, s.y + r), theme::col(0, 0, 0, 0.7f), 1.5f);
      else dl->AddCircle(s, r, theme::col(0, 0, 0, 0.7f));
    }
  }

  // dragging: the handle moves on the plane through it that faces the view (normal to the world axis nearest the view direction)
  if (vert_drag_ >= 0) {
    const Entity e = doc_.find(vert_uid_);
    const WorldMatrix* wm = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
    Mat4 inv;
    if (!e.valid() || !doc_.world.has<Brush>(e) || !wm || vert_drag_start_.size() != sizeof(Brush) || !invert(wm->m, &inv)) {
      if (doc_.in_edit()) doc_.end_edit();
      vert_drag_ = -1;
      return;
    }
    Ray ray;
    const int a = vert_axis_;
    if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - vp_origin_.x) / vp_size_.x, (io.MousePos.y - vp_origin_.y) / vp_size_.y, &ray) && std::fabs(ray.dir[a]) > 1e-5f) {
      const float t = (vert_drag_origin_[a] - ray.origin[a]) / ray.dir[a];
      if (t > 0.f) {
        float wd[3];
        for (int k = 0; k < 3; ++k) wd[k] = k == a ? 0.f : snap(ray.origin[k] + ray.dir[k] * t - vert_drag_origin_[k], grid);
        if (std::memcmp(wd, vert_drag_done_, sizeof wd) != 0) {
          Brush b;
          std::memcpy(&b, vert_drag_start_.data(), sizeof b);
          float ld[3];
          dir_to_local(inv, wd, ld);
          // corners of the brush as the drag began (vert_sel_ indexes it)
          const std::vector<brush::Vec3d> sv = brush::brush_vertices(b);
          std::vector<uint32_t> sel_corners;
          if (edges_mode) {
            const std::vector<brush::BrushEdge> se = brush::brush_edges(b, sv);
            for (uint32_t i : vert_sel_) if (i < se.size()) { sel_corners.push_back(se[i].a); sel_corners.push_back(se[i].b); }
          } else sel_corners = vert_sel_;
          const bool zero = wd[0] == 0.f && wd[1] == 0.f && wd[2] == 0.f;
          if (zero || brush::move_vertices(b, sel_corners, ld)) {
            if (!doc_.in_edit()) doc_.begin_edit(edges_mode ? "Move brush edges" : "Move brush corners");
            doc_.set_component(vert_uid_, doc_.brush.brush, &b);
            std::copy(wd, wd + 3, vert_drag_done_);
          }
        }
      }
    }
    std::snprintf(buf, sizeof buf, "(%+.2f, %+.2f, %+.2f) m", vert_drag_done_[0], vert_drag_done_[1], vert_drag_done_[2]);
    dl->AddText(ImVec2(io.MousePos.x + 14, io.MousePos.y - 18), theme::text(), buf);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (doc_.in_edit()) doc_.end_edit();
      // the brush was rebuilt, so its corners are numbered anew: find the moved handles again by where they are now
      Brush start;
      std::memcpy(&start, vert_drag_start_.data(), sizeof start);
      const std::vector<brush::Vec3d> sv = brush::brush_vertices(start);
      const std::vector<brush::BrushEdge> se = brush::brush_edges(start, sv);
      float ld[3];
      dir_to_local(inv, vert_drag_done_, ld);
      auto moved = [&](uint32_t corner, bool sel_corner) {
        brush::Vec3d p = sv[corner];
        if (sel_corner) { p.x += ld[0]; p.y += ld[1]; p.z += ld[2]; }
        return p;
      };
      const Brush* now = doc_.world.get<Brush>(e);
      const std::vector<brush::Vec3d> nv = now ? brush::brush_vertices(*now) : std::vector<brush::Vec3d>{};
      const std::vector<brush::BrushEdge> ne = now ? brush::brush_edges(*now, nv) : std::vector<brush::BrushEdge>{};
      auto find = [&](const brush::Vec3d& p) -> int {
        for (uint32_t i = 0; i < nv.size(); ++i)
          if (std::fabs(nv[i].x - p.x) + std::fabs(nv[i].y - p.y) + std::fabs(nv[i].z - p.z) < 1e-3) return int(i);
        return -1;
      };
      std::vector<uint32_t> next;
      if (!edges_mode) {
        for (uint32_t i : vert_sel_) if (i < sv.size()) { const int k = find(moved(i, true)); if (k >= 0) next.push_back(uint32_t(k)); }
      } else {
        for (uint32_t i : vert_sel_) {
          if (i >= se.size()) continue;
          const int ka = find(moved(se[i].a, true)), kb = find(moved(se[i].b, true));
          for (uint32_t j = 0; j < ne.size(); ++j)
            if ((int(ne[j].a) == ka && int(ne[j].b) == kb) || (int(ne[j].a) == kb && int(ne[j].b) == ka)) next.push_back(j);
        }
      }
      vert_sel_ = next;
      std::snprintf(buf, sizeof buf, "brush: moved %zu %s by (%.2f, %.2f, %.2f)", vert_sel_.size(), edges_mode ? "edge(s)" : "corner(s)", vert_drag_done_[0],
                    vert_drag_done_[1], vert_drag_done_[2]);
      tool_report_ = buf;
      vert_drag_ = -1;
    }
    return;
  }

  if (!(free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) return;
  if (vert_hover_ >= 0 && editable) {
    const uint32_t h = uint32_t(vert_hover_);
    if (io.KeyShift) {
      if (selected(h)) vert_sel_.erase(std::find(vert_sel_.begin(), vert_sel_.end(), h));
      else vert_sel_.push_back(h);
    } else if (!selected(h)) vert_sel_ = {h};
    if (!selected(h)) return;   // Shift-click took it out: no drag
    // the drag plane faces the view: normal to the world axis nearest the camera's viewing direction
    const float fwd[3] = {v.view.at(2, 0), v.view.at(2, 1), v.view.at(2, 2)};
    vert_axis_ = 0;
    for (int k = 1; k < 3; ++k) if (std::fabs(fwd[k]) > std::fabs(fwd[vert_axis_])) vert_axis_ = k;
    std::copy(handles[h].begin(), handles[h].end(), vert_drag_origin_);
    std::fill(vert_drag_done_, vert_drag_done_ + 3, 0.f);
    vert_drag_start_.resize(sizeof(Brush));
    std::memcpy(vert_drag_start_.data(), pb, sizeof(Brush));
    vert_drag_ = vert_hover_;
    std::snprintf(buf, sizeof buf, "brush: %zu %s selected", vert_sel_.size(), edges_mode ? "edge(s)" : "corner(s)");
    tool_report_ = buf;
    return;
  }
  // not on a handle: pick a brush (or clear the corner selection)
  uint64_t u = 0;
  int f = -1;
  if (brush_pick(v, io.MousePos, &u, &f, nullptr)) {
    if (u != prim) { doc_.select(u); vert_sel_.clear(); }
  } else if (!io.KeyShift) {
    vert_sel_.clear();
  }
}

// ---- clip mode ----------------------------------------------------------------------------------------------------------------------------------

void EditorUi::brush_clip_viewport(ImDrawList* dl, const ViewSpec& v) {
  ImGuiIO& io = ImGui::GetIO();
  Proj pj;
  pj.vp = v.proj * v.view;
  pj.origin = vp_origin_;
  pj.size = vp_size_;
  const bool free_click = vp_hovered_ && !looking_ && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing() && !doc_.locked();
  const float grid = io.KeyCtrl ? 0.f : brush_grid_;
  char buf[160];
  const uint64_t prim = doc_.primary();
  const Entity pe = prim ? doc_.find(prim) : Entity{};
  const Brush* pb = pe.valid() ? doc_.world.get<Brush>(pe) : nullptr;
  const WorldMatrix* pwm = pe.valid() ? doc_.world.get<WorldMatrix>(pe) : nullptr;
  const bool editable = pb && pwm && !locked(prim) && brush::brush_valid(*pb);
  if (!editable) clip_has_ = false;

  // the preview: the parts on each side, kept ones bright, dropped ones dim red
  if (editable && clip_has_) {
    float nl[3];
    for (int c = 0; c < 3; ++c) nl[c] = pwm->m.m[c * 4] * clip_n_[0] + pwm->m.m[c * 4 + 1] * clip_n_[1] + pwm->m.m[c * 4 + 2] * clip_n_[2];
    const float dlc = clip_d_ - (clip_n_[0] * pwm->m.m[12] + clip_n_[1] * pwm->m.m[13] + clip_n_[2] * pwm->m.m[14]);
    Brush back, front;
    const uint32_t mask = brush::clip_brush(*pb, nl, dlc, &back, &front);
    for (int side = 0; side < 2; ++side) {
      if (!(mask & (1u << side))) continue;
      const bool kept = clip_keep_ == 0 || clip_keep_ == side + 1;
      const ImU32 col = kept ? (side == 0 ? theme::accent() : theme::col(0.45f, 0.8f, 1.f)) : theme::col(1.f, 0.35f, 0.3f, 0.45f);
      for (const auto& poly : world_faces(side == 0 ? back : front, pwm->m))
        for (size_t i = 0; i < poly.size(); ++i) pj.line(dl, poly[i].data(), poly[(i + 1) % poly.size()].data(), col, kept ? 2.f : 1.f);
    }
    const char* keep_name[] = {"both", "back", "front"};
    std::snprintf(buf, sizeof buf, mask == 3 ? "keep %s   Enter: cut   Tab: keep   Esc: cancel" : "the plane misses the brush   Esc: cancel", keep_name[clip_keep_]);
    dl->AddText(ImVec2(vp_origin_.x + 12, vp_origin_.y + vp_size_.y - 26), theme::text(), buf);
    if (!io.WantTextInput) {
      if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) clip_keep_ = (clip_keep_ + 1) % 3;
      if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) clip_has_ = false;
      if (mask == 3 && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) brush_clip_apply();
    }
  } else if (editable) {
    for (const auto& poly : world_faces(*pb, pwm->m))
      for (size_t i = 0; i < poly.size(); ++i) pj.line(dl, poly[i].data(), poly[(i + 1) % poly.size()].data(), theme::col(1.f, 1.f, 1.f, 0.85f), 1.5f);
  }

  // drag a line across the view: the cut goes through it, along the view direction
  if (free_click && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    clip_dragging_ = true;
    clip_p0_ = clip_p1_ = io.MousePos;
  }
  if (!clip_dragging_) return;
  clip_p1_ = io.MousePos;
  dl->AddLine(clip_p0_, clip_p1_, theme::accent(), 2.f);
  dl->AddCircleFilled(clip_p0_, 4.f, theme::accent());
  if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
  clip_dragging_ = false;
  const float dx = clip_p1_.x - clip_p0_.x, dy = clip_p1_.y - clip_p0_.y;
  if (dx * dx + dy * dy < 64.f) {   // a click: pick a brush
    uint64_t u = 0;
    int f = -1;
    if (brush_pick(v, io.MousePos, &u, &f, nullptr) && u != prim) { doc_.select(u); clip_has_ = false; }
    return;
  }
  if (!editable) { tool_report_ = "brush: select a brush to cut first"; return; }
  Ray r0, r1;
  if (!ray_from_viewport(v.view, v.proj, (clip_p0_.x - vp_origin_.x) / vp_size_.x, (clip_p0_.y - vp_origin_.y) / vp_size_.y, &r0) ||
      !ray_from_viewport(v.view, v.proj, (clip_p1_.x - vp_origin_.x) / vp_size_.x, (clip_p1_.y - vp_origin_.y) / vp_size_.y, &r1))
    return;
  // two points at the brush's depth (snapped to the grid) and the view direction span the plane
  float lo[3], hi[3], cl[3], cw[3];
  brush::brush_bounds(*pb, lo, hi);
  for (int a = 0; a < 3; ++a) cl[a] = 0.5f * (lo[a] + hi[a]);
  xform(pwm->m, cl, cw);
  const float k = (cw[0] - r0.origin[0]) * r0.dir[0] + (cw[1] - r0.origin[1]) * r0.dir[1] + (cw[2] - r0.origin[2]) * r0.dir[2];
  float A[3], B[3];
  for (int a = 0; a < 3; ++a) { A[a] = snap(r0.origin[a] + r0.dir[a] * k, grid); B[a] = snap(r1.origin[a] + r1.dir[a] * k, grid); }
  const float ab[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]};
  float n[3] = {ab[1] * r0.dir[2] - ab[2] * r0.dir[1], ab[2] * r0.dir[0] - ab[0] * r0.dir[2], ab[0] * r0.dir[1] - ab[1] * r0.dir[0]};
  const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
  if (!(l > 1e-6f)) return;
  for (float& c : n) c /= l;
  std::copy(n, n + 3, clip_n_);
  clip_d_ = n[0] * A[0] + n[1] * A[1] + n[2] * A[2];
  clip_has_ = true;
  std::snprintf(buf, sizeof buf, "brush: clip plane (%.2f, %.2f, %.2f) %.2f", clip_n_[0], clip_n_[1], clip_n_[2], clip_d_);
  tool_report_ = buf;
}

void EditorUi::brush_clip_apply() {
  if (!clip_has_) return;
  const uint64_t prim = doc_.primary();
  const int n = brush_clip(prim, clip_n_, clip_d_, clip_keep_);
  char buf[96];
  if (n) std::snprintf(buf, sizeof buf, "brush: cut into %d (kept %s)", n, clip_keep_ == 0 ? "both" : clip_keep_ == 1 ? "back" : "front");
  else std::snprintf(buf, sizeof buf, "brush: the plane does not cut it");
  tool_report_ = buf;
  if (n) clip_has_ = false;
}

}  // namespace ignis::editor
