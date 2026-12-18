#include "terrain/terrain_scene.h"

#include <chrono>

#include "cluster/cluster.h"
#include "terrain/height_tiles.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace ignis::terrain {

static_assert(sizeof(Terrain) % 4 == 0 && std::is_trivially_copyable_v<Terrain>);

TerrainComponents register_terrain_components(World& world, SceneSchema& schema) {
  TerrainComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Terrain, name)), 1}
#define FN(name, type, n) {#name, FieldType::type, uint32_t(offsetof(Terrain, name)), n}
  c.terrain = schema.add<Terrain>(world, "Terrain",
                                  {{"heightmap", FieldType::String, uint32_t(offsetof(Terrain, heightmap)), uint32_t(sizeof(Terrain::heightmap))},
                                   {"splatmap", FieldType::String, uint32_t(offsetof(Terrain, splatmap)), uint32_t(sizeof(Terrain::splatmap))},
                                   {"height_tiles", FieldType::String, uint32_t(offsetof(Terrain, height_tiles)), uint32_t(sizeof(Terrain::height_tiles))},
                                   F(samples_x, U32), F(samples_z, U32), F(cell, F32), F(height_scale, F32), F(height_base, F32),
                                   F(seed, U32), F(frequency, F32), F(octaves, U32), F(lacunarity, F32), F(gain, F32), F(amplitude, F32), F(offset, F32), F(ridged, U32),
                                   F(chunk_cells, U32), F(max_lod, U32), F(lod_error_px, F32), F(clustered, U32), F(cluster_pixels, F32),
                                   F(texture_size, U32), FN(layer_color, F32, 12), FN(layer_detail, F32, 4), FN(layer_scale, F32, 4), F(roughness, F32), F(detail_strength, F32), F(detail_scale, F32),
                                   F(rock_start, F32), F(rock_full, F32), F(sand_height, F32), F(sand_blend, F32), F(snow_height, F32), F(snow_blend, F32),
                                   F(collide, U32), F(rebuild, U32)});
#undef F
#undef FN
  c.chunk = world.component<TerrainChunk>();
  {
    std::vector<FieldDesc> f = {{"count", FieldType::U32, uint32_t(offsetof(TerrainLayers, count)), 1}};
    for (uint32_t l = 0; l < kMaxTerrainLayers; ++l) {
      f.push_back({"albedo" + std::to_string(l), FieldType::String, uint32_t(offsetof(TerrainLayers, albedo) + l * sizeof(TerrainLayers::albedo[0])), uint32_t(sizeof(TerrainLayers::albedo[0]))});
      f.push_back({"normal" + std::to_string(l), FieldType::String, uint32_t(offsetof(TerrainLayers, normal) + l * sizeof(TerrainLayers::normal[0])), uint32_t(sizeof(TerrainLayers::normal[0]))});
    }
    f.push_back({"tile", FieldType::F32, uint32_t(offsetof(TerrainLayers, tile)), kMaxTerrainLayers});
    f.push_back({"normal_strength", FieldType::F32, uint32_t(offsetof(TerrainLayers, normal_strength)), kMaxTerrainLayers});
    f.push_back({"color", FieldType::F32, uint32_t(offsetof(TerrainLayers, color)), kMaxTerrainLayers * 3});
    c.layers = schema.add<TerrainLayers>(world, "TerrainLayers", f);
  }
  return c;
}

namespace {
double now_seconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count() + 1.0;  // (+1: never 0, 0 means "clean")
}
uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }

Terrain comparable(const Terrain& t) {  // the parameters that matter: state / one-shot flags zeroed
  Terrain c = t;
  c.rebuild = 0; c.chunks = 0; c.ready = 0; c.collide = 0;
  return c;
}
bool same(const Terrain& a, const Terrain& b) { return std::memcmp(&a, &b, sizeof(Terrain)) == 0; }
bool layers_changed(const TerrainLayers& built, const TerrainLayers* live) {   // built.count 0 = none
  if (!live || live->count == 0) return built.count != 0;
  return std::memcmp(&built, live, sizeof(TerrainLayers)) != 0;
}
// Only what changes the grid or its chunking; colours, thresholds and the level-of-detail tolerance leave the heights (and any sculpting) alone.
Terrain geometry_of(const Terrain& t) {
  Terrain c = comparable(t);
  std::memset(c.layer_color, 0, sizeof c.layer_color);
  std::memset(c.layer_detail, 0, sizeof c.layer_detail);
  std::memset(c.layer_scale, 0, sizeof c.layer_scale);
  c.roughness = 0; c.detail_strength = c.detail_scale = 0; c.rock_start = c.rock_full = c.sand_height = c.sand_blend = c.snow_height = c.snow_blend = 0; c.lod_error_px = 0; c.clustered = 0; c.cluster_pixels = 0;
  return c;
}

float scale_of(const Mat4& m) { return std::sqrt(m.m[0] * m.m[0] + m.m[1] * m.m[1] + m.m[2] * m.m[2]); }
}  // namespace

