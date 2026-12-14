#include "terrain/scatter.h"

#include "terrain/residency.h"

#include "cluster/cluster.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

#include "terrain/voxel.h"
#include "scene/transform.h"

namespace ignis::terrain {

ScatterComponents register_scatter_components(World& world, SceneSchema& schema) {
  ScatterComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Scatter, name)), 1}
  c.scatter = schema.add<Scatter>(world, "Scatter",
                                  {F(terrain, Entity), F(kind, U32), F(count, U32), F(seed, U32), F(layer, I32), F(layer_min, F32), F(min_slope, F32), F(max_slope, F32),
                                   F(min_height, F32), F(max_height, F32), F(size, F32), F(size_variation, F32), F(cell, F32), F(sway, F32), F(clustered, U32),
                                   {"mask", FieldType::String, uint32_t(offsetof(Scatter, mask)), uint32_t(sizeof(Scatter::mask))}, F(use_mask, U32), F(rebuild, U32)});
#undef F
  c.cell = world.component<ScatterCell>();
  return c;
}

namespace {
uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }
uint32_t hash32(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
float rnd(uint32_t& s) { s = hash32(s + 0x9e3779b9U); return float(s & 0xffffffu) / 16777216.f; }
bool same_params(const Scatter& a, const Scatter& b) { Scatter x = a, y = b; x.rebuild = y.rebuild = 0; x.instances = y.instances = 0; x.ready = y.ready = 0; return std::memcmp(&x, &y, sizeof x) == 0; }

struct Builder {
  MeshData* m;
  float ox, oy, oz, size, cy, sy;
  float bmin[3] = {1e30f, 1e30f, 1e30f}, bmax[3] = {-1e30f, -1e30f, -1e30f};
  uint8_t material;
  float phase = 0.f, hmax = 0.f;  // wind: per-instance phase 0..1; height (unit) that has full stiffness weight (0 = rigid)
  uint32_t add(float x, float y, float z, float nx, float ny, float nz) {
    Vertex v{};
    const float px = x * size, py = y * size, pz = z * size;
    v.pos[0] = ox + cy * px + sy * pz; v.pos[1] = oy + py; v.pos[2] = oz - sy * px + cy * pz;
    v.normal[0] = cy * nx + sy * nz; v.normal[1] = ny; v.normal[2] = -sy * nx + cy * nz;
    // uv selects the palette block (flat colour) and carries the wind data: u = phase inside the block, v = stiffness weight (height fraction) of the vertex
    const float stiff = hmax > 0.f ? std::clamp(y / hmax, 0.f, 1.f) : 0.f;
    v.uv[0] = (float(material) * 8.f + 1.f + 6.f * phase) / 64.f;
    v.uv[1] = (0.5f + 7.f * stiff) / 8.f;
    for (int a = 0; a < 3; ++a) { bmin[a] = std::min(bmin[a], v.pos[a]); bmax[a] = std::max(bmax[a], v.pos[a]); }
    m->vertices.push_back(v);
    return uint32_t(m->vertices.size() - 1);
  }
  void tri(uint32_t a, uint32_t b, uint32_t c) { m->indices.push_back(a); m->indices.push_back(b); m->indices.push_back(c); }
  // Cone / cylinder frustum from y0 (radius r0) to y1 (radius r1), n sides, CCW from outside.
  void frustum(float y0, float r0, float y1, float r1, int n, bool cap_bottom) {
    const float slope = (r0 - r1) / std::max(y1 - y0, 1e-4f);
    const float nl = 1.f / std::sqrt(1.f + slope * slope);
    const uint32_t base = uint32_t(m->vertices.size());
    for (int i = 0; i <= n; ++i) {
      const float a = 6.2831853f * float(i) / float(n), c = std::cos(a), s = std::sin(a);
      add(r0 * c, y0, r0 * s, c * nl, slope * nl, s * nl);
      add(r1 * c, y1, r1 * s, c * nl, slope * nl, s * nl);
    }
    for (int i = 0; i < n; ++i) {
      const uint32_t a = base + uint32_t(i) * 2, b = a + 1, c = a + 2, d = a + 3;
      tri(a, c, b); tri(b, c, d);  // x = cos, z = sin: counter-clockwise seen from outside
    }
    if (cap_bottom) {
      const uint32_t centre = add(0, y0, 0, 0, -1, 0), first = uint32_t(m->vertices.size());
      for (int i = 0; i <= n; ++i) { const float a = 6.2831853f * float(i) / float(n); add(r0 * std::cos(a), y0, r0 * std::sin(a), 0, -1, 0); }
      for (int i = 0; i < n; ++i) tri(centre, first + uint32_t(i), first + uint32_t(i) + 1);
    }
  }
  // Lat-long ellipsoid, hashed radial noise `rough` for rocks.
  void blob(float cx, float cyy, float cz, float rx, float ry, float rz, int lon, int lat, float rough, uint32_t seed) {
    const uint32_t base = uint32_t(m->vertices.size());
    for (int j = 0; j <= lat; ++j) {
      const float t = 3.14159265f * float(j) / float(lat), st = std::sin(t), ct = std::cos(t);
      for (int i = 0; i <= lon; ++i) {
        const float a = 6.2831853f * float(i) / float(lon), ca = std::cos(a), sa = std::sin(a);
        uint32_t h = hash32(seed + uint32_t(j) * 977u + uint32_t(i % lon) * 131u);
        const float k = 1.f + rough * (float(h & 0xffffu) / 65535.f - 0.5f) * (j == 0 || j == lat ? 0.f : 1.f);
        const float nx = st * ca, ny = ct, nz = st * sa;
        add(cx + rx * k * nx, cyy + ry * k * ny, cz + rz * k * nz, nx / std::max(rx, 1e-3f), ny / std::max(ry, 1e-3f), nz / std::max(rz, 1e-3f));
      }
    }
    for (int j = 0; j < lat; ++j)
      for (int i = 0; i < lon; ++i) {
        const uint32_t a = base + uint32_t(j * (lon + 1) + i), b = a + 1, c = a + uint32_t(lon + 1), d = c + 1;
        tri(a, b, c); tri(b, d, c);
      }
  }
};
}  // namespace

