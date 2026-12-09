// Terrain ground queries through the script host ABI (IgnisHost::terrain_height / terrain_raycast).
#include <cmath>
#include <cstdio>

#include "check.h"
#include "script/script_host.h"
using namespace ignis;

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  const terrain::TerrainComponents tc = terrain::register_terrain_components(world, schema);
  (void)tc;
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, terrain_raycast) + sizeof(void*));
  float y = 0, n[3] = {};
  CHECK(host.terrain_height(host.user, 10.f, 10.f, &y, n) == 0);  // no terrain system: refused, no crash

  terrain::TerrainSystem sys;
  hs.terrain = &sys;
  CHECK(host.terrain_height(host.user, 10.f, 10.f, &y, n) == 0);  // no terrain entity yet

  terrain::Terrain t;
  t.samples_x = t.samples_z = 65;
  t.chunk_cells = 16;
  t.texture_size = 128;
  t.cell = 2.f;
  Transform tr;
  tr.position[0] = 100.f; tr.position[1] = 5.f; tr.position[2] = -50.f;  // the terrain entity's Transform applies to the answers
  const Entity e = world.create(tr, t);
  terrain::TerrainView tv;
  tv.position[0] = 100.f; tv.position[1] = 80.f; tv.position[2] = -50.f;
  ignis_propagate_transforms(cworld);
  sys.update(world, assets, tv);
  ignis_propagate_transforms(cworld);

  CHECK(host.terrain_height(host.user, 140.f, 0.f, &y, n) == 1);
  float ly = 0;
  CHECK(sys.data(e)->hf.height_at(40.f, 50.f) == sys.data(e)->hf.height_at(40.f, 50.f));
  ly = sys.data(e)->hf.height_at(40.f, 50.f);
  CHECK(std::fabs(y - (ly + 5.f)) < 1e-3f);                           // local height + the entity's offset
  CHECK(n[1] > 0.f && std::fabs(std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) - 1.f) < 1e-3f);
  CHECK(host.terrain_height(host.user, 140.f, 0.f, &y, nullptr) == 1);  // normal is optional
  CHECK(host.terrain_height(host.user, 1000.f, 0.f, &y, n) == 0);       // outside the footprint

  const float o[3] = {140.f, y + 60.f, 0.f}, d[3] = {0.f, -1.f, 0.f};
  IgnisRayHit hit{};
  CHECK(host.terrain_raycast(host.user, o, d, 500.f, &hit) == 1);
  CHECK(std::fabs(hit.point[1] - y) < 1e-2f && std::fabs(hit.distance - 60.f) < 1e-2f);
  CHECK(hit.entity.index == e.index && hit.entity.generation == e.generation && hit.normal[1] > 0.f);
  CHECK(host.terrain_raycast(host.user, o, d, 10.f, &hit) == 0);        // too short
  const float up[3] = {0.f, 1.f, 0.f};
  CHECK(host.terrain_raycast(host.user, o, up, 500.f, &hit) == 0);      // pointing away

  ignis_world_destroy(cworld);
  std::puts("terrain_host OK");
  return 0;
}
