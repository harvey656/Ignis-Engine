#include "terrain/water.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "scene/transform.h"

namespace ignis::terrain {

WaterComponents register_water_components(World& world, SceneSchema& schema) {
  WaterComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Water, name)), 1}
#define FN(name, type, n) {#name, FieldType::type, uint32_t(offsetof(Water, name)), n}
  c.water = schema.add<Water>(world, "Water",
                              {F(size_x, F32), F(size_z, F32), FN(deep_color, F32, 3), FN(shallow_color, F32, 3), F(clarity, F32), F(opacity, F32), F(foam_width, F32),
                               F(wave_amp, F32), F(wave_length, F32), F(wave_speed, F32), F(wave_dir, F32), F(grid, U32), F(texture_size, U32), F(rebuild, U32)});
#undef F
#undef FN
  c.surface = world.component<WaterSurface>();
  return c;
}

float wave_height(const Water& w, float x, float z, float t, float n[3]) {
  const float k = 6.2831853f / std::max(w.wave_length, 0.1f), omega = k * w.wave_speed;
  const float d1x = std::cos(w.wave_dir), d1z = std::sin(w.wave_dir), d2x = std::cos(w.wave_dir + 1.1f), d2z = std::sin(w.wave_dir + 1.1f);
  const float p1 = k * (d1x * x + d1z * z) - omega * t, p2 = k * 1.7f * (d2x * x + d2z * z) - omega * 1.3f * t;
  const float a1 = w.wave_amp * 0.65f, a2 = w.wave_amp * 0.35f;
  const float h = a1 * std::sin(p1) + a2 * std::sin(p2);
  if (n) {
    const float dhdx = a1 * k * d1x * std::cos(p1) + a2 * k * 1.7f * d2x * std::cos(p2);
    const float dhdz = a1 * k * d1z * std::cos(p1) + a2 * k * 1.7f * d2z * std::cos(p2);
    const float l = std::sqrt(dhdx * dhdx + 1.f + dhdz * dhdz);
    n[0] = -dhdx / l; n[1] = 1.f / l; n[2] = -dhdz / l;
  }
  return h;
}

TextureData bake_shoreline(const Water& w, const std::vector<float>& depth, uint32_t size) {
  std::vector<uint8_t> px(size_t(size) * size * 4);
  auto lin = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
  (void)lin;
  const float clarity = std::max(w.clarity, 0.05f);
  for (size_t i = 0; i < size_t(size) * size; ++i) {
    const float d = i < depth.size() ? depth[i] : 1e9f;
    const float t = std::clamp(d / clarity, 0.f, 1.f);
    const float body = std::pow(t, 0.6f);                      // opacity and colour grow with depth
    float rgb[3];
    for (int c = 0; c < 3; ++c) rgb[c] = w.shallow_color[c] + (w.deep_color[c] - w.shallow_color[c]) * body;
    float a = d <= 0.f ? 0.f : std::clamp(d / (clarity * 0.25f), 0.f, 1.f) * (0.35f + 0.65f * body) * w.opacity;
    if (w.foam_width > 0.f && d > 0.f) {  // foam line right at the shore, fading out over foam_width
      const float f = 1.f - std::clamp(d / w.foam_width, 0.f, 1.f);
      const float foam = f * f * 0.9f;
      for (int c = 0; c < 3; ++c) rgb[c] += (1.f - rgb[c]) * foam;
      a = std::max(a, foam * 0.85f);
    }
    for (int c = 0; c < 3; ++c) px[i * 4 + size_t(c)] = uint8_t(std::lround(std::clamp(rgb[c], 0.f, 1.f) * 255.f));
    px[i * 4 + 3] = uint8_t(std::lround(std::clamp(a, 0.f, 1.f) * 255.f));
  }
  return make_texture(px.data(), size, size, true);
}

namespace {
uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }
Water comparable(const Water& w) { Water c = w; c.rebuild = 0; c.ready = 0; return c; }
// everything except the waves: a change in these re-bakes / rebuilds, wave parameters only move vertices
bool same(const Water& a, const Water& b) { return std::memcmp(&a, &b, sizeof a) == 0; }
}  // namespace