void append_scatter_model(MeshData* out, ScatterKind kind, float x, float y, float z, float size, float yaw, uint32_t seed) {
  Builder b{out, x, y, z, size, std::cos(yaw), std::sin(yaw), 0, kVoxelWood};
  auto mat = [&](uint8_t m) { b.material = m; };
  b.phase = float(hash32(seed * 2654435761u + 77u) & 0xffffu) / 65535.f;
  b.hmax = kind == ScatterKind::Rock ? 0.f : kind == ScatterKind::Bush ? 0.6f : 1.f;
  switch (kind) {
    case ScatterKind::Conifer:
      mat(kVoxelWood); b.frustum(0.f, 0.05f, 0.30f, 0.04f, 6, false);
      mat(kVoxelLeaf);
      b.frustum(0.18f, 0.30f, 0.52f, 0.12f, 8, true);
      b.frustum(0.40f, 0.24f, 0.74f, 0.08f, 8, true);
      b.frustum(0.62f, 0.17f, 1.00f, 0.0f, 8, true);
      break;
    case ScatterKind::Broadleaf:
      mat(kVoxelWood); b.frustum(0.f, 0.07f, 0.55f, 0.05f, 6, false);
      mat(kVoxelGrass); b.blob(0.f, 0.72f, 0.f, 0.34f, 0.30f, 0.34f, 9, 6, 0.25f, seed);
      break;
    case ScatterKind::Rock:
      mat(kVoxelStone); b.blob(0.f, 0.22f, 0.f, 0.5f, 0.32f, 0.42f, 8, 5, 0.45f, seed);
      break;
    case ScatterKind::Bush:
      mat(kVoxelLeaf); b.blob(0.f, 0.28f, 0.f, 0.45f, 0.30f, 0.45f, 8, 5, 0.3f, seed);
      break;
  }
  (void)b.bmin;
}