TerrainSystem::Instance* TerrainSystem::find(Entity e) {
  auto it = inst_.find(key_of(e));
  return it == inst_.end() ? nullptr : it->second.get();
}
const TerrainSystem::Instance* TerrainSystem::find(Entity e) const {
  auto it = inst_.find(key_of(e));
  return it == inst_.end() ? nullptr : it->second.get();
}
const TerrainData* TerrainSystem::data(Entity e) const { const Instance* i = find(e); return i && !i->failed ? &i->data : nullptr; }
TerrainData* TerrainSystem::data(Entity e) { Instance* i = find(e); return i && !i->failed ? &i->data : nullptr; }

void TerrainSystem::destroy_chunks(World& world, Instance& in) {
  for (Entity c : in.chunks) if (world.alive(c)) world.destroy(c);
  in.chunks.clear();
  in.infos.clear();
  in.mesh.clear();
  in.used.clear();
  in.free_ids.clear();
  in.cl_dirty.clear();
}

void TerrainSystem::release(SceneAssets& assets, Instance& in) {
  for (int32_t id : in.mesh) if (id >= 0 && size_t(id) < assets.meshes.size()) assets.meshes[size_t(id)] = MeshData{};  // free the CPU copy (a renderer keeps its upload; nothing draws it)
}

std::string TerrainSystem::resolve(const char* path) const {
  if (!path[0]) return {};
  const bool absolute = path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
  if (absolute || base_dir_.empty()) return path;
  return base_dir_ + "/" + path;
}

void TerrainSystem::build(World& world, SceneAssets& assets, Instance& in, const Terrain& params, bool keep_data) {
  release(assets, in);
  destroy_chunks(world, in);
  in.params = comparable(params);
  in.failed = false;
  in.detached = false;
  if (in.base_mesh == ~size_t(0)) { in.base_mesh = assets.meshes.size(); in.base_material = assets.materials.size(); in.base_texture = assets.textures.size(); }
  if (!keep_data) {
    in.edited = false;
    in.dirty_h = in.dirty_s = DirtyRect{};
    in.splat_painted = params.splatmap[0] != 0 || params.height_tiles[0] != 0;   // a paged terrain has no dense splat map to regenerate
    std::string err;
    Terrain resolved = params;
    std::snprintf(resolved.heightmap, sizeof resolved.heightmap, "%s", resolve(params.heightmap).c_str());
    std::snprintf(resolved.splatmap, sizeof resolved.splatmap, "%s", resolve(params.splatmap).c_str());
    std::snprintf(resolved.height_tiles, sizeof resolved.height_tiles, "%s", resolve(params.height_tiles).c_str());
    if (!build_terrain_data(resolved, &in.data, &err)) {
      std::fprintf(stderr, "terrain: %s\n", err.c_str());
      in.failed = true;
      return;
    }
  }
  Terrain p = params;
  p.chunk_cells = std::clamp(p.chunk_cells, 4u, 256u);
  in.grid = make_chunk_grid(in.data.hf, p.chunk_cells);
  in.infos.resize(in.grid.count());
  in.mesh.assign(size_t(in.grid.count()) * 16, -1);
  in.used.assign(in.mesh.size(), 0);
  in.free_ids.clear();
  in.cl_dirty.assign(in.grid.count(), 0.0);
  in.chunks.reserve(in.grid.count());

  bool appended = false;
  in.texture = kNoAsset;
  if (keep_data) in.material = kNoAsset;
  rebake(assets, in, &appended);
  if (in.material == kNoAsset || in.material >= assets.materials.size()) {
    MaterialData mat;
    mat.roughness = params.roughness;
    mat.metallic = 0.f;
    mat.wrap = WrapMode::Clamp;
    assets.materials.push_back(mat);
    in.material = uint32_t(assets.materials.size() - 1);
  }
  assets.materials[in.material].texture = int(in.texture);
  assets.materials[in.material].roughness = params.roughness;
  assets.textures.push_back(make_detail_texture(256));
  in.detail_tex = uint32_t(assets.textures.size() - 1);
  assets.textures.push_back(make_splat_texture(in.data));
  in.splat_tex = uint32_t(assets.textures.size() - 1);
  assets.materials[in.material].detail_texture = int(in.detail_tex);
  assets.materials[in.material].splat_texture = int(in.splat_tex);
  assets.materials[in.material].detail_scale = params.detail_scale;
  assets.materials[in.material].detail_strength = params.detail_strength;
  apply_layers(assets, in, world.get<TerrainLayers>(in.entity));

  const float cell = in.data.hf.cell();
  for (uint32_t cz = 0; cz < in.grid.chunks_z; ++cz)
    for (uint32_t cx = 0; cx < in.grid.chunks_x; ++cx) {
      in.infos[size_t(cz) * in.grid.chunks_x + cx] = analyze_chunk(in.data.hf, in.grid, cx, cz, p.max_lod);
      Transform t;
      t.position[0] = float(cx * in.grid.chunk_cells) * cell;
      t.position[2] = float(cz * in.grid.chunk_cells) * cell;
      Name n;
      std::snprintf(n.text, sizeof n.text, "terrain chunk %u,%u", cx, cz);
      TerrainChunk tc;
      tc.terrain = in.entity;
      tc.cx = cx; tc.cz = cz; tc.lod = ~0u;
      MeshRenderer mr;
      mr.mesh = kNoAsset;
      mr.material = in.material;
      in.chunks.push_back(world.create(t, Parent{in.entity}, mr, n, tc));
    }
  in.built_hf_revision = in.data.hf.revision;
  in.built_splat_revision = in.data.splat_revision;
  in.physics_dirty = true;
  if (Terrain* live = world.get<Terrain>(in.entity)) { live->chunks = in.grid.count(); live->ready = 1; live->rebuild = 0; }
}

