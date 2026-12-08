#include "terrain/terrain_scene.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace ignis::terrain {

static_assert(sizeof(Terrain) % 4 == 0 && std::is_trivially_copyable_v<Terrain>);

TerrainComponents register_terrain_components(World& world, SceneSchema& schema) {
  TerrainComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Terrain, name)), 1}
#define FN(name, type, n) {#name, FieldType::type, uint32_t(offsetof(Terrain, name)), n}
  c.terrain = schema.add<Terrain>(world, "Terrain",
                                  {{"heightmap", FieldType::String, uint32_t(offsetof(Terrain, heightmap)), uint32_t(sizeof(Terrain::heightmap))},
                                   F(samples_x, U32), F(samples_z, U32), F(cell, F32), F(height_scale, F32), F(height_base, F32),
                                   F(seed, U32), F(frequency, F32), F(octaves, U32), F(lacunarity, F32), F(gain, F32), F(amplitude, F32), F(offset, F32), F(ridged, U32),
                                   F(chunk_cells, U32), F(max_lod, U32), F(lod_error_px, F32),
                                   F(texture_size, U32), FN(layer_color, F32, 12), FN(layer_detail, F32, 4), FN(layer_scale, F32, 4), F(roughness, F32),
                                   F(rock_start, F32), F(rock_full, F32), F(sand_height, F32), F(sand_blend, F32), F(snow_height, F32), F(snow_blend, F32),
                                   F(rebuild, U32)});
#undef F
#undef FN
  c.chunk = world.component<TerrainChunk>();
  return c;
}

namespace {
uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }

Terrain comparable(const Terrain& t) {  // the parameters that matter: state / one-shot flags zeroed
  Terrain c = t;
  c.rebuild = 0; c.chunks = 0; c.ready = 0;
  return c;
}
bool same(const Terrain& a, const Terrain& b) { return std::memcmp(&a, &b, sizeof(Terrain)) == 0; }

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
}

void TerrainSystem::build(World& world, SceneAssets& assets, Instance& in, const Terrain& params) {
  for (int32_t id : in.mesh) if (id >= 0 && size_t(id) < assets.meshes.size()) assets.meshes[size_t(id)] = MeshData{};  // old chunk meshes: free the CPU copy (a renderer keeps its upload, nothing draws it)
  destroy_chunks(world, in);
  in.params = comparable(params);
  in.failed = false;
  std::string err;
  if (!build_terrain_data(params, &in.data, &err)) {
    std::fprintf(stderr, "terrain: %s\n", err.c_str());
    in.failed = true;
    return;
  }
  Terrain p = params;
  p.chunk_cells = std::clamp(p.chunk_cells, 4u, 256u);
  in.grid = make_chunk_grid(in.data.hf, p.chunk_cells);
  in.infos.resize(in.grid.count());
  in.mesh.assign(size_t(in.grid.count()) * 16, -1);
  in.chunks.reserve(in.grid.count());

  bool appended = false;
  in.texture = kNoAsset;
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
  if (Terrain* live = world.get<Terrain>(in.entity)) { live->chunks = in.grid.count(); live->ready = 1; live->rebuild = 0; }
}

void TerrainSystem::rebake(SceneAssets& assets, Instance& in, bool* appended) {
  Terrain p = in.params;
  assets.textures.push_back(bake_albedo(p, in.data, std::clamp(p.texture_size, 64u, 4096u)));
  in.texture = uint32_t(assets.textures.size() - 1);
  if (in.material != kNoAsset && in.material < assets.materials.size()) assets.materials[in.material].texture = int(in.texture);
  *appended = true;
}

void TerrainSystem::mark_modified(Entity terrain) {
  if (Instance* in = find(terrain)) { in->data.hf.touch(); ++in->data.splat_revision; }
}

bool TerrainSystem::update(World& world, SceneAssets& assets, const TerrainView& view) {
  bool appended = false;
  std::vector<Entity> live;
  world.each<Terrain>([&](Entity e, Terrain&) { live.push_back(e); });

  // forget terrains whose entity is gone
  for (auto it = inst_.begin(); it != inst_.end();) {
    if (!world.alive(it->second->entity) || !world.has<Terrain>(it->second->entity)) { destroy_chunks(world, *it->second); it = inst_.erase(it); }
    else ++it;
  }

  stats_.terrains = 0; stats_.chunks = 0;
  std::memset(stats_.lod_counts, 0, sizeof stats_.lod_counts);
  for (Entity e : live) {
    Terrain* tp = world.get<Terrain>(e);
    std::unique_ptr<Instance>& slot = inst_[key_of(e)];
    if (!slot) { slot = std::make_unique<Instance>(); slot->entity = e; slot->params.samples_x = 0; }
    Instance& in = *slot;
    const Terrain want = comparable(*tp);
    const bool first = in.chunks.empty() && !in.failed && in.infos.empty();
    if (first || tp->rebuild || !same(want, in.params)) {
      Terrain params = *tp;
      build(world, assets, in, params);
      appended = true;
    } else if (in.data.hf.revision != in.built_hf_revision || in.data.splat_revision != in.built_splat_revision) {
      // edited in place: regenerate the meshes that exist (same vertex counts, so the renderer re-uploads them) and bake the albedo again
      Terrain p = in.params;
      p.chunk_cells = std::clamp(p.chunk_cells, 4u, 256u);
      for (uint32_t cz = 0; cz < in.grid.chunks_z; ++cz)
        for (uint32_t cx = 0; cx < in.grid.chunks_x; ++cx) {
          const size_t ci = size_t(cz) * in.grid.chunks_x + cx;
          in.infos[ci] = analyze_chunk(in.data.hf, in.grid, cx, cz, p.max_lod);
          for (uint32_t l = 0; l < 16; ++l) {
            const int32_t id = in.mesh[ci * 16 + l];
            if (id < 0) continue;
            const uint32_t step = 1u << l;
            MeshData m = make_chunk_mesh(in.data.hf, in.grid, cx, cz, l, in.infos[ci].error[l] * 1.5f + in.data.hf.cell() * float(step) * 0.5f, in.material);
            assets.meshes[size_t(id)].vertices = std::move(m.vertices);
            assets.meshes[size_t(id)].submeshes = std::move(m.submeshes);
            ++assets.meshes[size_t(id)].revision;
          }
        }
      if (in.data.splat_revision != in.built_splat_revision) rebake(assets, in, &appended);
      in.built_hf_revision = in.data.hf.revision;
      in.built_splat_revision = in.data.splat_revision;
      appended = true;
    }
    if (in.failed) continue;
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
      const uint32_t lod = select_lod(info, std::sqrt(d2) * s, k, tau, tc->lod);
      int32_t& id = in.mesh[ci * 16 + lod];
      if (id < 0) {
        const uint32_t step = 1u << lod;
        assets.meshes.push_back(make_chunk_mesh(in.data.hf, in.grid, cx, cz, lod, info.error[lod] * 1.5f + in.data.hf.cell() * float(step) * 0.5f, in.material));
        id = int32_t(assets.meshes.size() - 1);
        ++stats_.meshes_built;
        appended = true;
      }
      tc->lod = lod;
      mr->mesh = uint32_t(id);
      ++stats_.chunks;
      ++stats_.lod_counts[lod];
    }
  }
  return appended;
}

}  // namespace ignis::terrain