uint32_t ScatterSystem::instance_count(Entity e) const {
  auto it = inst_.find(key_of(e));
  return it == inst_.end() ? 0u : it->second->placed;
}

void ScatterSystem::clear_cells(World& world, SceneAssets& assets, Instance& in) {
  for (uint32_t id : in.meshes) if (id < assets.meshes.size()) assets.meshes[id] = MeshData{};
  for (Entity c : in.cells) if (world.alive(c)) world.destroy(c);
  in.meshes.clear();
  in.cells.clear();
  in.spots.clear();
  in.bounds.clear();
  in.free_ids.clear();
}

void ScatterSystem::bake_cell(World& world, SceneAssets& assets, Instance& in, size_t c) {
  const Scatter& p = in.params;
  MeshData m;
  for (const Instance::Spot& sp : in.spots[c]) append_scatter_model(&m, ScatterKind(std::min(p.kind, 3u)), sp.x, sp.y, sp.z, sp.size, sp.yaw, sp.seed);
  if (m.indices.empty()) return;
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  sm.material = in.material;
  for (int a = 0; a < 3; ++a) { sm.bmin[a] = 1e30f; sm.bmax[a] = -1e30f; }
  for (const Vertex& v : m.vertices) for (int a = 0; a < 3; ++a) { sm.bmin[a] = std::min(sm.bmin[a], v.pos[a]); sm.bmax[a] = std::max(sm.bmax[a], v.pos[a]); }
  m.submeshes.push_back(sm);
  if (p.clustered) cluster::clusterize(&m);
  uint32_t id = ~0u;
  while (!in.free_ids.empty() && id == ~0u) { const uint32_t f = in.free_ids.back(); in.free_ids.pop_back(); if (f < assets.meshes.size()) id = f; }
  if (id == ~0u) {
    assets.meshes.push_back(std::move(m));
    id = uint32_t(assets.meshes.size() - 1);
  } else {   // a slot emptied earlier: rewritten in place (revisions bumped, so renderers re-create the buffers)
    const uint32_t rev = assets.meshes[id].revision + 1, lrev = assets.meshes[id].layout_revision + 1;
    assets.meshes[id] = std::move(m);
    assets.meshes[id].revision = rev;
    assets.meshes[id].layout_revision = lrev;
  }
  in.meshes[c] = id;
  if (MeshRenderer* mr = world.get<MeshRenderer>(in.cells[c])) mr->mesh = id;
}

void ScatterSystem::free_cell(World& world, SceneAssets& assets, Instance& in, size_t c) {
  const uint32_t id = in.meshes[c];
  if (id >= assets.meshes.size()) return;
  const uint32_t rev = assets.meshes[id].revision + 1, lrev = assets.meshes[id].layout_revision + 1;
  assets.meshes[id] = MeshData{};
  assets.meshes[id].revision = rev;
  assets.meshes[id].layout_revision = lrev;
  in.free_ids.push_back(id);
  in.meshes[c] = ~0u;
  if (world.alive(in.cells[c])) if (MeshRenderer* mr = world.get<MeshRenderer>(in.cells[c])) mr->mesh = kNoAsset;
}

uint32_t ScatterSystem::resident_cells() const {
  uint32_t n = 0;
  for (const auto& kv : inst_) for (uint32_t id : kv.second->meshes) if (id != ~0u) ++n;
  return n;
}

