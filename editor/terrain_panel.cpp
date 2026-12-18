// Terrain editing in the editor: the Terrain panel, the viewport brush, undo of brush strokes and saving the edited height / splat maps.
// The engine side (brushes, history, partial chunk refresh) lives in engine/terrain; this file only connects it to the document and the viewport.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "asset/image.h"
#include "editor_ui.h"
#include "scene/transform.h"
#include "terrain/voxel.h"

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
      graph_tex_.reset();
      voxel_.reset();
      water_.reset();
      brushes_.reset();
      scatter_.reset();
    } else {
      terrain_.detach(doc_.world, doc_.assets);
      voxel_.detach(doc_.world, doc_.assets);
      scatter_.detach(doc_.world, doc_.assets);
      water_.detach(doc_.world, doc_.assets);
      brushes_.detach(doc_.world, doc_.assets);
      graph_tex_.detach(doc_.assets);
      doc_.assets_changed();
      bumped = true;
    }
    thist_.clear();
    stroking_ = false;
  }
  std::string dir;
  if (!doc_.project_path().empty()) dir = fs::absolute(fs::path(doc_.project_path())).parent_path().generic_string();
  terrain_.set_base_dir(dir);
  voxel_.set_base_dir(dir);
  scatter_.set_base_dir(dir);
  terrain::TerrainView tv;
  for (int i = 0; i < 3; ++i) tv.position[i] = fly_.position[i];
  tv.fov_y = fov_deg_ * 3.14159265f / 180.f;
  tv.viewport_height = float(std::max(vp_px_h_, 1u));
  bool appended = terrain_.update(doc_.world, doc_.assets, tv, nullptr);
  appended |= voxel_.update(doc_.world, doc_.assets);
  appended |= water_.update(doc_.world, doc_.assets, &terrain_, in_dt);
  appended |= brushes_.update(doc_.world, doc_.assets, sim_ ? &sim_->physics() : nullptr);   // colliders only while simulating
  update_pvs(brushes_.stats().rebuilt > 0);
  appended |= scatter_.update(doc_.world, doc_.assets, &terrain_, in_dt);
  {   // material graphs' texture parameters (docs/MATERIALS.md#instances)
    graph_tex_.set_loader(load_image_rgba);
    graph_tex_.set_base_dir(dir.empty() ? fs::current_path().generic_string() : dir);
    std::vector<std::string> problems;
    appended |= graph_tex_.resolve(doc_.assets, &problems) > 0;
    for (const std::string& p : problems) log("material graph texture: " + p);
  }
  wind_.update(doc_.world, &terrain_, in_dt);
  { float w[2]; terrain::mean_wind(doc_.world, w); sky_.set_wind(w[0], w[1]); }   // the clouds drift with the wind
  const bool playing = sim_ && !sim_paused_;
  sky_.set_time_speed_override(!sim_ && sky_preview_ ? sky_preview_speed_ * 3600.f : NAN);   // the Sky & Weather panel's time-lapse
  sky_.update(doc_.world, in_dt, playing || (!sim_ && sky_preview_));
  if (playing && sky_.state().weather_drives_wind)   // the scene is restored when the simulation stops
    terrain::set_wind_strength(doc_.world, sky_.state().weather_values.wind, sky_.state().weather_values.gust);
  if (!sim_ && !sky_preview_) sky_.reset();   // outside play the sky shows the time saved in the component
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
  std::vector<Entity> todo, vtodo, stodo;
  doc_.world.each<Terrain>([&](Entity e, Terrain&) { if (terrain_.edited(e) && doc_.uid_of(e)) todo.push_back(e); });
  doc_.world.each<terrain::VoxelTerrain>([&](Entity e, terrain::VoxelTerrain&) { if (voxel_.edited(e) && doc_.uid_of(e)) vtodo.push_back(e); });
  doc_.world.each<terrain::Scatter>([&](Entity e, terrain::Scatter&) { if (scatter_.mask_edited(e) && doc_.uid_of(e)) stodo.push_back(e); });
  if (todo.empty() && vtodo.empty() && stodo.empty()) return true;
  if (pp.empty()) { error("save the project first: terrain files are written next to it"); return false; }
  const fs::path dir = fs::absolute(fs::path(pp)).parent_path();
  terrain_.set_base_dir(dir.generic_string());
  voxel_.set_base_dir(dir.generic_string());
  scatter_.set_base_dir(dir.generic_string());
  bool ok = true;
  for (Entity e : stodo) {
    const uint64_t uid = doc_.uid_of(e);
    terrain::Scatter sc = *doc_.world.get<terrain::Scatter>(e);
    char rel[128];
    if (sc.mask[0]) std::snprintf(rel, sizeof rel, "%s", sc.mask); else std::snprintf(rel, sizeof rel, "scatter_%llu.msk", (unsigned long long)uid);
    std::string err;
    if (!scatter_.save_mask(e, rel, &err)) { error("scatter mask: " + err); ok = false; continue; }
    std::snprintf(sc.mask, sizeof sc.mask, "%s", rel);
    sc.use_mask = 1;
    doc_.set_component(uid, doc_.scatter.scatter, &sc);
    log(std::string("saved scatter mask ") + rel);
  }
  for (Entity e : vtodo) {
    const uint64_t uid = doc_.uid_of(e);
    const terrain::VoxelVolume* vol = voxel_.data(e);
    if (!vol) continue;
    terrain::VoxelTerrain t = *doc_.world.get<terrain::VoxelTerrain>(e);
    char rel[128];
    if (t.file[0]) std::snprintf(rel, sizeof rel, "%s", t.file); else std::snprintf(rel, sizeof rel, "voxels_%llu.vox", (unsigned long long)uid);
    fs::path p(rel);
    std::string err;
    if (!terrain::save_voxel_file(*vol, (p.is_absolute() ? p : dir / p).generic_string(), &err)) { error("voxels: " + err); ok = false; continue; }
    std::snprintf(t.file, sizeof t.file, "%s", rel);
    t.size_x = vol->nx; t.size_y = vol->ny; t.size_z = vol->nz; t.voxel = vol->voxel;
    doc_.set_component(uid, doc_.voxel.volume, &t);
    voxel_.adopt_params(doc_.world, e);
    log(std::string("saved voxels ") + rel);
  }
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
  if (!sculpting()) { stroking_ = false; vstroking_ = false; return; }
  if (const Entity ve = selected_voxel(); ve.valid()) { voxel_viewport(dl, v, ve); return; }
  if (const Entity se = selected_scatter(); se.valid()) { scatter_viewport(dl, v, se); return; }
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
  if (!ImGui::Begin(panel_id("Terrain").c_str())) { ImGui::End(); return; }
  if (ImGui::Button("New terrain")) create_terrain();
  ImGui::SameLine();
  ImGui::TextDisabled("Select a terrain entity to sculpt it; its parameters are in the Inspector.");
  if (const Entity ve = selected_voxel(); ve.valid()) { voxel_panel(ve); return; }
  if (const Entity se = selected_scatter(); se.valid()) { scatter_panel(se); return; }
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
    static const char* kNames[] = {"Ground", "Rock", "Sand", "Snow", "Dirt", "Forest floor", "Gravel", "Mud"};
    const terrain::TerrainLayers* tl = doc_.world.get<terrain::TerrainLayers>(e);
    const uint32_t count = tl && tl->count > 0 ? std::min(tl->count, terrain::kMaxTerrainLayers) : terrain::kTerrainLayers;
    if (brush_.layer >= count) brush_.layer = 0;
    ImGui::TextUnformatted(tl && tl->count > 0 ? "Layer (texture layers: TerrainLayers)" : "Layer (baked colours)");
    for (uint32_t l = 0; l < count; ++l) {   // one swatch per layer: its colour, its image's file name or its rule name
      if (l % 4) ImGui::SameLine();
      const float* c = tl && tl->count > 0 ? &tl->color[l * 3] : &doc_.world.get<Terrain>(e)->layer_color[l * 3];
      std::string label = tl && tl->count > 0 && tl->albedo[l][0] ? fs::path(tl->albedo[l]).stem().string() : std::string(kNames[l]);
      ImGui::PushID(int(l));
      ImGui::ColorButton("##sw", ImVec4(c[0], c[1], c[2], 1.f), ImGuiColorEditFlags_NoTooltip, ImVec2(14, 14));
      ImGui::SameLine(0, 4);
      if (ImGui::RadioButton(label.c_str(), brush_.layer == l)) brush_.layer = l;
      ImGui::PopID();
    }
    if (!tl) {
      if (ImGui::Button("Use texture layers")) {   // adds TerrainLayers: 4 generated layers matching the rules, up to 8 with images (inspector)
        const uint64_t uid = doc_.uid_of(e);
        if (uid && doc_.add_component(uid, doc_.terrain.layers))
          if (auto* nl = doc_.world.get<terrain::TerrainLayers>(e)) *nl = terrain::TerrainLayers{};
      }
      ImGui::SameLine();
      ImGui::TextDisabled("per-pixel tiling textures (up to 8 layers) instead of the baked colours");
    }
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