void WaterSystem::build(World& world, SceneAssets& assets, const TerrainSystem* terrain, Instance& in, const Water& p) {
  in.params = comparable(p);
  in.detached = false;
  if (in.base_mesh == ~size_t(0)) { in.base_mesh = assets.meshes.size(); in.base_material = assets.materials.size(); in.base_texture = assets.textures.size(); }
  if (world.alive(in.surface)) world.destroy(in.surface);
  const uint32_t n = std::clamp(p.grid, 8u, 256u);
  MeshData m;
  m.vertices.resize(size_t(n + 1) * (n + 1));
  m.indices.reserve(size_t(n) * n * 6);
  for (uint32_t j = 0; j <= n; ++j)
    for (uint32_t i = 0; i <= n; ++i) {
      Vertex& v = m.vertices[size_t(j) * (n + 1) + i];
      v.pos[0] = p.size_x * float(i) / float(n);
      v.pos[2] = p.size_z * float(j) / float(n);
      v.normal[1] = 1.f;
      v.uv[0] = float(i) / float(n);
      v.uv[1] = float(j) / float(n);
    }
  for (uint32_t j = 0; j < n; ++j)
    for (uint32_t i = 0; i < n; ++i) {  // CCW from +y
      const uint32_t a = j * (n + 1) + i, b = a + 1, c = a + (n + 1), d = c + 1;
      const uint32_t idx[6] = {a, c, b, b, c, d};
      for (uint32_t k : idx) m.indices.push_back(k);
    }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  sm.bmin[0] = sm.bmin[2] = 0.f; sm.bmax[0] = p.size_x; sm.bmax[2] = p.size_z;
  sm.bmin[1] = -p.wave_amp - 0.1f; sm.bmax[1] = p.wave_amp + 0.1f;
  m.submeshes.push_back(sm);
  assets.meshes.push_back(std::move(m));
  in.mesh = uint32_t(assets.meshes.size() - 1);

  MaterialData mat;
  mat.roughness = 0.06f;
  mat.metallic = 0.f;
  mat.alpha = MaterialAlpha::Blend;
  mat.wrap = WrapMode::Clamp;
  mat.double_sided = true;
  assets.materials.push_back(mat);
  in.material = uint32_t(assets.materials.size() - 1);
  assets.meshes[in.mesh].submeshes[0].material = in.material;
  in.texture = kNoAsset;
  assets.textures.push_back(TextureData{});  // placeholder, replaced by bake()
  in.texture = uint32_t(assets.textures.size() - 1);
  assets.materials[in.material].texture = int(in.texture);
  bake(world, assets, terrain, in);

  Name nm;
  std::snprintf(nm.text, sizeof nm.text, "water surface");
  MeshRenderer mr;
  mr.mesh = in.mesh;
  mr.material = in.material;
  in.surface = world.create(Transform{}, Parent{in.entity}, mr, nm, WaterSurface{in.entity});
  if (Water* live = world.get<Water>(in.entity)) { live->ready = 1; live->rebuild = 0; }
}

void WaterSystem::bake(World& world, SceneAssets& assets, const TerrainSystem* terrain, Instance& in) {
  const Water& p = in.params;
  const uint32_t size = std::clamp(p.texture_size, 64u, 2048u);
  Mat4 wm;
  if (const WorldMatrix* w = world.get<WorldMatrix>(in.entity)) wm = w->m;
  else if (const Transform* t = world.get<Transform>(in.entity)) wm = compose(*t);
  std::vector<float> depth(size_t(size) * size, 1e9f);
  if (terrain) {
    struct Source { const Heightfield* hf; Mat4 to_local, to_world; };
    std::vector<Source> sources;  // the matrices are inverted once, not per texel
    world.each<Terrain>([&](Entity te, Terrain&) {
      const TerrainData* d = terrain->data(te);
      const WorldMatrix* tm = world.get<WorldMatrix>(te);
      Source s{};
      if (d && d->hf.valid() && tm && invert(tm->m, &s.to_local)) { s.hf = &d->hf; s.to_world = tm->m; sources.push_back(s); }
    });
    for (uint32_t j = 0; j < size; ++j)
      for (uint32_t i = 0; i < size; ++i) {
        const float lx = p.size_x * (float(i) + 0.5f) / float(size), lz = p.size_z * (float(j) + 0.5f) / float(size);
        const float wx = wm.m[0] * lx + wm.m[8] * lz + wm.m[12], wy = wm.m[13], wz = wm.m[2] * lx + wm.m[10] * lz + wm.m[14];
        for (const Source& s : sources) {
          const float tx = s.to_local.m[0] * wx + s.to_local.m[4] * wy + s.to_local.m[8] * wz + s.to_local.m[12];
          const float tz = s.to_local.m[2] * wx + s.to_local.m[6] * wy + s.to_local.m[10] * wz + s.to_local.m[14];
          if (tx < 0.f || tz < 0.f || tx > s.hf->extent_x() || tz > s.hf->extent_z()) continue;
          const float th = s.hf->height_at(tx, tz);
          const float gy = s.to_world.m[1] * tx + s.to_world.m[5] * th + s.to_world.m[9] * tz + s.to_world.m[13];  // ground height in world space
          depth[size_t(j) * size + i] = wy - gy;
          break;
        }
      }
  }
  const uint32_t rev = assets.textures[in.texture].revision + 1;
  assets.textures[in.texture] = bake_shoreline(p, depth, size);
  assets.textures[in.texture].revision = rev;
}