void ScatterSystem::place(World& world, SceneAssets& assets, const TerrainSystem* terrain, Instance& in) {
  clear_cells(world, assets, in);
  in.placed = 0;
  if (in.base_mesh == ~size_t(0)) { in.base_mesh = assets.meshes.size(); in.base_material = assets.materials.size(); in.base_texture = assets.textures.size(); }
  if (in.material == kNoAsset) {
    assets.textures.push_back(make_voxel_palette());
    in.texture = uint32_t(assets.textures.size() - 1);
    MaterialData mat;
    mat.roughness = 0.9f; mat.metallic = 0.f; mat.wrap = WrapMode::Clamp; mat.texture = int(in.texture);
    assets.materials.push_back(mat);
    in.material = uint32_t(assets.materials.size() - 1);
  }
  assets.materials[in.material].wind_strength = in.params.sway >= 0.f ? in.params.sway
      : in.params.kind == uint32_t(ScatterKind::Rock) ? 0.f : in.params.kind == uint32_t(ScatterKind::Bush) ? 0.08f : in.params.kind == uint32_t(ScatterKind::Broadleaf) ? 0.06f : 0.045f;
  const Scatter& p = in.params;
  Entity te = p.terrain;
  if (!te.valid() || !world.alive(te) || !world.has<Terrain>(te)) { te = Entity{}; world.each<Terrain>([&](Entity e, Terrain&) { if (!te.valid()) te = e; }); }
  const TerrainData* d = terrain && te.valid() ? terrain->data(te) : nullptr;
  if (!d || !d->hf.valid()) return;
  const Heightfield& hf = d->hf;
  // values straight from a scene file: a NaN or tiny cell, or an absurd count, must not hang or blow up (at most 4096 x 4096 cells, kMaxScatterCount candidates)
  float cell = std::isfinite(p.cell) ? std::max(p.cell, 4.f) : 48.f;
  cell = std::max(cell, std::max(hf.extent_x(), hf.extent_z()) / 4096.f);
  const uint32_t count = std::min(p.count, kMaxScatterCount);
  const int ncx = std::max(1, int(std::ceil(hf.extent_x() / cell))), ncz = std::max(1, int(std::ceil(hf.extent_z() / cell)));
  std::map<int, std::vector<Instance::Spot>> cells;  // key = cz * ncx + cx
  uint32_t s = hash32(p.seed * 2654435761u + 7u);
  const float cos_max = std::cos(std::clamp(p.max_slope, 0.f, 90.f) * 3.14159265f / 180.f), cos_min = std::cos(std::clamp(p.min_slope, 0.f, 90.f) * 3.14159265f / 180.f);
  const bool use_mask = p.use_mask && in.mask.valid();
  for (uint32_t i = 0; i < count; ++i) {
    const float x = rnd(s) * hf.extent_x(), z = rnd(s) * hf.extent_z(), r_size = rnd(s), r_yaw = rnd(s), r_gate = rnd(s);  // always draw the same numbers per candidate
    const float y = hf.height_at(x, z);
    if (y < p.min_height || y > p.max_height) continue;
    float n[3];
    hf.normal_at(x, z, n);
    if (n[1] > cos_min + 1e-6f || n[1] < cos_max - 1e-6f) continue;  // slope outside [min, max]
    if (p.layer >= 0 && p.layer < int(kTerrainLayers)) {
      float w[kTerrainLayers];
      d->splat_at(x, z, w);
      if (w[p.layer] < p.layer_min) continue;
    }
    if (use_mask && r_gate >= in.mask.sample(x, z)) continue;   // hand-painted density
    const float size = p.size * (1.f + p.size_variation * (r_size * 2.f - 1.f));
    const int cx = std::min(int(x / cell), ncx - 1), cz = std::min(int(z / cell), ncz - 1);
    cells[cz * ncx + cx].push_back({x, y - 0.05f * size, z, size, r_yaw * 6.2831853f, hash32(i + p.seed)});
    ++in.placed;
  }
  for (auto& kv : cells) {
    MeshRenderer mr;
    mr.mesh = kNoAsset;
    mr.material = in.material;
    Name nm;
    std::snprintf(nm.text, sizeof nm.text, "scatter cell %d,%d", kv.first % ncx, kv.first / ncx);
    const int cx = kv.first % ncx, cz = kv.first / ncx;
    in.cells.push_back(world.create(Transform{}, Parent{te}, mr, nm, ScatterCell{in.entity, cx, cz}));
    in.meshes.push_back(~0u);
    in.spots.push_back(std::move(kv.second));
    const float b[4] = {float(cx) * cell, float(cz) * cell, float(cx + 1) * cell, float(cz + 1) * cell};
    in.bounds.insert(in.bounds.end(), b, b + 4);
  }
  if (radius_ <= 0.f || !has_cam_)   // no residency limit: bake everything now; otherwise update() bakes the cells near the camera
    for (size_t c = 0; c < in.cells.size(); ++c) bake_cell(world, assets, in, c);
  in.terrain_revs = {d->hf.revision, d->splat_revision};
  in.built = true;
  if (Scatter* live = world.get<Scatter>(in.entity)) { live->instances = in.placed; live->ready = 1; live->rebuild = 0; }
}