// ---- voxel volumes ----------------------------------------------------------------------------------------------------------------------
Entity EditorUi::selected_voxel() const {
  const uint64_t u = doc_.primary();
  if (!u) return Entity{};
  const Entity e = doc_.find(u);
  return e.valid() && doc_.world.has<terrain::VoxelTerrain>(e) ? e : Entity{};
}

bool EditorUi::voxel_dab(Entity e, const float center[3], bool place) {
  terrain::VoxelVolume* vol = e.valid() ? voxel_.data(e) : nullptr;
  const WorldMatrix* wm = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
  if (!vol || !wm || doc_.locked()) return false;
  if (doc_.uid_of(e) != vhist_uid_) { vundo_.clear(); vredo_.clear(); vhist_uid_ = doc_.uid_of(e); }
  const Mat4 inv = affine_inverse(wm->m);
  float lc[3];
  for (int r = 0; r < 3; ++r) lc[r] = inv.m[r] * center[0] + inv.m[4 + r] * center[1] + inv.m[8 + r] * center[2] + inv.m[12 + r];
  const float col[3] = {wm->m.m[0], wm->m.m[1], wm->m.m[2]};
  const float rl = voxel_radius_ / std::max(length3(col), 1e-6f) / vol->voxel + 1.f;  // cells
  int lo[3], hi[3];
  for (int a = 0; a < 3; ++a) {
    lo[a] = std::max(0, int(std::floor(lc[a] / vol->voxel - rl)));
    hi[a] = std::min(int((a == 0 ? vol->nx : a == 1 ? vol->ny : vol->nz)) - 1, int(std::ceil(lc[a] / vol->voxel + rl)));
  }
  if (lo[0] > hi[0] || lo[1] > hi[1] || lo[2] > hi[2]) return false;
  std::vector<uint8_t> before;
  for (int y = lo[1]; y <= hi[1]; ++y)
    for (int z = lo[2]; z <= hi[2]; ++z)
      for (int x = lo[0]; x <= hi[0]; ++x) before.push_back(vol->at(x, y, z));
  const uint8_t m = place ? uint8_t(std::clamp(voxel_material_, 1, int(terrain::kVoxelMaterials) - 1)) : uint8_t(terrain::kVoxelEmpty);
  if (!voxel_.edit_sphere(doc_.world, e, center, voxel_radius_, m)) return false;
  size_t k = 0;
  for (int y = lo[1]; y <= hi[1]; ++y)
    for (int z = lo[2]; z <= hi[2]; ++z)
      for (int x = lo[0]; x <= hi[0]; ++x, ++k) {
        const uint8_t now = vol->at(x, y, z);
        if (now == before[k]) continue;
        const uint32_t idx = uint32_t((size_t(y) * vol->nz + size_t(z)) * vol->nx + size_t(x));
        auto it = vcur_.cells.find(idx);
        if (it == vcur_.cells.end()) vcur_.cells[idx] = {before[k], now}; else it->second.second = now;
      }
  doc_.mark_modified();
  if (!vstroking_ && !vcur_.cells.empty()) { vundo_.push_back(std::move(vcur_)); vcur_ = VoxelStroke{}; vredo_.clear(); }  // a lone dab is a stroke of its own
  return true;
}