// Texture layers: loads / generates each layer's albedo and normal texture, adds the second splat plane and points the material at them.
void TerrainSystem::apply_layers(SceneAssets& assets, Instance& in, const TerrainLayers* layers) {
  in.layers = TerrainLayers{};
  in.layers.count = 0;
  in.splat2_tex = kNoAsset;
  if (in.material == kNoAsset || in.material >= assets.materials.size()) return;
  MaterialData& mat = assets.materials[in.material];
  mat.layer_count = 0;
  if (!layers || layers->count == 0 || in.data.paged()) return;
  in.layers = *layers;
  const uint32_t n = std::min(layers->count, kMaxTerrainLayers);
  auto load = [&](const char* path, bool srgb, TextureData* out) {
    if (!path[0] || !image_loader_) return false;
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!image_loader_(resolve(path), &px, &w, &h) || w == 0 || h == 0 || px.size() != size_t(w) * h * 4) {
      std::fprintf(stderr, "terrain: cannot load layer image %s (a generated texture is used)\n", path);
      return false;
    }
    *out = make_texture(px.data(), w, h, srgb);
    return true;
  };
  for (uint32_t l = 0; l < n; ++l) {
    TextureData a, nm;
    if (!load(layers->albedo[l], true, &a)) {
      float c[3];
      for (int k = 0; k < 3; ++k) c[k] = std::isfinite(layers->color[l * 3 + k]) ? std::clamp(layers->color[l * 3 + k], 0.f, 1.f) : 0.5f;
      a = make_layer_albedo(c, l % 4, 256);
    }
    if (!load(layers->normal[l], false, &nm)) nm = make_layer_normal(l % 4, 256);
    assets.textures.push_back(std::move(a));
    mat.layers[l].albedo = int(assets.textures.size() - 1);
    assets.textures.push_back(std::move(nm));
    mat.layers[l].normal = int(assets.textures.size() - 1);
    mat.layers[l].tile = std::isfinite(layers->tile[l]) ? std::clamp(layers->tile[l], 0.05f, 1000.f) : 4.f;
    mat.layers[l].normal_strength = std::isfinite(layers->normal_strength[l]) ? std::clamp(layers->normal_strength[l], 0.f, 4.f) : 1.f;
  }
  if (n > 4 && in.data.splat2.size() != in.data.splat.size()) in.data.splat2.assign(in.data.splat.size(), 0);   // full size up front: painting layers 4..7 never resizes it
  assets.textures.push_back(make_splat_texture2(in.data));
  in.splat2_tex = uint32_t(assets.textures.size() - 1);
  mat.splat_texture2 = int(in.splat2_tex);
  mat.layer_count = n;
  for (int k = 0; k < 4; ++k) mat.base_color[k] = 1.f;
}

void TerrainSystem::rebake(SceneAssets& assets, Instance& in, bool* appended) {
  Terrain p = in.params;
  assets.textures.push_back(bake_albedo(p, in.data, std::clamp(p.texture_size, 64u, 4096u)));
  in.texture = uint32_t(assets.textures.size() - 1);
  if (in.material != kNoAsset && in.material < assets.materials.size()) assets.materials[in.material].texture = int(in.texture);
  *appended = true;
}

void TerrainSystem::sync_physics(World& world, Instance& in, PhysicsWorld* physics, bool want) {
  if (!physics) return;
  if (in.data.paged()) want = false;   // heights stream in and out: no collider
  if (!want) {
    if (in.physics_id != ~0u) { if (world.has<Collider>(in.entity)) world.remove<Collider>(in.entity); in.physics_id = ~0u; }
    return;
  }
  if (in.physics_id == ~0u || in.physics_for != physics) {
    in.physics_id = physics->add_heightfield(in.data.hf);
    in.physics_for = physics;
    in.physics_dirty = false;
  } else if (in.physics_dirty) {
    physics->update_heightfield(in.physics_id, in.data.hf);
    in.physics_dirty = false;
  }
  if (in.physics_id == ~0u) return;
  if (Collider* c = world.get<Collider>(in.entity)) { c->shape = uint32_t(ColliderShape::Mesh); c->mesh = in.physics_id; }
  else { Collider nc; nc.shape = uint32_t(ColliderShape::Mesh); nc.mesh = in.physics_id; world.add(in.entity, nc); }
}

namespace {
void xform_point(const Mat4& m, const float p[3], float out[3]) {
  for (int r = 0; r < 3; ++r) out[r] = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2] + m.m[12 + r];
}
void xform_dir(const Mat4& m, const float p[3], float out[3]) {
  for (int r = 0; r < 3; ++r) out[r] = m.m[r] * p[0] + m.m[4 + r] * p[1] + m.m[8 + r] * p[2];
}
Mat4 world_matrix_of(World& world, Entity e) {
  if (const WorldMatrix* w = world.get<WorldMatrix>(e)) return w->m;
  if (const Transform* t = world.get<Transform>(e)) return compose(*t);
  return Mat4{};
}
}  // namespace

