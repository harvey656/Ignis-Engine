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

  // density mask: erasing a region removes the instances there, painting is bounded by the rules, the file round-trips, removing the mask restores everything
  {
    const uint32_t full = ss.instance_count(se);
    CHECK(!ss.mask(se) && !ss.paint_mask(se, 10.f, 10.f, 5.f, -1.f, 0.5f));
    CHECK(ss.create_mask(world, se, &ts, true));
    CHECK(world.get<Scatter>(se)->use_mask == 1);
    ss.update(world, assets, &ts, 0.02f);
    CHECK(ss.instance_count(se) == full);                              // a full mask changes nothing
    const ScatterMask* mk = ss.mask(se);
    CHECK(mk && mk->valid() && mk->sample(40.f, 40.f) > 0.99f);
    const float ex = ts.data(te)->hf.extent_x();
    CHECK(ss.paint_mask(se, ex * 0.5f, ex * 0.5f, ex * 0.3f, -1.f, 0.5f));  // clear a disc in the middle
    CHECK(mk->sample(ex * 0.5f, ex * 0.5f) < 0.01f && mk->sample(2.f, 2.f) > 0.99f);
    CHECK(!ss.update(world, assets, &ts, 0.1f));                       // strokes pause first
    CHECK(ss.update(world, assets, &ts, 0.4f));
    const uint32_t holed = ss.instance_count(se);
    CHECK(holed < full && holed > full / 4);
    CHECK(ss.mask_edited(se));
    const std::string path = "test_scatter.msk";
    std::string err;
    CHECK(ss.save_mask(se, path, &err) && !ss.mask_edited(se));
    ScatterMask back;
    CHECK(load_scatter_mask(&back, path, &err) && back.v == mk->v && back.nx == mk->nx);
    // a fresh system loads the file named by the component
    World& w2 = world;
    Scatter* live2 = w2.get<Scatter>(se);
    std::snprintf(live2->mask, sizeof live2->mask, "%s", path.c_str());
    ScatterSystem ss2;
    ss2.update(world, assets, &ts, 0.02f);
    CHECK(ss2.instance_count(se) == holed);
    // erase everything -> empty; painting back refills up to the rules
    ss.paint_mask(se, ex * 0.5f, ex * 0.5f, ex, -1.f, 1.f);
    ss.update(world, assets, &ts, 0.4f);
    CHECK(ss.instance_count(se) == 0);
    ss.paint_mask(se, ex * 0.5f, ex * 0.5f, ex, 1.f, 1.f);
    ss.update(world, assets, &ts, 0.4f);
    CHECK(ss.instance_count(se) == full);
    ss.remove_mask(world, se);
    ss.update(world, assets, &ts, 0.4f);
    CHECK(!ss.mask(se) && world.get<Scatter>(se)->use_mask == 0 && ss.instance_count(se) == full);
    std::remove(path.c_str());
    ss2.detach(world, assets);   // (the second system's cells are not the first's)
  }

  // destroying the entity takes its cells away
  world.destroy(se);
  ss.update(world, assets, &ts, 0.02f);
  cells = 0;
  world.each<ScatterCell>([&](Entity, ScatterCell&) { ++cells; });
  CHECK(cells == 0);

  // residency: instances are placed once, but only cells near the camera are baked into meshes; the far ones give the slot back and come back with the camera
  {
    Scatter sp3 = sp;
    sp3.seed = 99;
    const Entity s3 = world.create(Transform{}, sp3);
    ScatterSystem s3sys;
    s3sys.set_residency(20.f);
    const float cam_a[3] = {5.f, 20.f, 5.f}, cam_b[3] = {120.f, 20.f, 120.f};
    s3sys.set_camera(cam_a);
    const size_t slots_before = assets.meshes.size();
    CHECK(s3sys.update(world, assets, &ts, 0.02f));
    const uint32_t placed3 = s3sys.instance_count(s3);
    size_t cells3 = 0, shown = 0;
    world.each<ScatterCell>([&](Entity c, ScatterCell& sc) { if (sc.scatter == s3) { ++cells3; if (world.get<MeshRenderer>(c)->mesh != kNoAsset) ++shown; } });
    const uint32_t near_a = s3sys.resident_cells();
    std::printf("scatter residency: placed %u cells %zu shown %zu near %u\n", placed3, cells3, shown, near_a);
    CHECK(placed3 == 600 && cells3 >= 4 && shown == near_a && near_a >= 1 && near_a < cells3);
    const size_t slots_a = assets.meshes.size();
    CHECK(slots_a - slots_before == near_a);   // only the near cells took asset slots
    s3sys.set_camera(cam_b);
    CHECK(s3sys.update(world, assets, &ts, 0.02f));
    const uint32_t near_b = s3sys.resident_cells();
    CHECK(near_b >= 1 && near_b < cells3);
    CHECK(assets.meshes.size() <= slots_a + near_b);  // freed slots were reused where possible
    size_t emptied = 0;
    for (size_t i = slots_before; i < assets.meshes.size(); ++i) if (assets.meshes[i].vertices.empty()) ++emptied;
    CHECK(emptied == (assets.meshes.size() - slots_before) - near_b);
    CHECK(!s3sys.update(world, assets, &ts, 0.02f));  // camera still: nothing changes
    {  // cells entirely behind the camera are given back at a fraction of the radius
      s3sys.set_camera(cam_a);
      s3sys.set_residency(40.f);
      s3sys.update(world, assets, &ts, 0.02f);
      const uint32_t wide = s3sys.resident_cells();
      uint32_t fewest = wide;
      const float dirs[4][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
      for (const auto& d : dirs) {
        s3sys.set_view_direction(d, 0.05f);
        s3sys.update(world, assets, &ts, 0.02f);
        fewest = std::min(fewest, s3sys.resident_cells());
      }
      std::printf("scatter view-direction residency: %u cells without, fewest %u looking along an axis\n", wide, fewest);
      CHECK(wide >= 2 && fewest < wide);
    }
    s3sys.set_residency(0.f);
    CHECK(s3sys.update(world, assets, &ts, 0.02f) && s3sys.resident_cells() == cells3);
    world.destroy(s3);
    s3sys.update(world, assets, &ts, 0.02f);
  }

  // detach truncates the asset lists back
  world.create(Transform{}, sp);
  ss.update(world, assets, &ts, 0.02f);
  const size_t with = assets.meshes.size();
  ss.detach(world, assets);
  CHECK(assets.meshes.size() < with);
  ignis_world_destroy(cworld);
  std::printf("scatter OK\n");
  return 0;
}
