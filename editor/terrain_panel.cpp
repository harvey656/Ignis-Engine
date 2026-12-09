// Terrain editing in the editor: the Terrain panel, the viewport brush, undo of brush strokes and saving the edited height / splat maps.
// The engine side (brushes, history, partial chunk refresh) lives in engine/terrain; this file only connects it to the document and the viewport.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "editor_ui.h"
#include "scene/transform.h"

namespace ignis::editor {
namespace fs = std::filesystem;
using terrain::Terrain;

namespace {
float length3(const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
}  // namespace

Entity EditorUi::selected_terrain() const {
  const uint64_t u = doc_.primary();
  if (!u) return Entity{};
  const Entity e = doc_.find(u);
  return e.valid() && doc_.world.has<Terrain>(e) ? e : Entity{};
}

uint64_t EditorUi::create_terrain(uint32_t samples) {
  doc_.begin_edit("Create Terrain");
  const uint64_t u = doc_.create_entity("Terrain");
  doc_.add_component(u, doc_.terrain.terrain);
  Terrain t;
  t.samples_x = t.samples_z = samples;
  doc_.set_component(u, doc_.terrain.terrain, &t);
  doc_.end_edit();
  doc_.select(u);
  sculpt_ = true;
  return u;
}

bool EditorUi::update_terrain(uint64_t renderer_assets_revision, float in_dt) {
  if (renderer_assets_revision != doc_.assets_revision()) return false;  // a full resync is due: appending now would mix new meshes into the renderer's old ones
  bool bumped = false;
  if (doc_.world_epoch() != terrain_epoch_) {  // the world was emptied and rebuilt: new / open (assets are fresh) or stop simulation (assets are not)
    terrain_epoch_ = doc_.world_epoch();
    if (doc_.assets_revision() != terrain_assets_rev_) {
      terrain_.reset();
      voxel_.reset();
      water_.reset();
      scatter_.reset();
    } else {
      terrain_.detach(doc_.world, doc_.assets);
      voxel_.detach(doc_.world, doc_.assets);
      scatter_.detach(doc_.world, doc_.assets);
      water_.detach(doc_.world, doc_.assets);
      doc_.assets_changed();
      bumped = true;
    }
    thist_.clear();
    stroking_ = false;
  }
  std::string dir;
  if (!doc_.project_path().empty()) dir = fs::absolute(fs::path(doc_.project_path())).parent_path().generic_string();
  terrain_.set_base_dir(dir);
  terrain::TerrainView tv;
  for (int i = 0; i < 3; ++i) tv.position[i] = fly_.position[i];
  tv.fov_y = fov_deg_ * 3.14159265f / 180.f;
  tv.viewport_height = float(std::max(vp_px_h_, 1u));
  bool appended = terrain_.update(doc_.world, doc_.assets, tv, nullptr);
  appended |= voxel_.update(doc_.world, doc_.assets);
  appended |= water_.update(doc_.world, doc_.assets, &terrain_, in_dt);
  appended |= scatter_.update(doc_.world, doc_.assets, &terrain_, in_dt);
  if (doc_.mesh_names.size() != doc_.assets.meshes.size()) doc_.mesh_names.resize(doc_.assets.meshes.size(), "(terrain)");
  if (thist_.depth() + (thist_.can_redo() ? 1 : 0) > 0) {  // the history belongs to one built terrain: a rebuild or another selection drops it
    const Entity e = selected_terrain();
    if (!e.valid() || doc_.uid_of(e) != thist_uid_ || !terrain_.edited(e)) { thist_.clear(); stroking_ = false; }
  }
  terrain_assets_rev_ = doc_.assets_revision();
  return bumped ? false : appended;
}

bool EditorUi::brush_target(const float origin[3], const float dir[3], float* lx, float* lz, float* radius_local, terrain::TerrainHit* hit_out) {
  const Entity e = selected_terrain();
  if (!e.valid()) return false;
  terrain::TerrainHit hit;
  if (!terrain_.raycast(doc_.world, origin, dir, 1e6f, &hit) || hit.terrain != e) return false;
  const WorldMatrix* wm = doc_.world.get<WorldMatrix>(e);
  if (!wm) return false;
  const Mat4 inv = affine_inverse(wm->m);
  const float x = hit.point[0], y = hit.point[1], z = hit.point[2];
  *lx = inv.m[0] * x + inv.m[4] * y + inv.m[8] * z + inv.m[12];
  *lz = inv.m[2] * x + inv.m[6] * y + inv.m[10] * z + inv.m[14];
  const float local_y = inv.m[1] * x + inv.m[5] * y + inv.m[9] * z + inv.m[13];
  const float col[3] = {wm->m.m[0], wm->m.m[1], wm->m.m[2]};
  *radius_local = brush_.radius / std::max(length3(col), 1e-6f);
  if (brush_.mode == terrain::BrushMode::Flatten && !stroking_) brush_.flatten_height = local_y;
  if (hit_out) *hit_out = hit;
  return true;
}

bool EditorUi::terrain_undo() {
  const Entity e = selected_terrain();
  terrain::TerrainData* d = e.valid() ? terrain_.data(e) : nullptr;
  if (!d || !thist_.can_undo() || doc_.uid_of(e) != thist_uid_) return false;
  terrain_.mark_dirty(e, thist_.undo(d));
  doc_.mark_modified();
  return true;
}

bool EditorUi::terrain_redo() {
  const Entity e = selected_terrain();
  terrain::TerrainData* d = e.valid() ? terrain_.data(e) : nullptr;
  if (!d || !thist_.can_redo() || doc_.uid_of(e) != thist_uid_) return false;
  terrain_.mark_dirty(e, thist_.redo(d));
  doc_.mark_modified();
  return true;
}

bool EditorUi::sculpt_stroke(const std::vector<std::array<float, 3>>& pts, float seconds) {
  const Entity e = selected_terrain();
  terrain::TerrainData* d = e.valid() ? terrain_.data(e) : nullptr;
  const WorldMatrix* wm = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
  if (!d || !wm || pts.empty() || doc_.locked()) return false;
  if (doc_.uid_of(e) != thist_uid_) { thist_.clear(); thist_uid_ = doc_.uid_of(e); }
  const Mat4 inv = affine_inverse(wm->m);
  const float col[3] = {wm->m.m[0], wm->m.m[1], wm->m.m[2]};
  terrain::Brush b = brush_;
  b.radius = brush_.radius / std::max(length3(col), 1e-6f);
  const int steps = std::max(1, int(std::lround(seconds * 60.f)));
  thist_.begin_stroke();
  for (int s = 0; s < steps; ++s) {
    const float f = steps == 1 ? 0.f : float(s) / float(steps - 1) * float(pts.size() - 1);
    const size_t i0 = std::min(size_t(f), pts.size() - 1), i1 = std::min(i0 + 1, pts.size() - 1);
    const float k = f - float(i0);
    float p[3];
    for (int a = 0; a < 3; ++a) p[a] = pts[i0][size_t(a)] + (pts[i1][size_t(a)] - pts[i0][size_t(a)]) * k;
    const float lx = inv.m[0] * p[0] + inv.m[4] * p[1] + inv.m[8] * p[2] + inv.m[12], lz = inv.m[2] * p[0] + inv.m[6] * p[1] + inv.m[10] * p[2] + inv.m[14];
    terrain_.mark_dirty(e, terrain::apply_brush(d, b, lx, lz, 1.f / 60.f, &thist_));
  }
  thist_.end_stroke(*d);
  doc_.mark_modified();
  return true;
}

bool EditorUi::save_terrains(const std::string& project_path) {
  const std::string pp = project_path.empty() ? doc_.project_path() : project_path;
  std::vector<Entity> todo;
  doc_.world.each<Terrain>([&](Entity e, Terrain&) { if (terrain_.edited(e) && doc_.uid_of(e)) todo.push_back(e); });
  if (todo.empty()) return true;
  if (pp.empty()) { error("save the project first: terrain files are written next to it"); return false; }
  const fs::path dir = fs::absolute(fs::path(pp)).parent_path();
  terrain_.set_base_dir(dir.generic_string());
  bool ok = true;
  for (Entity e : todo) {
    const uint64_t uid = doc_.uid_of(e);
    const terrain::TerrainData* d = terrain_.data(e);
    Terrain t = *doc_.world.get<Terrain>(e);
    if (!d) continue;
    char hm[128], sm[128];
    if (t.heightmap[0]) std::snprintf(hm, sizeof hm, "%s", t.heightmap); else std::snprintf(hm, sizeof hm, "terrain_%llu.r16", (unsigned long long)uid);
    if (t.splatmap[0]) std::snprintf(sm, sizeof sm, "%s", t.splatmap); else std::snprintf(sm, sizeof sm, "terrain_%llu.splat", (unsigned long long)uid);
    auto full = [&](const char* rel) { fs::path p(rel); return (p.is_absolute() ? p : dir / p).generic_string(); };
    float lo = 0, hi = 0;
    std::string err;
    if (!terrain::save_terrain_files(*d, full(hm), full(sm), &lo, &hi, &err)) { error("terrain: " + err); ok = false; continue; }
    std::snprintf(t.heightmap, sizeof t.heightmap, "%s", hm);
    std::snprintf(t.splatmap, sizeof t.splatmap, "%s", sm);
    t.samples_x = d->hf.width();
    t.samples_z = d->hf.height();
    t.height_base = lo;
    t.height_scale = std::max(hi - lo, 1e-3f);
    doc_.set_component(uid, doc_.terrain.terrain, &t);
    terrain_.adopt_params(doc_.world, e);
    log(std::string("saved terrain ") + hm + ", " + sm);
  }
  return ok;
}

// ---- viewport ---------------------------------------------------------------------------------------------------------------------------
void EditorUi::terrain_viewport(ImDrawList* dl, const ViewSpec& v) {
  terrain_hover_ = false;
  if (!sculpting()) { stroking_ = false; return; }
  const Entity e = selected_terrain();
  terrain::TerrainData* d = e.valid() ? terrain_.data(e) : nullptr;
  if (!d) { stroking_ = false; return; }
  ImGuiIO& io = ImGui::GetIO();
  float lx = 0, lz = 0, rl = 0;
  terrain::TerrainHit hit;
  if (vp_hovered_ && !looking_) {
    Ray ray;
    if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - vp_origin_.x) / vp_size_.x, (io.MousePos.y - vp_origin_.y) / vp_size_.y, &ray))
      terrain_hover_ = brush_target(ray.origin, ray.dir, &lx, &lz, &rl, &hit);
  }
  if (terrain_hover_) {  // brush ring draped over the surface
    const ImU32 col = overlay_color(1.f, 0.85f, 0.2f, 0.9f), col2 = overlay_color(1.f, 0.85f, 0.2f, 0.35f);
    for (int ring = 0; ring < 2; ++ring) {
      const float r = brush_.radius * (ring ? std::clamp(brush_.hardness, 0.f, 1.f) : 1.f);
      if (r < 1e-3f) continue;
      ImVec2 prev;
      bool have = false;
      const Mat4 vp = v.proj * v.view;
      for (int i = 0; i <= 48; ++i) {
        const float a = float(i) / 48.f * 6.2831853f;
        float p[3] = {hit.point[0] + r * std::cos(a), 0.f, hit.point[2] + r * std::sin(a)};
        float y, n[3];
        if (!terrain_.height_at(doc_.world, p[0], p[2], &y, n)) { have = false; continue; }
        p[1] = y + 0.05f;
        float c[4];
        for (int r = 0; r < 4; ++r) c[r] = vp.at(r, 0) * p[0] + vp.at(r, 1) * p[1] + vp.at(r, 2) * p[2] + vp.at(r, 3);
        if (c[2] < 0 || c[3] <= 1e-6f) { have = false; continue; }
        const ImVec2 sp(vp_origin_.x + (c[0] / c[3] * 0.5f + 0.5f) * vp_size_.x, vp_origin_.y + (1.f - (c[1] / c[3] * 0.5f + 0.5f)) * vp_size_.y);
        if (have) dl->AddLine(prev, sp, ring ? col2 : col, ring ? 1.f : 2.f);
        prev = sp;
        have = true;
      }
    }
  }
  // strokes: press on the viewport starts one, release ends it (one undo step each)
  if (!stroking_ && terrain_hover_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (doc_.uid_of(e) != thist_uid_) { thist_.clear(); thist_uid_ = doc_.uid_of(e); }
    thist_.begin_stroke();
    stroking_ = true;
  }
  if (stroking_) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && !looking_) {
      if (terrain_hover_) {
        terrain::Brush b = brush_;
        b.radius = rl;
        if (io.KeyShift && b.mode == terrain::BrushMode::Raise) b.mode = terrain::BrushMode::Lower;  // Shift inverts the brush
        else if (io.KeyShift && b.mode == terrain::BrushMode::Lower) b.mode = terrain::BrushMode::Raise;
        terrain_.mark_dirty(e, terrain::apply_brush(d, b, lx, lz, std::min(io.DeltaTime, 0.1f), &thist_));
        doc_.mark_modified();
      }
    } else {
      thist_.end_stroke(*d);
      stroking_ = false;
    }
  }
}

