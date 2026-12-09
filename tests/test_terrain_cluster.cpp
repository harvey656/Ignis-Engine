// Clustered terrain chunks and scatter cells: chunk meshes become cluster meshes near the camera (rate limited), sculpting moves their vertices at once and the hierarchy is
// rebuilt after the edit pauses, and the clustered chunks' leaves are exactly the plain LOD 0 triangles.
#include <chrono>
#include <cstdio>
#include <thread>

#include "check.h"
#include "terrain/scatter.h"
#include "terrain/terrain_scene.h"
using namespace ignis;
using namespace ignis::terrain;

int main() {
  World world;
  SceneSchema schema;
  register_core_components(world, schema);
  const TerrainComponents tc = register_terrain_components(world, schema);
  (void)tc;
  const std::string text = R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Transform":{"position":[0,0,0]},
    "Terrain":{"samples_x":129,"samples_z":129,"cell":1,"chunk_cells":32,"max_lod":3,"amplitude":10,"texture_size":128,"clustered":1}}}]})";
  std::vector<Entity> es = scene_from_string(world, schema, text);
  CHECK(es.size() == 1);
  const Entity terrain = es[0];
  SceneAssets assets;
  TerrainSystem sys;
  TerrainView view;
  view.position[0] = 64.f; view.position[1] = 30.f; view.position[2] = 64.f;
  auto clustered_chunks = [&] {
    size_t n = 0;
    for (const MeshData& m : assets.meshes) n += !m.clusters.empty();
    return n;
  };
  // 16 chunks, two cluster builds per update: the rest wait on their level-of-detail meshes
  CHECK(sys.update(world, assets, view));
  CHECK(clustered_chunks() == 2);
  for (int i = 0; i < 12; ++i) sys.update(world, assets, view);
  CHECK(clustered_chunks() == 16);
  size_t zero_lod = 0;
  world.each<TerrainChunk>([&](Entity, TerrainChunk& c) { zero_lod += c.lod == 0; });
  CHECK(zero_lod == 16);
  for (const MeshData& m : assets.meshes)
    if (!m.clusters.empty()) {
      CHECK(m.submeshes.size() == 1 && m.submeshes[0].cluster_count == m.clusters.size() && m.submeshes[0].first_index == 0);
      CHECK(m.indices.size() > m.submeshes[0].index_count);  // the hierarchy adds coarser levels after the leaves
    }

  // sculpt: vertices move at once (same buffers), the hierarchy follows once the edit pauses
  size_t sample_mesh = 0;
  for (size_t i = 0; i < assets.meshes.size(); ++i) if (!assets.meshes[i].clusters.empty()) { sample_mesh = i; break; }
  const size_t tris_before = assets.meshes[sample_mesh].indices.size();
  const uint32_t rev_before = assets.meshes[sample_mesh].revision;
  Brush b;
  b.mode = BrushMode::Raise; b.radius = 20.f; b.strength = 1.f;
  BrushResult r;
  for (int i = 0; i < 20; ++i) r = apply_brush(sys.data(terrain), b, 16.f, 16.f, 0.1f);
  sys.mark_dirty(terrain, r);
  sys.update(world, assets, view);
  const MeshData& m = assets.meshes[sample_mesh];
  CHECK(m.revision > rev_before && m.indices.size() == tris_before && !m.clusters.empty());
  const uint32_t rev_moved = m.revision;
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  for (int i = 0; i < 4; ++i) sys.update(world, assets, view);
  CHECK(assets.meshes[sample_mesh].revision > rev_moved && !assets.meshes[sample_mesh].clusters.empty());  // rebuilt
  CHECK(clustered_chunks() == 16);

  // scatter cells
  {
    ScatterComponents sc = register_scatter_components(world, schema);
    (void)sc;
    Scatter s;
    s.terrain = terrain; s.count = 800; s.kind = 1; s.clustered = 1; s.cell = 128.f; s.min_slope = 0.f; s.max_slope = 90.f; s.min_height = -1000.f; s.max_height = 1000.f; s.layer_min = 0.f;
    Entity se = world.create(Transform{}, s);
    ScatterSystem ss;
    propagate_transforms(world);
    for (int i = 0; i < 3; ++i) { ss.update(world, assets, &sys, 0.5f); propagate_transforms(world); }
    size_t cl = 0, big = 0;
    for (const MeshData& mm : assets.meshes) if (mm.submeshes.size() == 1 && mm.submeshes[0].material != 0 && mm.indices.size() > 3000) { ++big; cl += !mm.clusters.empty(); }
    std::printf("scatter: %zu big cell meshes, %zu clustered (%u instances)\n", big, cl, ss.instance_count(se));
    CHECK(ss.instance_count(se) > 100 && cl > 0);
  }
  std::puts("terrain cluster ok");
  return 0;
}