bool TerrainSystem::height_at(World& world, float x, float z, float* y, float* normal) const {
  for (const auto& [key, up] : inst_) {
    const Instance& in = *up;
    if (in.failed || !world.alive(in.entity) || !in.data.hf.valid()) continue;
    const Mat4 wm = world_matrix_of(world, in.entity);
    Mat4 inv;
    if (!invert(wm, &inv)) continue;
    // the vertical line through (x, z), in terrain space: cast down onto the grid from just above the terrain's highest point (a huge start height
    // would cost float precision)
    float lo_b, hi_b;
    in.data.hf.range(0, 0, in.data.hf.width() - 1, in.data.hf.height() - 1, &lo_b, &hi_b);
    float ymin = 1e30f, ymax = -1e30f;
    for (int c = 0; c < 8; ++c) {
      const float corner[3] = {(c & 1) ? in.data.hf.extent_x() : 0.f, (c & 2) ? hi_b : lo_b, (c & 4) ? in.data.hf.extent_z() : 0.f};
      float wc[3];
      xform_point(wm, corner, wc);
      ymin = std::min(ymin, wc[1]);
      ymax = std::max(ymax, wc[1]);
    }
    const float top[3] = {x, ymax + 1.f, z}, down[3] = {0, -1, 0};
    float lo[3], ld[3];
    xform_point(inv, top, lo);
    xform_dir(inv, down, ld);
    terrain::HeightHit hh;
    const float l = std::sqrt(ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2]);
    if (l < 1e-12f || !in.data.hf.raycast(lo, ld, (ymax - ymin + 2.f) * l, &hh)) continue;
    float wp[3];
    xform_point(wm, hh.point, wp);
    if (y) *y = wp[1];
    if (normal) {
      // normals transform with the inverse transpose
      float n[3];
      for (int r = 0; r < 3; ++r) n[r] = inv.m[r * 4] * hh.normal[0] + inv.m[r * 4 + 1] * hh.normal[1] + inv.m[r * 4 + 2] * hh.normal[2];
      const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      for (int r = 0; r < 3; ++r) normal[r] = nl > 1e-12f ? n[r] / nl : (r == 1 ? 1.f : 0.f);
      if (normal[1] < 0) for (int r = 0; r < 3; ++r) normal[r] = -normal[r];
    }
    return true;
  }
  return false;
}

bool TerrainSystem::surface_at(World& world, float x, float z, float* y, float rgb[3]) const {
  for (const auto& [key, up] : inst_) {
    const Instance& in = *up;
    if (in.failed || !world.alive(in.entity) || !in.data.hf.valid()) continue;
    const Mat4 wm = world_matrix_of(world, in.entity);
    Mat4 inv;
    if (!invert(wm, &inv)) continue;
    const Heightfield& hf = in.data.hf;
    float lh = 0.f, lp[3];
    if (std::abs(wm.m[4]) < 1e-6f && std::abs(wm.m[6]) < 1e-6f) {   // the terrain's up axis is vertical: local x, z do not depend on the height
      const float wp[3] = {x, 0.f, z};
      xform_point(inv, wp, lp);
      if (lp[0] < 0 || lp[2] < 0 || lp[0] > hf.extent_x() || lp[2] > hf.extent_z()) continue;
      lh = hf.height_at(lp[0], lp[2]);
      const float local[3] = {lp[0], lh, lp[2]};
      float w3[3];
      xform_point(wm, local, w3);
      *y = w3[1];
    } else {
      if (!height_at(world, x, z, y)) continue;
      const float wp[3] = {x, *y, z};
      xform_point(inv, wp, lp);
      lh = lp[1];
    }
    float w[kTerrainLayers];
    if (!in.data.splat.empty()) {
      in.data.splat_at(lp[0], lp[2], w);
    } else {
      const float e = hf.cell();
      const float dx = hf.height_at(lp[0] + e, lp[2]) - hf.height_at(lp[0] - e, lp[2]), dz = hf.height_at(lp[0], lp[2] + e) - hf.height_at(lp[0], lp[2] - e);
      const float slope = std::atan(std::sqrt(dx * dx + dz * dz) / (2.f * e)) * 57.29578f;
      rule_weights(in.data.paged() ? in.data.rules : in.params, slope, lh, w);
    }
    for (int c = 0; c < 3; ++c) {
      float v = 0;
      for (uint32_t l = 0; l < kTerrainLayers; ++l) v += w[l] * in.params.layer_color[l * 3 + c];
      v = std::clamp(v, 0.f, 1.f);
      rgb[c] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);   // the colours are sRGB (baked into an sRGB texture)
    }
    return true;
  }
  return false;
}