void EditorUi::voxel_apply(Entity e, const VoxelStroke& s, bool redo) {
  const terrain::VoxelVolume* vol = voxel_.data(e);
  if (!vol) return;
  for (const auto& [idx, ba] : s.cells) {
    const int x = int(idx % vol->nx), z = int((idx / vol->nx) % vol->nz), y = int(idx / (vol->nx * vol->nz));
    voxel_.set_cell(e, x, y, z, redo ? ba.second : ba.first);
  }
  doc_.mark_modified();
}

bool EditorUi::voxel_undo() {
  const Entity e = selected_voxel();
  if (!e.valid() || vundo_.empty() || doc_.uid_of(e) != vhist_uid_) return false;
  voxel_apply(e, vundo_.back(), false);
  vredo_.push_back(std::move(vundo_.back()));
  vundo_.pop_back();
  return true;
}

bool EditorUi::voxel_redo() {
  const Entity e = selected_voxel();
  if (!e.valid() || vredo_.empty() || doc_.uid_of(e) != vhist_uid_) return false;
  voxel_apply(e, vredo_.back(), true);
  vundo_.push_back(std::move(vredo_.back()));
  vredo_.pop_back();
  return true;
}

void EditorUi::voxel_viewport(ImDrawList* dl, const ViewSpec& v, Entity e) {
  ImGuiIO& io = ImGui::GetIO();
  terrain::VoxelHit hit;
  bool have = false;
  if (vp_hovered_ && !looking_) {
    Ray ray;
    Entity hit_vol;
    if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - vp_origin_.x) / vp_size_.x, (io.MousePos.y - vp_origin_.y) / vp_size_.y, &ray))
      have = voxel_.raycast(doc_.world, ray.origin, ray.dir, 1e6f, &hit, &hit_vol) && hit_vol == e;
  }
  const bool place = io.KeyShift;
  if (have) {  // brush ring: a circle in the plane of the hit face
    const float* n = hit.normal;
    float u[3] = {n[1] ? 1.f : 0.f, n[1] ? 0.f : 1.f, 0.f}, w[3];
    if (std::fabs(n[0]) > 0.5f) { u[0] = 0; u[1] = 1; u[2] = 0; }
    w[0] = n[1] * u[2] - n[2] * u[1]; w[1] = n[2] * u[0] - n[0] * u[2]; w[2] = n[0] * u[1] - n[1] * u[0];
    const Mat4 vp = v.proj * v.view;
    ImVec2 prev;
    bool pv = false;
    const ImU32 col = place ? overlay_color(0.3f, 1.f, 0.4f, 0.9f) : overlay_color(1.f, 0.4f, 0.3f, 0.9f);
    for (int i = 0; i <= 40; ++i) {
      const float a = float(i) / 40.f * 6.2831853f, c = std::cos(a) * voxel_radius_, s = std::sin(a) * voxel_radius_;
      float p[3];
      for (int k = 0; k < 3; ++k) p[k] = hit.point[k] + n[k] * 0.05f + u[k] * c + w[k] * s;
      float q[4];
      for (int r = 0; r < 4; ++r) q[r] = vp.at(r, 0) * p[0] + vp.at(r, 1) * p[1] + vp.at(r, 2) * p[2] + vp.at(r, 3);
      if (q[2] < 0 || q[3] <= 1e-6f) { pv = false; continue; }
      const ImVec2 sp(vp_origin_.x + (q[0] / q[3] * 0.5f + 0.5f) * vp_size_.x, vp_origin_.y + (1.f - (q[1] / q[3] * 0.5f + 0.5f)) * vp_size_.y);
      if (pv) dl->AddLine(prev, sp, col, 2.f);
      prev = sp;
      pv = true;
    }
  }
  if (!vstroking_ && have && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (doc_.uid_of(e) != vhist_uid_) { vundo_.clear(); vredo_.clear(); vhist_uid_ = doc_.uid_of(e); }
    vcur_ = VoxelStroke{};
    vstroking_ = true;
  }
  if (vstroking_) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && !looking_) {
      static double last = 0;
      const double now = ImGui::GetTime();
      if (have && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || now - last > 0.12)) {
        last = now;
        float c[3];
        for (int k = 0; k < 3; ++k) c[k] = hit.point[k] + hit.normal[k] * (place ? voxel_radius_ * 0.6f : -0.01f);
        voxel_dab(e, c, place);
      }
    } else {
      if (!vcur_.cells.empty()) { vundo_.push_back(std::move(vcur_)); vredo_.clear(); }
      vcur_ = VoxelStroke{};
      vstroking_ = false;
    }
  }
}