bool ScatterSystem::update(World& world, SceneAssets& assets, const TerrainSystem* terrain, float dt) {
  bool changed = false;
  std::vector<Entity> live;
  world.each<Scatter>([&](Entity e, Scatter&) { live.push_back(e); });
  for (auto it = inst_.begin(); it != inst_.end();) {
    Instance& in = *it->second;
    if (!world.alive(in.entity) || !world.has<Scatter>(in.entity)) { clear_cells(world, assets, in); it = inst_.erase(it); }
    else ++it;
  }
  for (Entity e : live) {
    Scatter* sp = world.get<Scatter>(e);
    std::unique_ptr<Instance>& slot = inst_[key_of(e)];
    if (!slot) { slot = std::make_unique<Instance>(); slot->entity = e; }
    Instance& in = *slot;
    // wait for the terrain (and its matrices: the cells are its children)
    Entity te = sp->terrain;
    if (!te.valid() || !world.alive(te) || !world.has<Terrain>(te)) { te = Entity{}; world.each<Terrain>([&](Entity t, Terrain&) { if (!te.valid()) te = t; }); }
    const TerrainData* d = terrain && te.valid() ? terrain->data(te) : nullptr;
    if (!d) continue;
    if (sp->use_mask && sp->mask[0] && in.mask_loaded != sp->mask) {   // a mask file named by the component: load it (a missing one leaves the mask as it is)
      std::string err;
      ScatterMask m;
      in.mask_loaded = sp->mask;
      if (load_scatter_mask(&m, resolve(sp->mask), &err)) { m.revision = in.mask.revision + 1; in.mask = std::move(m); in.mask_edited = false; in.pending = true; in.quiet = 1e9f; }
    }
    const std::vector<uint32_t> revs = {d->hf.revision, d->splat_revision};
    if (!in.built || in.detached || sp->rebuild || !same_params(*sp, in.params)) { in.params = *sp; in.params.instances = 0; in.pending = true; in.quiet = 1e9f; }
    else if (revs != in.terrain_revs) { in.pending = true; in.quiet = 0.f; }
    if (in.pending) {
      in.quiet += dt;
      if (in.quiet >= 0.35f || !in.built) {  // sculpting: wait until it has been quiet for a moment
        in.params = *sp;
        place(world, assets, terrain, in);
        in.pending = false;
        in.detached = false;
        changed = true;
      }
    }
    if (radius_ > 0.f && has_cam_ && in.built && in.spots.size() == in.cells.size()) {   // bake the cells near the camera, give back the far ones
      Mat4 wm;
      if (const WorldMatrix* w = world.get<WorldMatrix>(te)) wm = w->m; else if (const Transform* t = world.get<Transform>(te)) wm = compose(*t);
      const Mat4 inv = affine_inverse(wm);
      float lc[3];
      for (int r = 0; r < 3; ++r) lc[r] = inv.m[r] * cam_[0] + inv.m[4 + r] * cam_[1] + inv.m[8 + r] * cam_[2] + inv.m[12 + r];
      const float sc = std::max(std::sqrt(wm.m[0] * wm.m[0] + wm.m[1] * wm.m[1] + wm.m[2] * wm.m[2]), 1e-6f);
      const float lr = radius_ / sc;
      float ld[3] = {0, 0, 0};
      if (has_view_)   // the view direction in the scatter's space (rotation / scale only matter for the sign)
        for (int r = 0; r < 3; ++r) ld[r] = inv.m[r] * view_[0] + inv.m[4 + r] * view_[1] + inv.m[8 + r] * view_[2];
      for (size_t c = 0; c < in.cells.size(); ++c) {
        const float* b = &in.bounds[c * 4];
        const float dx = lc[0] < b[0] ? b[0] - lc[0] : (lc[0] > b[2] ? lc[0] - b[2] : 0.f), dz = lc[2] < b[1] ? b[1] - lc[2] : (lc[2] > b[3] ? lc[2] - b[3] : 0.f);
        const float d2 = dx * dx + dz * dz;
        const float lo[3] = {b[0], lc[1], b[1]}, hi[3] = {b[2], lc[1], b[3]};
        const float rr = has_view_ && box_behind(lo, hi, lc, ld) ? lr * behind_scale_ : lr;   // cells behind the camera are given back sooner
        if (in.meshes[c] == ~0u && d2 <= rr * rr) { bake_cell(world, assets, in, c); changed |= in.meshes[c] != ~0u; }
        else if (in.meshes[c] != ~0u && d2 > rr * rr * hysteresis_ * hysteresis_) { free_cell(world, assets, in, c); changed = true; }
      }
    } else if (radius_ <= 0.f && in.built && in.spots.size() == in.cells.size()) {   // limit lifted: everything back
      for (size_t c = 0; c < in.cells.size(); ++c)
        if (in.meshes[c] == ~0u && !in.spots[c].empty()) { bake_cell(world, assets, in, c); changed |= in.meshes[c] != ~0u; }
    }
  }
  return changed;
}