// ---- panel ------------------------------------------------------------------------------------------------------------------------------
void EditorUi::terrain_panel() {
  if (!ImGui::Begin("Terrain")) { ImGui::End(); return; }
  if (ImGui::Button("New terrain")) create_terrain();
  ImGui::SameLine();
  ImGui::TextDisabled("Select a terrain entity to sculpt it; its parameters are in the Inspector.");
  const Entity e = selected_terrain();
  const terrain::TerrainData* d = e.valid() ? terrain_.data(e) : nullptr;
  if (!e.valid()) {
    ImGui::TextDisabled("No terrain selected.");
    ImGui::End();
    return;
  }
  if (!d) {
    ImGui::TextDisabled("Building...");
    ImGui::End();
    return;
  }
  const bool locked = doc_.locked();
  ImGui::Text("%u x %u samples, %.2f m cells (%.0f x %.0f m), %u chunks%s", d->hf.width(), d->hf.height(), d->hf.cell(), (d->hf.width() - 1) * d->hf.cell(), (d->hf.height() - 1) * d->hf.cell(),
              doc_.world.get<Terrain>(e)->chunks, terrain_.edited(e) ? "  - unsaved edits" : "");
  ImGui::BeginDisabled(locked);
  ImGui::Checkbox("Sculpt mode", &sculpt_);
  ImGui::SameLine();
  ImGui::TextDisabled("Drag on the terrain: brush. Shift inverts raise / lower. Ctrl+Z undoes strokes while sculpting.");
  static const char* kModes[] = {"Raise", "Lower", "Smooth", "Flatten", "Paint"};
  int mode = int(brush_.mode);
  for (int i = 0; i < 5; ++i) {
    if (i) ImGui::SameLine();
    if (ImGui::RadioButton(kModes[i], &mode, i)) brush_.mode = terrain::BrushMode(mode);
  }
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Radius (m)", &brush_.radius, 0.5f, 200.f, "%.1f", ImGuiSliderFlags_Logarithmic);
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Strength", &brush_.strength, 0.01f, 20.f, "%.2f", ImGuiSliderFlags_Logarithmic);
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Hardness", &brush_.hardness, 0.f, 1.f, "%.2f");
  if (brush_.mode == terrain::BrushMode::Paint) {
    static const char* kLayers[] = {"Ground", "Rock", "Sand", "Snow"};
    int layer = int(std::min(brush_.layer, 3u));
    ImGui::SetNextItemWidth(220);
    if (ImGui::Combo("Layer", &layer, kLayers, 4)) brush_.layer = uint32_t(layer);
  } else if (brush_.mode == terrain::BrushMode::Flatten) {
    ImGui::TextDisabled("Flattens to the height under the cursor when the stroke starts (%.1f m).", brush_.flatten_height);
  }
  ImGui::EndDisabled();
  if (ImGui::Button("Undo stroke") && terrain_undo()) {}
  ImGui::SameLine();
  if (ImGui::Button("Redo stroke") && terrain_redo()) {}
  ImGui::SameLine();
  ImGui::TextDisabled("%zu stroke(s) in history", thist_.depth());
  ImGui::SameLine();
  if (ImGui::Button("Save terrain files")) save_terrains();
  const terrain::TerrainStats st = terrain_.stats();
  ImGui::TextDisabled("%u chunks drawn, %u meshes built", st.chunks, st.meshes_built);
  ImGui::End();
}

}  // namespace ignis::editor