void EditorUi::voxel_panel(Entity e) {
  const terrain::VoxelVolume* vol = voxel_.data(e);
  if (!vol) { ImGui::TextDisabled("Building..."); ImGui::End(); return; }
  ImGui::Text("%u x %u x %u cells, %.2f m, %zu solid%s", vol->nx, vol->ny, vol->nz, vol->voxel, vol->solid_count(), voxel_.edited(e) ? "  - unsaved edits" : "");
  ImGui::BeginDisabled(doc_.locked());
  ImGui::Checkbox("Edit mode", &sculpt_);
  ImGui::SameLine();
  ImGui::TextDisabled("Left drag digs, Shift + drag places. Ctrl+Z undoes strokes.");
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Radius (m)", &voxel_radius_, 0.5f, 20.f, "%.1f");
  static const char* kMats[] = {"Grass", "Dirt", "Stone", "Sand", "Snow", "Wood", "Leaf"};
  ImGui::SetNextItemWidth(220);
  int m = std::clamp(voxel_material_, 1, 7) - 1;
  if (ImGui::Combo("Place material", &m, kMats, 7)) voxel_material_ = m + 1;
  ImGui::EndDisabled();
  if (ImGui::Button("Undo stroke")) voxel_undo();
  ImGui::SameLine();
  if (ImGui::Button("Redo stroke")) voxel_redo();
  ImGui::SameLine();
  ImGui::TextDisabled("%zu stroke(s)", vundo_.size());
  ImGui::SameLine();
  if (ImGui::Button("Save .vox")) save_terrains();
  ImGui::End();
}