std::string ScatterSystem::resolve(const std::string& f) const {
  if (f.empty() || base_dir_.empty()) return f;
  const bool absolute = f[0] == '/' || f[0] == '\\' || (f.size() > 1 && f[1] == ':');
  return absolute ? f : base_dir_ + "/" + f;
}

ScatterSystem::Instance* ScatterSystem::find(Entity e) const {
  auto it = inst_.find(key_of(e));
  return it == inst_.end() ? nullptr : it->second.get();
}

const ScatterMask* ScatterSystem::mask(Entity e) const { const Instance* in = find(e); return in && in->mask.valid() ? &in->mask : nullptr; }
ScatterMask* ScatterSystem::mask(Entity e) { Instance* in = find(e); return in && in->mask.valid() ? &in->mask : nullptr; }
bool ScatterSystem::mask_edited(Entity e) const { const Instance* in = find(e); return in && in->mask_edited; }

bool ScatterSystem::create_mask(World& world, Entity e, const TerrainSystem* terrain, bool filled) {
  Instance* in = find(e);
  Scatter* sp = world.get<Scatter>(e);
  if (!in || !sp || !terrain) return false;
  Entity te = sp->terrain;
  if (!te.valid() || !world.alive(te) || !world.has<Terrain>(te)) { te = Entity{}; world.each<Terrain>([&](Entity t, Terrain&) { if (!te.valid()) te = t; }); }
  const TerrainData* d = te.valid() ? terrain->data(te) : nullptr;
  if (!d || !d->hf.valid()) return false;
  const float ex = d->hf.extent_x(), ez = d->hf.extent_z();
  const uint32_t n = std::clamp(uint32_t(std::max(ex, ez) / 4.f), 32u, 512u);
  in->mask.reset(std::max(2u, uint32_t(std::lround(float(n) * ex / std::max(ex, ez)))), std::max(2u, uint32_t(std::lround(float(n) * ez / std::max(ex, ez)))), ex, ez, filled);
  in->mask_edited = true;
  in->mask_loaded.clear();
  sp->use_mask = 1;
  sp->mask[0] = 0;   // an unsaved mask: the file name is filled in when the project is saved
  in->pending = true; in->quiet = 1e9f;
  return true;
}