bool TerrainSystem::raycast(World& world, const float origin[3], const float dir[3], float max_distance, TerrainHit* hit) const {
  const float dl = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
  if (dl < 1e-12f) return false;
  bool any = false;
  float best = max_distance;
  for (const auto& [key, up] : inst_) {
    const Instance& in = *up;
    if (in.failed || !world.alive(in.entity) || !in.data.hf.valid()) continue;
    const Mat4 wm = world_matrix_of(world, in.entity);
    Mat4 inv;
    if (!invert(wm, &inv)) continue;
    float lo[3], ld[3];
    xform_point(inv, origin, lo);
    xform_dir(inv, dir, ld);
    const float ll = std::sqrt(ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2]);
    if (ll < 1e-12f) continue;
    terrain::HeightHit hh;
    // t of the local ray is local length; with `dir` of length dl the world distance is t_world = t_local / (ll / dl)
    if (!in.data.hf.raycast(lo, ld, best * ll / dl, &hh)) continue;
    const float tw = hh.t * dl / ll;
    if (tw > best) continue;
    best = tw;
    any = true;
    if (hit) {
      hit->terrain = in.entity;
      hit->t = tw;
      xform_point(wm, hh.point, hit->point);
      float n[3];
      for (int r = 0; r < 3; ++r) n[r] = inv.m[r * 4] * hh.normal[0] + inv.m[r * 4 + 1] * hh.normal[1] + inv.m[r * 4 + 2] * hh.normal[2];
      const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      for (int r = 0; r < 3; ++r) hit->normal[r] = nl > 1e-12f ? n[r] / nl : (r == 1 ? 1.f : 0.f);
      if (hit->normal[1] < 0) for (int r = 0; r < 3; ++r) hit->normal[r] = -hit->normal[r];
    }
  }
  return any;
}

void TerrainSystem::mark_dirty(Entity terrain, const BrushResult& changed) {
  Instance* in = find(terrain);
  if (!in || in->failed) return;
  in->dirty_h.merge(changed.heights);
  in->dirty_s.merge(changed.splat);
  if (on_height_edit && !changed.heights.empty()) on_height_edit(terrain, changed.heights);
  if (!changed.heights.empty() || !changed.splat.empty()) in->edited = true;
  if (!changed.splat.empty()) in->splat_painted = true;
}

void TerrainSystem::mark_modified(Entity terrain) {
  Instance* in = find(terrain);
  if (!in || in->failed) return;
  BrushResult all;
  all.heights.add(0, 0); all.heights.add(in->data.hf.width() - 1, in->data.hf.height() - 1);
  all.splat = all.heights;
  mark_dirty(terrain, all);
}

bool TerrainSystem::edited(Entity terrain) const {
  const Instance* in = find(terrain);
  return in && in->edited;
}

void TerrainSystem::adopt_params(World& world, Entity terrain) {
  Instance* in = find(terrain);
  const Terrain* t = world.get<Terrain>(terrain);
  if (!in || !t) return;
  in->params = comparable(*t);
  in->edited = false;
  in->splat_painted = in->splat_painted || t->splatmap[0] != 0;
}