// ---- scatter brush ----------------------------------------------------------------------------------------------------------------------
Entity EditorUi::selected_scatter() const {
  const uint64_t u = doc_.primary();
  if (!u) return Entity{};
  const Entity e = doc_.find(u);
  return e.valid() && doc_.world.has<terrain::Scatter>(e) ? e : Entity{};
}

bool EditorUi::scatter_terrain_local(Entity scatter, const float p[3], float* lx, float* lz, float* scale) const {
  const terrain::Scatter* sc = doc_.world.get<terrain::Scatter>(scatter);
  if (!sc) return false;
  Entity te = sc->terrain;
  if (!te.valid() || !doc_.world.alive(te) || !doc_.world.has<Terrain>(te)) {
    te = Entity{};
    doc_.world.each<Terrain>([&](Entity t, Terrain&) { if (!te.valid()) te = t; });
  }
  const WorldMatrix* wm = te.valid() ? doc_.world.get<WorldMatrix>(te) : nullptr;
  if (!wm) return false;
  const Mat4 inv = affine_inverse(wm->m);
  *lx = inv.m[0] * p[0] + inv.m[4] * p[1] + inv.m[8] * p[2] + inv.m[12];
  *lz = inv.m[2] * p[0] + inv.m[6] * p[1] + inv.m[10] * p[2] + inv.m[14];
  const float col[3] = {wm->m.m[0], wm->m.m[1], wm->m.m[2]};
  *scale = std::max(length3(col), 1e-6f);
  return true;
}