bool WaterSystem::update(World& world, SceneAssets& assets, const TerrainSystem* terrain, float dt) {
  bool changed = false;
  time_ += dt;
  std::vector<Entity> live;
  world.each<Water>([&](Entity e, Water&) { live.push_back(e); });
  for (auto it = inst_.begin(); it != inst_.end();) {
    Instance& in = *it->second;
    if (!world.alive(in.entity) || !world.has<Water>(in.entity)) {
      if (in.mesh < assets.meshes.size()) assets.meshes[in.mesh] = MeshData{};
      if (world.alive(in.surface)) world.destroy(in.surface);
      it = inst_.erase(it);
    } else ++it;
  }
  for (Entity e : live) {
    Water* wp = world.get<Water>(e);
    if (!world.has<WorldMatrix>(e)) continue;  // built once the transforms exist (the terrain under it needs them too)
    std::unique_ptr<Instance>& slot = inst_[key_of(e)];
    if (!slot) { slot = std::make_unique<Instance>(); slot->entity = e; slot->surface = Entity{}; }
    Instance& in = *slot;
    const bool first = in.mesh == kNoAsset;
    Water want = comparable(*wp);
    // wave parameters move vertices only; everything else rebuilds
    Water a = want, b = in.params;
    a.wave_amp = b.wave_amp = a.wave_length = b.wave_length = a.wave_speed = b.wave_speed = a.wave_dir = b.wave_dir = 0.f;
    std::vector<uint32_t> revs;  // the terrain under the water: a sculpt re-bakes the shoreline
    if (terrain) {
      world.each<Terrain>([&](Entity te, Terrain&) { if (const TerrainData* d = terrain->data(te)) revs.push_back(d->hf.revision); else revs.push_back(~0u); });
    }
    if (first || in.detached || wp->rebuild || !same(a, b)) { build(world, assets, terrain, in, *wp); in.terrain_revs = revs; changed = true; }  // build() baked it
    in.params = want;
    if (revs != in.terrain_revs) { in.terrain_revs = revs; bake(world, assets, terrain, in); changed = true; }
    // waves
    MeshData& m = assets.meshes[in.mesh];
    const uint32_t n = std::clamp(want.grid, 8u, 256u);
    if (m.vertices.size() == size_t(n + 1) * (n + 1)) {
      for (uint32_t j = 0; j <= n; ++j)
        for (uint32_t i = 0; i <= n; ++i) {
          Vertex& v = m.vertices[size_t(j) * (n + 1) + i];
          v.pos[1] = wave_height(want, v.pos[0], v.pos[2], time_, v.normal);
        }
      ++m.revision;
      changed = true;
    }
  }
  return changed;
}

void WaterSystem::detach(World& world, SceneAssets& assets) {
  size_t m = ~size_t(0), mat = ~size_t(0), tex = ~size_t(0);
  for (auto& kv : inst_) {
    Instance& in = *kv.second;
    if (world.alive(in.surface)) world.destroy(in.surface);
    if (in.base_mesh != ~size_t(0)) { m = std::min(m, in.base_mesh); mat = std::min(mat, in.base_material); tex = std::min(tex, in.base_texture); }
    in.mesh = in.material = in.texture = kNoAsset;
    in.base_mesh = in.base_material = in.base_texture = ~size_t(0);
    in.terrain_revs.clear();
    in.detached = true;
  }
  if (m != ~size_t(0) && m <= assets.meshes.size()) assets.meshes.resize(m);
  if (mat != ~size_t(0) && mat <= assets.materials.size()) assets.materials.resize(mat);
  if (tex != ~size_t(0) && tex <= assets.textures.size()) assets.textures.resize(tex);
}

}  // namespace ignis::terrain