void TerrainSystem::refresh_dirty(World& world, SceneAssets& assets, Instance& in, bool* appended) {
  (void)world;
  const Heightfield& hf = in.data.hf;
  // edits made without telling us (data() writes + revisions only): treat as "everything"
  if (in.dirty_h.empty() && hf.revision != in.built_hf_revision) { in.dirty_h.add(0, 0); in.dirty_h.add(hf.width() - 1, hf.height() - 1); }
  if (in.dirty_s.empty() && in.data.splat_revision != in.built_splat_revision) { in.dirty_s.add(0, 0); in.dirty_s.add(hf.width() - 1, hf.height() - 1); }
  if (!in.dirty_h.empty()) {
    in.physics_dirty = true;
    Terrain p = in.params;
    p.chunk_cells = std::clamp(p.chunk_cells, 4u, 256u);
    const uint32_t cc = in.grid.chunk_cells;
    // samples next to the edit change normals too
    const uint32_t lo_i = in.dirty_h.i0 > 0 ? in.dirty_h.i0 - 1 : 0, lo_j = in.dirty_h.j0 > 0 ? in.dirty_h.j0 - 1 : 0;
    const uint32_t hi_i = std::min(in.dirty_h.i1 + 1, hf.width() - 1), hi_j = std::min(in.dirty_h.j1 + 1, hf.height() - 1);
    if (!in.splat_painted) {  // rules-based weights follow the new slopes / heights
      DirtyRect r;
      r.add(lo_i, lo_j); r.add(hi_i, hi_j);
      generate_splat(p, &in.data, &r);
      in.dirty_s.merge(r);
    }
    const uint32_t cx0 = lo_i > 0 ? (lo_i - 1) / cc : 0, cx1 = std::min(hi_i / cc, in.grid.chunks_x - 1);
    const uint32_t cz0 = lo_j > 0 ? (lo_j - 1) / cc : 0, cz1 = std::min(hi_j / cc, in.grid.chunks_z - 1);
    for (uint32_t cz = cz0; cz <= cz1; ++cz)
      for (uint32_t cx = cx0; cx <= cx1; ++cx) {
        const size_t ci = size_t(cz) * in.grid.chunks_x + cx;
        in.infos[ci] = analyze_chunk(hf, in.grid, cx, cz, p.max_lod);
        for (uint32_t l = 0; l < 16; ++l) {
          const int32_t id = in.mesh[ci * 16 + l];
          if (id < 0) continue;
          const uint32_t step = 1u << l;
          MeshData m = make_chunk_mesh(hf, in.grid, cx, cz, l, in.infos[ci].error[l] * 1.5f + hf.cell() * float(step) * 0.5f, in.material);
          MeshData& dst = assets.meshes[size_t(id)];
          if (!dst.clusters.empty() && !m.submeshes.empty() && dst.submeshes.size() == 1) {  // a cluster mesh: same vertex order, so move the vertices; the hierarchy is rebuilt once the edit pauses
            dst.vertices = std::move(m.vertices);
            for (int a = 0; a < 3; ++a) { dst.submeshes[0].bmin[a] = m.submeshes[0].bmin[a]; dst.submeshes[0].bmax[a] = m.submeshes[0].bmax[a]; }
            ++dst.revision;
            if (ci < in.cl_dirty.size()) in.cl_dirty[ci] = now_seconds();
            continue;
          }
          dst.vertices = std::move(m.vertices);
          dst.submeshes = std::move(m.submeshes);
          ++dst.revision;
        }
      }
    *appended = true;
  }
  if (!in.dirty_s.empty() && in.texture != kNoAsset && in.texture < assets.textures.size()) {
    bake_albedo_region(in.params, in.data, &assets.textures[in.texture], in.dirty_s.i0, in.dirty_s.j0, in.dirty_s.i1, in.dirty_s.j1);
    *appended = true;
  }
  if (!in.dirty_s.empty() && !in.data.paged() && in.splat_tex != kNoAsset && in.splat_tex < assets.textures.size()) {  // the shader's detail weights follow the paint
    const uint32_t rev = assets.textures[in.splat_tex].revision + 1;
    assets.textures[in.splat_tex] = make_splat_texture(in.data);
    assets.textures[in.splat_tex].revision = rev;
    *appended = true;
  }
  if (!in.dirty_s.empty() && !in.data.paged() && in.splat2_tex != kNoAsset && in.splat2_tex < assets.textures.size()) {  // layers 4..7
    TextureData t = make_splat_texture2(in.data);
    const bool resized = t.width != assets.textures[in.splat2_tex].width;   // first paint of a layer 4..7: the 1x1 placeholder grows
    t.revision = assets.textures[in.splat2_tex].revision + 1;
    assets.textures[in.splat2_tex] = std::move(t);
    if (resized) in.relayer = true;
    *appended = true;
  }
  in.dirty_h = in.dirty_s = DirtyRect{};
  in.built_hf_revision = hf.revision;
  in.built_splat_revision = in.data.splat_revision;
}

// Paged terrain: ask for the tiles within tile_radius_ of the camera (terrain-local position `cp`, `scale` = world units per local unit), take in what arrived. The
// meshes and albedo over arrived tiles are refreshed through the ordinary dirty-rectangle path. Evicted tiles are not refreshed: meshes already built keep their detail
// until they are rebuilt.
void TerrainSystem::page_tiles(Instance& in, const float cp[3], float scale) {
  HeightPager* pager = in.data.hf.pager();
  if (!pager) return;
  const HeightTileInfo& I = pager->info();
  pager->set_budget(tile_budget_);
  const float r = tile_radius_ / std::max(scale, 1e-6f), cell = I.cell;
  for (uint32_t tz = 0; tz < I.tiles_z; ++tz)
    for (uint32_t tx = 0; tx < I.tiles_x; ++tx) {
      uint32_t i0, j0, i1, j1;
      pager->tile_samples(tx, tz, &i0, &j0, &i1, &j1);
      const float dx = std::max({float(i0) * cell - cp[0], 0.f, cp[0] - float(i1) * cell});
      const float dz = std::max({float(j0) * cell - cp[2], 0.f, cp[2] - float(j1) * cell});
      if (dx * dx + dz * dz > r * r) continue;
      if (pager->tile_resident(tx, tz)) pager->touch(tx, tz); else pager->request(tx, tz);
    }
  const HeightPager::Update up = pager->poll();
  for (uint32_t t : up.arrived) {
    uint32_t i0, j0, i1, j1;
    pager->tile_samples(t % I.tiles_x, t / I.tiles_x, &i0, &j0, &i1, &j1);
    in.dirty_h.add(i0, j0);
    in.dirty_h.add(i1, j1);
  }
  if (!up.arrived.empty()) in.data.hf.touch();
  stats_.tiles_resident += pager->stats().resident;
  stats_.tiles_total += I.tiles_x * I.tiles_z;
}