bool EditorUi::scatter_dab(Entity e, const float world_point[3], bool erase, float dt) {
  if (!e.valid() || doc_.locked()) return false;
  float lx, lz, sc;
  if (!scatter_terrain_local(e, world_point, &lx, &lz, &sc)) return false;
  if (!scatter_.mask(e) && !scatter_.create_mask(doc_.world, e, &terrain_, false)) return false;   // painting on a scatter without a mask starts from an empty one
  if (doc_.uid_of(e) != shist_uid_) { sundo_.clear(); sredo_.clear(); shist_uid_ = doc_.uid_of(e); }
  MaskSnap before;
  if (!sstroking_) before.v = scatter_.mask(e)->v;
  const bool changed = scatter_.paint_mask(e, lx, lz, brush_.radius / sc, (erase ? -1.f : 1.f) * brush_.strength * dt, brush_.hardness);
  if (changed) doc_.mark_modified();
  if (!sstroking_ && changed) { sundo_.push_back(std::move(before)); sredo_.clear(); }   // a lone dab is a stroke of its own
  return changed;
}

bool EditorUi::scatter_undo() {
  const Entity e = selected_scatter();
  terrain::ScatterMask* m = e.valid() ? scatter_.mask(e) : nullptr;
  if (!m || sundo_.empty() || doc_.uid_of(e) != shist_uid_) return false;
  sredo_.push_back(MaskSnap{m->v});
  m->v = std::move(sundo_.back().v);
  sundo_.pop_back();
  scatter_.mask_changed(e);
  doc_.mark_modified();
  return true;
}

bool EditorUi::scatter_redo() {
  const Entity e = selected_scatter();
  terrain::ScatterMask* m = e.valid() ? scatter_.mask(e) : nullptr;
  if (!m || sredo_.empty() || doc_.uid_of(e) != shist_uid_) return false;
  sundo_.push_back(MaskSnap{m->v});
  m->v = std::move(sredo_.back().v);
  sredo_.pop_back();
  scatter_.mask_changed(e);
  doc_.mark_modified();
  return true;
}

