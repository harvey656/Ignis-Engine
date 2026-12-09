// Water: waves, the surface entity, shoreline texture from the terrain depth, re-bake after sculpting, detach and cleanup.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "script/script_host.h"
#include "terrain/water.h"
using namespace ignis;
using namespace ignis::terrain;

static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) < e; }

int main() {
  // wave field
  {
    Water w;
    w.wave_amp = 0.5f;
    float n[3];
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 200; ++i) {
      const float h = wave_height(w, float(i) * 0.7f, float(i) * 0.3f, 1.5f, n);
      lo = std::min(lo, h); hi = std::max(hi, h);
      CHECK(near(std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), 1.f, 1e-3f) && n[1] > 0.f);
    }
    CHECK(lo >= -0.5f - 1e-4f && hi <= 0.5f + 1e-4f && hi - lo > 0.4f);
    CHECK(wave_height(w, 3.f, 4.f, 0.f, nullptr) != wave_height(w, 3.f, 4.f, 2.f, nullptr));  // it moves
    w.wave_amp = 0.f;
    CHECK(wave_height(w, 3.f, 4.f, 1.f, nullptr) == 0.f);
  }

  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);  // propagation needs the core components
  World& world = cpp_world(cworld);
  SceneSchema schema;
  register_terrain_components(world, schema);
  const WaterComponents wc = register_water_components(world, schema);
  (void)wc;
  SceneAssets assets;
  Terrain tp;
  tp.samples_x = tp.samples_z = 65;
  tp.cell = 2.f;
  tp.chunk_cells = 16;
  tp.texture_size = 128;
  tp.amplitude = 30.f;
  tp.frequency = 0.03f;  // hills within the 128 m footprint
  tp.offset = 20.f;
  const Entity te = world.create(Transform{}, tp);
  TerrainSystem ts;
  TerrainView tv;
  tv.position[1] = 80.f;
  ts.update(world, assets, tv);
  ignis_propagate_transforms(cworld);
  const Heightfield& hf = ts.data(te)->hf;
  float hmin, hmax;
  hf.range(0, 0, hf.width() - 1, hf.height() - 1, &hmin, &hmax);
  const float level = 0.5f * (hmin + hmax);

  Water wp;
  wp.size_x = wp.size_z = 128.f;
  wp.texture_size = 128;
  wp.grid = 32;
  wp.clarity = 4.f;
  Transform wt;
  wt.position[1] = level;
  const Entity we = world.create(wt, wp);
  WaterSystem ws;
  CHECK(!ws.update(world, assets, &ts, 1.f / 60.f));  // no WorldMatrix yet: nothing is built
  CHECK(world.get<Water>(we)->ready == 0);
  ignis_propagate_transforms(cworld);
  const size_t textures_before = assets.textures.size(), meshes_before = assets.meshes.size(), materials_before = assets.materials.size();
  CHECK(ws.update(world, assets, &ts, 1.f / 60.f));
  ignis_propagate_transforms(cworld);
  CHECK(world.get<Water>(we)->ready == 1);
  CHECK(assets.meshes.size() == meshes_before + 1 && assets.textures.size() == textures_before + 1 && assets.materials.size() == materials_before + 1);
  size_t surfaces = 0;
  Entity surface;
  world.each<WaterSurface>([&](Entity s, WaterSurface& ws_) { ++surfaces; surface = s; CHECK(ws_.water == we); });
  CHECK(surfaces == 1);
  const MeshRenderer* mr = world.get<MeshRenderer>(surface);
  CHECK(mr && mr->mesh == meshes_before && assets.materials[mr->material].alpha == MaterialAlpha::Blend);
  const MeshData& m = assets.meshes[mr->mesh];
  CHECK(m.vertices.size() == 33 * 33 && m.indices.size() == 32 * 32 * 6);
  // triangles face up (CCW from +y)
  {
    const Vertex &a = m.vertices[m.indices[0]], &b = m.vertices[m.indices[1]], &c = m.vertices[m.indices[2]];
    const float e1[3] = {b.pos[0] - a.pos[0], 0, b.pos[2] - a.pos[2]}, e2[3] = {c.pos[0] - a.pos[0], 0, c.pos[2] - a.pos[2]};
    CHECK(e1[2] * e2[0] - e1[0] * e2[2] > 0.f);
  }
  const uint32_t mesh_rev = m.revision;
  CHECK(ws.update(world, assets, &ts, 1.f / 60.f) && m.revision == mesh_rev + 1);  // the waves move every update

  // shoreline: no water over high ground, opaque over deep ground, foam-bright rim
  const TextureData& tex = assets.textures[assets.materials[mr->material].texture];
  CHECK(tex.width == 128 && tex.srgb);
  auto texel = [&](float lx, float lz, int c) {
    const uint32_t i = uint32_t(std::clamp(lx / 128.f, 0.f, 0.999f) * 128.f), j = uint32_t(std::clamp(lz / 128.f, 0.f, 0.999f) * 128.f);
    return tex.mips[0][(size_t(j) * 128 + i) * 4 + size_t(c)];
  };
  bool found_dry = false, found_deep = false;
  for (uint32_t j = 4; j < 60 && !(found_dry && found_deep); ++j)
    for (uint32_t i = 4; i < 60; ++i) {
      const float h = hf.at(i, j), lx = float(i) * 2.f, lz = float(j) * 2.f;
      if (!found_dry && h > level + 0.1f * (hmax - hmin)) { CHECK(texel(lx, lz, 3) == 0); found_dry = true; }
      if (!found_deep && h < level - 1.5f) { CHECK(texel(lx, lz, 3) > 120); found_deep = true; }
    }
  CHECK(found_dry && found_deep);

  // sculpting the terrain under the water re-bakes the shoreline (the texture is flagged for re-upload)
  const uint32_t tex_rev = tex.revision;
  Terrain* tpl = world.get<Terrain>(te);
  (void)tpl;
  TerrainData* td = ts.data(te);
  Brush br;
  br.mode = BrushMode::Raise; br.radius = 40.f; br.strength = 500.f; br.hardness = 1.f;
  ts.mark_dirty(te, apply_brush(td, br, 64.f, 64.f, 0.5f));
  ts.update(world, assets, tv);
  CHECK(ws.update(world, assets, &ts, 1.f / 60.f));
  CHECK(assets.textures[assets.materials[mr->material].texture].revision > tex_rev);

  // parameter change rebuilds; detach takes the assets away and brings them back
  world.get<Water>(we)->grid = 16;
  CHECK(ws.update(world, assets, &ts, 1.f / 60.f));
  ws.detach(world, assets);
  surfaces = 0;
  world.each<WaterSurface>([&](Entity, WaterSurface&) { ++surfaces; });
  CHECK(surfaces == 0 && assets.meshes.size() == meshes_before && assets.textures.size() == textures_before && assets.materials.size() == materials_before);
  CHECK(ws.update(world, assets, &ts, 1.f / 60.f));
  surfaces = 0;
  world.each<WaterSurface>([&](Entity, WaterSurface&) { ++surfaces; });
  CHECK(surfaces == 1);

  // no terrain: uniform open water
  WaterSystem free_ws;
  CHECK(free_ws.update(world, assets, nullptr, 0.f));
  world.destroy(we);
  ws.update(world, assets, &ts, 0.f);
  free_ws.update(world, assets, nullptr, 0.f);
  surfaces = 0;
  world.each<WaterSurface>([&](Entity, WaterSurface&) { ++surfaces; });
  CHECK(surfaces == 0);
  ignis_world_destroy(cworld);
  std::puts("water OK");
  return 0;
}