void TerrainSystem::detach(World& world, SceneAssets& assets) {
  size_t m = ~size_t(0), mat = ~size_t(0), tex = ~size_t(0);
  for (auto& kv : inst_) {
    Instance& in = *kv.second;
    destroy_chunks(world, in);
    if (in.base_mesh != ~size_t(0)) { m = std::min(m, in.base_mesh); mat = std::min(mat, in.base_material); tex = std::min(tex, in.base_texture); }
    in.mesh.clear();
    in.used.clear();
    in.free_ids.clear();
    in.material = in.texture = kNoAsset;
    in.base_mesh = in.base_material = in.base_texture = ~size_t(0);
    in.detached = true;
    in.physics_id = ~0u;
    in.physics_for = nullptr;
  }
  if (m != ~size_t(0) && m <= assets.meshes.size()) assets.meshes.resize(m);
  if (mat != ~size_t(0) && mat <= assets.materials.size()) assets.materials.resize(mat);
  if (tex != ~size_t(0) && tex <= assets.textures.size()) assets.textures.resize(tex);
}

// Puts `m` into a free asset slot (kept from an evicted mesh) or appends it.
int32_t TerrainSystem::take_slot(SceneAssets& assets, Instance& in, MeshData&& m) {
  while (!in.free_ids.empty()) {
    const uint32_t id = in.free_ids.back();
    in.free_ids.pop_back();
    if (id >= assets.meshes.size()) continue;
    const uint32_t rev = assets.meshes[id].revision + 1, lrev = assets.meshes[id].layout_revision + 1;
    assets.meshes[id] = std::move(m);
    assets.meshes[id].revision = rev;
    assets.meshes[id].layout_revision = lrev;
    return int32_t(id);
  }
  assets.meshes.push_back(std::move(m));
  return int32_t(assets.meshes.size() - 1);
}

static uint64_t mesh_bytes_of(const MeshData& m) { return uint64_t(m.vertices.size()) * sizeof(Vertex) + uint64_t(m.indices.size()) * 4 + uint64_t(m.clusters.size()) * sizeof(ClusterInfo); }

// Gives back the chunk meshes nobody shows (see set_mesh_residency). Returns true when any went.
bool TerrainSystem::evict_meshes(SceneAssets& assets, Instance& in) {
  uint64_t total = 0;
  struct Cand { uint64_t used; size_t slot; uint64_t bytes; };
  std::vector<Cand> cands;
  for (size_t i = 0; i < in.mesh.size(); ++i) {
    const int32_t id = in.mesh[i];
    if (id < 0 || size_t(id) >= assets.meshes.size()) continue;
    const uint64_t b = mesh_bytes_of(assets.meshes[size_t(id)]);
    total += b;
    if (in.used[i] < tick_) cands.push_back({in.used[i], i, b});   // shown this tick = in use
  }
  if (mesh_budget_ == 0 && mesh_idle_ == 0) { stats_.mesh_bytes += total; return false; }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.used < b.used; });
  bool any = false;
  for (const Cand& c : cands) {
    const bool idle = mesh_idle_ > 0 && tick_ - c.used > mesh_idle_;
    const bool over = mesh_budget_ > 0 && total > mesh_budget_;
    if (!idle && !over) break;   // oldest first: the rest are newer still
    MeshData& d = assets.meshes[size_t(in.mesh[c.slot])];
    const uint32_t rev = d.revision + 1, lrev = d.layout_revision + 1;
    d = MeshData{};
    d.revision = rev;
    d.layout_revision = lrev;
    in.free_ids.push_back(uint32_t(in.mesh[c.slot]));
    in.mesh[c.slot] = -1;
    total -= c.bytes;
    ++stats_.meshes_evicted;
    any = true;
  }
  stats_.mesh_bytes += total;
  return any;
}