void ScatterSystem::remove_mask(World& world, Entity e) {
  Instance* in = find(e);
  if (Scatter* sp = world.get<Scatter>(e)) { sp->use_mask = 0; sp->mask[0] = 0; }
  if (!in) return;
  in->mask = ScatterMask{};
  in->mask_loaded.clear();
  in->mask_edited = false;
  in->pending = true; in->quiet = 1e9f;
}

bool ScatterSystem::paint_mask(Entity e, float x, float z, float radius, float amount, float hardness) {
  Instance* in = find(e);
  if (!in || !in->mask.valid()) return false;
  if (!in->mask.paint(x, z, radius, amount, hardness)) return false;
  in->mask_edited = true;
  in->pending = true; in->quiet = 0.f;
  return true;
}

void ScatterSystem::mask_changed(Entity e) {
  Instance* in = find(e);
  if (!in) return;
  ++in->mask.revision;
  in->mask_edited = true;
  in->pending = true; in->quiet = 0.f;
}

bool ScatterSystem::save_mask(Entity e, const std::string& path, std::string* err) {
  Instance* in = find(e);
  if (!in || !in->mask.valid()) { if (err) *err = "no mask"; return false; }
  if (!save_scatter_mask(in->mask, resolve(path), err)) return false;
  in->mask_edited = false;
  in->mask_loaded = path;
  return true;
}

float ScatterMask::sample(float x, float z) const {
  if (!valid()) return 1.f;
  const float fx = std::clamp(x / std::max(ex, 1e-6f), 0.f, 1.f) * float(nx - 1), fz = std::clamp(z / std::max(ez, 1e-6f), 0.f, 1.f) * float(nz - 1);
  const uint32_t x0 = std::min(uint32_t(fx), nx - 2), z0 = std::min(uint32_t(fz), nz - 2);
  const float tx = fx - float(x0), tz = fz - float(z0);
  auto at = [&](uint32_t i, uint32_t j) { return float(v[size_t(j) * nx + i]) / 255.f; };
  return (at(x0, z0) * (1.f - tx) + at(x0 + 1, z0) * tx) * (1.f - tz) + (at(x0, z0 + 1) * (1.f - tx) + at(x0 + 1, z0 + 1) * tx) * tz;
}

bool ScatterMask::paint(float x, float z, float radius, float amount, float hardness) {
  if (!valid() || radius <= 0.f) return false;
  const float sx = ex / float(nx - 1), sz = ez / float(nz - 1);
  const int i0 = std::max(0, int(std::floor((x - radius) / sx))), i1 = std::min(int(nx) - 1, int(std::ceil((x + radius) / sx)));
  const int j0 = std::max(0, int(std::floor((z - radius) / sz))), j1 = std::min(int(nz) - 1, int(std::ceil((z + radius) / sz)));
  const float h = std::clamp(hardness, 0.f, 0.999f);
  bool changed = false;
  for (int j = j0; j <= j1; ++j)
    for (int i = i0; i <= i1; ++i) {
      const float d = std::sqrt((float(i) * sx - x) * (float(i) * sx - x) + (float(j) * sz - z) * (float(j) * sz - z));
      if (d >= radius) continue;
      float w = 1.f;
      if (d > h * radius) { const float t = 1.f - (d - h * radius) / ((1.f - h) * radius); w = t * t * (3.f - 2.f * t); }
      uint8_t& c = v[size_t(j) * nx + size_t(i)];
      const int nv = std::clamp(int(std::lround(float(c) + amount * w * 255.f)), 0, 255);
      if (nv != c) { c = uint8_t(nv); changed = true; }
    }
  if (changed) ++revision;
  return changed;
}

