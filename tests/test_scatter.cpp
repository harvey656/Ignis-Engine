// Scatter: rule-based placement, per-cell merged meshes, determinism, re-placement after sculpting, detach.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "script/script_host.h"
#include "terrain/scatter.h"
using namespace ignis;
using namespace ignis::terrain;

int main() {
  // models: every kind makes valid, upward geometry of about unit size
  for (uint32_t k = 0; k < 4; ++k) {
    MeshData m;
    append_scatter_model(&m, ScatterKind(k), 10.f, 5.f, 20.f, 2.f, 0.7f, 3);
    CHECK(!m.vertices.empty() && m.indices.size() % 3 == 0);
    float lo = 1e9f, hi = -1e9f, x0 = 1e9f, x1 = -1e9f;
    for (const Vertex& v : m.vertices) { lo = std::min(lo, v.pos[1]); hi = std::max(hi, v.pos[1]); x0 = std::min(x0, v.pos[0]); x1 = std::max(x1, v.pos[0]); }
    CHECK(lo >= 5.f - 0.6f && hi <= 5.f + 2.3f && hi - lo > 0.4f);
    CHECK(x0 > 10.f - 2.f && x1 < 10.f + 2.f);
    for (uint32_t i : m.indices) CHECK(i < m.vertices.size());
  }

  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  register_terrain_components(world, schema);
  register_scatter_components(world, schema);
  SceneAssets assets;
  Terrain tp;
  tp.samples_x = tp.samples_z = 65;
  tp.cell = 2.f;
  tp.chunk_cells = 16;
  tp.texture_size = 128;
  tp.amplitude = 30.f;
  tp.frequency = 0.03f;
  tp.offset = 20.f;
  const Entity te = world.create(Transform{}, tp);
  TerrainSystem ts;
  TerrainView tv;
  tv.position[1] = 80.f;
  ts.update(world, assets, tv);
  ignis_propagate_transforms(cworld);

  Scatter sp;
  sp.terrain = te;
  sp.kind = 0;
  sp.count = 600;
  sp.layer = -1;
  sp.max_slope = 90.f;
  sp.cell = 32.f;
  sp.size = 5.f;
  const Entity se = world.create(Transform{}, sp);
  ScatterSystem ss;
  const size_t meshes_before = assets.meshes.size();
  CHECK(ss.update(world, assets, &ts, 0.02f));
  const uint32_t placed = ss.instance_count(se);
  CHECK(placed == 600);  // any layer, any slope, any height: every candidate stays
  size_t cells = 0;
  world.each<ScatterCell>([&](Entity c, ScatterCell& sc) {
    ++cells;
    CHECK(sc.scatter == se && world.get<Parent>(c) && world.get<Parent>(c)->entity == te);
  });
  CHECK(cells >= 2 && cells <= 16);  // a 128 m terrain in 32 m cells
  CHECK(assets.meshes.size() == meshes_before + cells);
  CHECK(world.get<Scatter>(se)->instances == placed && world.get<Scatter>(se)->ready == 1);
  // instances sit on the ground
  {
    const Heightfield& hf = ts.data(te)->hf;
    size_t bad = 0, n = 0;
    world.each<ScatterCell>([&](Entity c, ScatterCell&) {
      const MeshData& m = assets.meshes[world.get<MeshRenderer>(c)->mesh];
      for (const Vertex& v : m.vertices) { ++n; if (v.pos[1] < hf.height_at(v.pos[0], v.pos[2]) - 3.f) ++bad; }
    });
    CHECK(n > 0 && bad * 200 < n);
  }
  // no change: nothing happens
  CHECK(!ss.update(world, assets, &ts, 0.02f));

  // rules cut candidates, deterministically
  Scatter* live = world.get<Scatter>(se);
  live->max_slope = 8.f;
  CHECK(ss.update(world, assets, &ts, 0.02f));
  const uint32_t flat_only = ss.instance_count(se);
  CHECK(flat_only < placed);
  live->max_slope = 90.f;
  ss.update(world, assets, &ts, 0.02f);
  CHECK(ss.instance_count(se) == placed);
  live->layer = 3;  // snow weight >= 0.5: the generated map has none on these low hills (or fewer than all)
  live->layer_min = 0.5f;
  ss.update(world, assets, &ts, 0.02f);
  CHECK(ss.instance_count(se) < placed);
  live->layer = -1;
  live->seed = 99;
  ss.update(world, assets, &ts, 0.02f);
  CHECK(ss.instance_count(se) == placed);

  // sculpting re-places after a quiet moment
  TerrainData* td = ts.data(te);
  td->hf.revision++;
  CHECK(!ss.update(world, assets, &ts, 0.1f));  // not quiet yet
  CHECK(ss.update(world, assets, &ts, 0.4f));
  CHECK(ss.instance_count(se) == placed);

  // destroying the entity takes its cells away
  world.destroy(se);
  ss.update(world, assets, &ts, 0.02f);
  cells = 0;
  world.each<ScatterCell>([&](Entity, ScatterCell&) { ++cells; });
  CHECK(cells == 0);

  // detach truncates the asset lists back
  world.create(Transform{}, sp);
  ss.update(world, assets, &ts, 0.02f);
  const size_t with = assets.meshes.size();
  ss.detach(world, assets);
  CHECK(assets.meshes.size() < with);
  std::printf("scatter OK\n");
  return 0;
}