bool TerrainSystem::update(World& world, SceneAssets& assets, const TerrainView& view, PhysicsWorld* physics) {
  ++tick_;
  bool appended = false;
  int cluster_budget = 2;  // cluster hierarchies built or rebuilt per call (each costs a few ms)
  std::vector<Entity> live;
  world.each<Terrain>([&](Entity e, Terrain&) { live.push_back(e); });

  // forget terrains whose entity is gone
  for (auto it = inst_.begin(); it != inst_.end();) {
    if (!world.alive(it->second->entity) || !world.has<Terrain>(it->second->entity)) { release(assets, *it->second); destroy_chunks(world, *it->second); it = inst_.erase(it); }
    else ++it;
  }

  stats_.terrains = 0; stats_.chunks = 0; stats_.mesh_bytes = 0; stats_.tiles_resident = stats_.tiles_total = 0;
  std::memset(stats_.lod_counts, 0, sizeof stats_.lod_counts);
  for (Entity e : live) {
    Terrain* tp = world.get<Terrain>(e);
    std::unique_ptr<Instance>& slot = inst_[key_of(e)];
    if (!slot) { slot = std::make_unique<Instance>(); slot->entity = e; slot->params.samples_x = 0; }
    Instance& in = *slot;
    const Terrain want = comparable(*tp);
    const bool first = in.chunks.empty() && !in.failed && in.infos.empty() && !in.detached;
    if (first || tp->rebuild || !same(geometry_of(want), geometry_of(in.params))) {
      build(world, assets, in, *tp);
      appended = true;
    } else if (in.detached || in.relayer || layers_changed(in.layers, world.get<TerrainLayers>(e))) {
      in.relayer = false;
      build(world, assets, in, *tp, true);  // keeps the (possibly edited) heights and splat map
      appended = true;
    } else {
      if (!same(want, in.params)) {  // colours / thresholds changed: keep the heights, re-evaluate the rules (unless painted) and bake again
        in.params = want;
        if (!in.splat_painted) { generate_splat(in.params, &in.data); }
        if (in.material != kNoAsset && in.material < assets.materials.size()) {
          assets.materials[in.material].roughness = want.roughness;
          assets.materials[in.material].detail_scale = want.detail_scale;
          assets.materials[in.material].detail_strength = want.detail_strength;
          appended = true;
        }
        if (in.splat_tex != kNoAsset && in.splat_tex < assets.textures.size() && in.data.splat_revision != in.built_splat_revision) in.dirty_s.add(0, 0);
        if (in.texture != kNoAsset && in.texture < assets.textures.size()) {
          const uint32_t rev = assets.textures[in.texture].revision + 1;
          assets.textures[in.texture] = bake_albedo(in.params, in.data, assets.textures[in.texture].width);
          assets.textures[in.texture].revision = rev;
          in.built_splat_revision = in.data.splat_revision;
          appended = true;
        }
      }
      refresh_dirty(world, assets, in, &appended);
    }
    if (in.failed) continue;
    sync_physics(world, in, physics, tp->collide != 0);
    ++stats_.terrains;

    // camera in terrain-local space
    Mat4 wm;
    if (const WorldMatrix* w = world.get<WorldMatrix>(e)) wm = w->m; else if (const Transform* t = world.get<Transform>(e)) wm = compose(*t);
    const Mat4 inv = affine_inverse(wm);
    const float s = std::max(scale_of(wm), 1e-6f);
    const float cp[3] = {inv.m[0] * view.position[0] + inv.m[4] * view.position[1] + inv.m[8] * view.position[2] + inv.m[12],
                         inv.m[1] * view.position[0] + inv.m[5] * view.position[1] + inv.m[9] * view.position[2] + inv.m[13],
                         inv.m[2] * view.position[0] + inv.m[6] * view.position[1] + inv.m[10] * view.position[2] + inv.m[14]};
    const float k = view.viewport_height / (2.f * std::tan(std::max(view.fov_y, 0.01f) * 0.5f));
    const float tau = std::max(in.params.lod_error_px, 0.1f);
    if (in.data.paged()) page_tiles(in, cp, s);

    for (size_t ci = 0; ci < in.chunks.size(); ++ci) {
      const ChunkInfo& info = in.infos[ci];
      const uint32_t cx = uint32_t(ci % in.grid.chunks_x), cz = uint32_t(ci / in.grid.chunks_x);
      float d2 = 0.f;
      for (int a = 0; a < 3; ++a) {
        const float v = cp[a], lo = info.bmin[a], hi = info.bmax[a];
        const float dd = v < lo ? lo - v : (v > hi ? v - hi : 0.f);
        d2 += dd * dd;
      }
      TerrainChunk* tc = world.get<TerrainChunk>(in.chunks[ci]);
      MeshRenderer* mr = world.get<MeshRenderer>(in.chunks[ci]);
      if (!tc || !mr) continue;
      uint32_t lod = select_lod(info, std::sqrt(d2) * s, k, tau, tc->lod);
      if (in.params.clustered) {  // full-resolution cluster mesh; the chunk LODs cover the chunks whose hierarchy is not built yet
        int32_t& c0 = in.mesh[ci * 16];
        bool ready = c0 >= 0 && !assets.meshes[size_t(c0)].clusters.empty();
        const bool due = ready && ci < in.cl_dirty.size() && in.cl_dirty[ci] > 0 && now_seconds() - in.cl_dirty[ci] > 0.4;
        if ((!ready || due) && cluster_budget > 0) {
          MeshData m = make_chunk_mesh(in.data.hf, in.grid, cx, cz, 0, info.error[0] * 1.5f + in.data.hf.cell() * 0.5f, in.material);
          cluster::clusterize(&m);
          --cluster_budget;
          if (c0 < 0) { c0 = take_slot(assets, in, std::move(m)); ++stats_.meshes_built; }
          else { MeshData& dst = assets.meshes[size_t(c0)]; const uint32_t rev = dst.revision + 1; dst = std::move(m); dst.revision = rev; }
          if (ci < in.cl_dirty.size()) in.cl_dirty[ci] = 0;
          ready = !assets.meshes[size_t(c0)].clusters.empty();
          appended = true;
        }
        if (ready) lod = 0;
        else if (lod == 0 && in.params.max_lod > 0) lod = 1;
      }
      int32_t& id = in.mesh[ci * 16 + lod];
      if (id < 0) {
        const uint32_t step = 1u << lod;
        id = take_slot(assets, in, make_chunk_mesh(in.data.hf, in.grid, cx, cz, lod, info.error[lod] * 1.5f + in.data.hf.cell() * float(step) * 0.5f, in.material));
        ++stats_.meshes_built;
        appended = true;
      }
      tc->lod = lod;
      in.used[ci * 16 + lod] = tick_;
      mr->mesh = uint32_t(id);
      ++stats_.chunks;
      ++stats_.lod_counts[lod];
    }
    appended |= evict_meshes(assets, in);
  }
  return appended;
}

}  // namespace ignis::terrain