bool save_scatter_mask(const ScatterMask& m, const std::string& path, std::string* err) {
  if (!m.valid()) { if (err) *err = "empty mask"; return false; }
  std::ofstream f(path, std::ios::binary);
  if (!f) { if (err) *err = "cannot write " + path; return false; }
  const uint32_t head[3] = {1, m.nx, m.nz};
  const float ext[2] = {m.ex, m.ez};
  f.write("ISMK", 4);
  f.write(reinterpret_cast<const char*>(head), sizeof head);
  f.write(reinterpret_cast<const char*>(ext), sizeof ext);
  f.write(reinterpret_cast<const char*>(m.v.data()), std::streamsize(m.v.size()));
  if (!f) { if (err) *err = "write failed: " + path; return false; }
  return true;
}

bool load_scatter_mask(ScatterMask* m, const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (err) *err = "cannot open " + path; return false; }
  char magic[4];
  uint32_t head[3];
  float ext[2];
  f.read(magic, 4); f.read(reinterpret_cast<char*>(head), sizeof head); f.read(reinterpret_cast<char*>(ext), sizeof ext);
  if (!f || std::memcmp(magic, "ISMK", 4) != 0 || head[0] != 1 || head[1] < 2 || head[2] < 2 || head[1] > 4096 || head[2] > 4096) { if (err) *err = path + ": not a scatter mask"; return false; }
  if (!(ext[0] > 0.f) || !(ext[1] > 0.f) || !std::isfinite(ext[0]) || !std::isfinite(ext[1])) { if (err) *err = path + ": bad extent"; return false; }
  f.seekg(0, std::ios::end);
  if (uint64_t(f.tellg()) != 24 + uint64_t(head[1]) * head[2]) { if (err) *err = path + ": wrong size"; return false; }   // check before allocating
  f.seekg(24);
  ScatterMask r;
  r.nx = head[1]; r.nz = head[2]; r.ex = ext[0]; r.ez = ext[1];
  r.v.resize(size_t(r.nx) * r.nz);
  f.read(reinterpret_cast<char*>(r.v.data()), std::streamsize(r.v.size()));
  if (!f) { if (err) *err = path + ": truncated"; return false; }
  r.revision = 1;
  *m = std::move(r);
  return true;
}

void ScatterSystem::detach(World& world, SceneAssets& assets) {
  size_t m = ~size_t(0), mat = ~size_t(0), tex = ~size_t(0);
  for (auto& kv : inst_) {
    Instance& in = *kv.second;
    for (Entity c : in.cells) if (world.alive(c)) world.destroy(c);
    in.cells.clear(); in.meshes.clear(); in.spots.clear(); in.bounds.clear(); in.free_ids.clear();
    if (in.base_mesh != ~size_t(0)) { m = std::min(m, in.base_mesh); mat = std::min(mat, in.base_material); tex = std::min(tex, in.base_texture); }
    in.material = in.texture = kNoAsset;
    in.base_mesh = in.base_material = in.base_texture = ~size_t(0);
    in.detached = true;
    in.built = false;
    in.pending = true;
  }
  if (m != ~size_t(0) && m <= assets.meshes.size()) assets.meshes.resize(m);
  if (mat != ~size_t(0) && mat <= assets.materials.size()) assets.materials.resize(mat);
  if (tex != ~size_t(0) && tex <= assets.textures.size()) assets.textures.resize(tex);
}

}  // namespace ignis::terrain