void EditorUi::scatter_viewport(ImDrawList* dl, const ViewSpec& v, Entity e) {
  ImGuiIO& io = ImGui::GetIO();
  terrain::TerrainHit hit;
  bool have = false;
  if (vp_hovered_ && !looking_) {
    Ray ray;
    if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - vp_origin_.x) / vp_size_.x, (io.MousePos.y - vp_origin_.y) / vp_size_.y, &ray)) have = terrain_.raycast(doc_.world, ray.origin, ray.dir, 1e6f, &hit);
  }
  const bool erase = io.KeyShift;
  if (have) {   // brush ring draped over the terrain (green paints, red erases)
    const ImU32 col = erase ? overlay_color(1.f, 0.4f, 0.3f, 0.9f) : overlay_color(0.3f, 1.f, 0.4f, 0.9f);
    const Mat4 vp = v.proj * v.view;
    ImVec2 prev;
    bool pv = false;
    for (int i = 0; i <= 48; ++i) {
      const float a = float(i) / 48.f * 6.2831853f;
      float p[3] = {hit.point[0] + brush_.radius * std::cos(a), 0.f, hit.point[2] + brush_.radius * std::sin(a)};
      float y, n[3];
      if (!terrain_.height_at(doc_.world, p[0], p[2], &y, n)) { pv = false; continue; }
      p[1] = y + 0.05f;
      float c[4];
      for (int r = 0; r < 4; ++r) c[r] = vp.at(r, 0) * p[0] + vp.at(r, 1) * p[1] + vp.at(r, 2) * p[2] + vp.at(r, 3);
      if (c[2] < 0 || c[3] <= 1e-6f) { pv = false; continue; }
      const ImVec2 sp(vp_origin_.x + (c[0] / c[3] * 0.5f + 0.5f) * vp_size_.x, vp_origin_.y + (1.f - (c[1] / c[3] * 0.5f + 0.5f)) * vp_size_.y);
      if (pv) dl->AddLine(prev, sp, col, 2.f);
      prev = sp;
      pv = true;
    }
  }
  if (!sstroking_ && have && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (!scatter_.mask(e)) scatter_.create_mask(doc_.world, e, &terrain_, false);
    if (doc_.uid_of(e) != shist_uid_) { sundo_.clear(); sredo_.clear(); shist_uid_ = doc_.uid_of(e); }
    if (const terrain::ScatterMask* m = scatter_.mask(e)) { scur_.v = m->v; sstroking_ = true; }
  }
  if (sstroking_) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) && !looking_) {
      if (have) scatter_dab(e, hit.point, erase, std::min(io.DeltaTime, 0.1f));
    } else {
      const terrain::ScatterMask* m = scatter_.mask(e);
      if (m && m->v != scur_.v) { sundo_.push_back(std::move(scur_)); sredo_.clear(); }
      scur_ = MaskSnap{};
      sstroking_ = false;
    }
  }
}

void EditorUi::scatter_panel(Entity e) {
  terrain::Scatter* sc = doc_.world.get<terrain::Scatter>(e);
  const terrain::ScatterMask* m = scatter_.mask(e);
  ImGui::Text("Scatter: %u instances%s", scatter_.instance_count(e), scatter_.mask_edited(e) ? "  - unsaved mask" : "");
  if (m) ImGui::Text("Density mask %u x %u%s", m->nx, m->nz, sc && sc->use_mask ? "" : " (off)");
  else ImGui::TextDisabled("No density mask: the rules place instances everywhere they allow.");
  ImGui::BeginDisabled(doc_.locked());
  ImGui::Checkbox("Paint mode", &sculpt_);
  ImGui::SameLine();
  ImGui::TextDisabled("Left drag paints instances in, Shift + drag erases. Ctrl+Z undoes strokes.");
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Radius (m)", &brush_.radius, 0.5f, 200.f, "%.1f", ImGuiSliderFlags_Logarithmic);
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Strength", &brush_.strength, 0.01f, 20.f, "%.2f", ImGuiSliderFlags_Logarithmic);
  ImGui::SetNextItemWidth(220);
  ImGui::SliderFloat("Hardness", &brush_.hardness, 0.f, 1.f, "%.2f");
  if (ImGui::Button("Empty mask")) { scatter_.create_mask(doc_.world, e, &terrain_, false); doc_.mark_modified(); sundo_.clear(); sredo_.clear(); }
  ImGui::SameLine();
  if (ImGui::Button("Full mask")) { scatter_.create_mask(doc_.world, e, &terrain_, true); doc_.mark_modified(); sundo_.clear(); sredo_.clear(); }
  ImGui::SameLine();
  if (m && ImGui::Button("Remove mask")) { scatter_.remove_mask(doc_.world, e); doc_.mark_modified(); sundo_.clear(); sredo_.clear(); }
  ImGui::EndDisabled();
  if (ImGui::Button("Undo stroke")) scatter_undo();
  ImGui::SameLine();
  if (ImGui::Button("Redo stroke")) scatter_redo();
  ImGui::SameLine();
  ImGui::TextDisabled("%zu stroke(s)", sundo_.size());
  ImGui::SameLine();
  if (ImGui::Button("Save mask")) save_terrains();
  ImGui::End();
}

}  // namespace ignis::editor
