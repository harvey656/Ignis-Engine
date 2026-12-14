// Wind: the field, the flow grid around obstacles, the system (shelter map, time, re-solve, bodies) and the frame the renderer packs.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "render/scene_view.h"
#include "script/script_host.h"
#include "terrain/wind.h"
using namespace ignis;
using namespace ignis::terrain;

static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) < e; }

int main() {
  // field: mean speed along the direction, gusts bounded, turbulence zero-mean-ish, time moves it
  {
    Wind w;
    w.direction = 90.f; w.speed = 10.f; w.gust_strength = 0.5f; w.turbulence = 0.f;
    float lo = 1e9f, hi = -1e9f, sum = 0.f;
    int n = 0;
    for (int i = 0; i < 2000; ++i) {
      float v[2];
      wind_field(w, 3.f, float(i) * 0.37f, 0.f, nullptr, 0.f, v);
      CHECK(near(v[0], 0.f, 1e-3f));  // blows along +Z
      lo = std::min(lo, v[1]); hi = std::max(hi, v[1]); sum += v[1]; ++n;
    }
    CHECK(lo >= 10.f * 0.5f - 1e-3f && hi <= 10.f * 1.5f + 1e-3f && hi - lo > 5.f);  // 10 m/s +- 50 %
    CHECK(sum / float(n) > 8.f && sum / float(n) < 12.f);
    float a[2], b[2];
    wind_field(w, 1.f, 2.f, 0.f, nullptr, 0.f, a);
    wind_field(w, 1.f, 2.f, 1.3f, nullptr, 0.f, b);
    CHECK(a[1] != b[1]);
    w.turbulence = 0.5f;
    wind_field(w, 1.f, 2.f, 0.f, nullptr, 0.f, a);
    wind_field(w, 1.f, 2.f, 0.f, nullptr, 0.4f, b);
    CHECK(a[0] != b[0] || a[1] != b[1]);  // phase decorrelates turbulence
    const float shelter[2] = {0.f, 0.f};
    wind_field(w, 1.f, 2.f, 0.f, shelter, 0.f, a);
    CHECK(near(a[0], 0.f) && near(a[1], 0.f));  // fully sheltered: calm
  }

  // flow grid: a wall across the wind makes a calm lee and deflects the flow around / over it
  {
    WindGrid g;
    auto ground = [](float x, float z) { return (x > 30.f && x < 38.f && z > 14.f && z < 50.f) ? 12.f : 0.f; };  // a wall 8 m thick, 36 m long, 12 m high
    wind_grid_build(&g, 0.f, 0.f, 80.f, 64.f, -2.f, 30.f, 2.f, ground);
    CHECK(g.nx == 40 && g.nz == 32 && g.ny == 16);
    size_t solid = 0;
    for (uint8_t s : g.solid) solid += s;
    CHECK(solid > 100);
    const float dir[2] = {1.f, 0.f};
    wind_grid_solve(&g, dir, 60);
    std::vector<float> map;
    wind_grid_map(g, 3.f, ground, &map);
    auto at = [&](float x, float z, int c) { return map[(size_t(uint32_t(z / g.cell)) * g.nx + uint32_t(x / g.cell)) * 2 + size_t(c)]; };
    const float windward = at(10.f, 32.f, 0), lee = at(41.f, 32.f, 0), side = at(34.f, 4.f, 0);
    CHECK(windward > 0.5f);                       // open ground still sees the wind
    CHECK(lee < windward * 0.8f);                 // behind the wall it is weaker
    CHECK(side > 0.3f);                           // beside the wall it blows
    // flow goes around the wall's end: the cell just past the corner has a z component away from the wall's middle
    CHECK(std::fabs(at(40.f, 12.f, 1)) > 0.01f);
    for (size_t c = 0; c < g.solid.size(); ++c) if (g.solid[c]) CHECK(g.u[c] == 0.f && g.w[c] == 0.f);
    // no obstacles: uniform flow stays uniform
    WindGrid f;
    wind_grid_build(&f, 0.f, 0.f, 40.f, 40.f, 0.f, 20.f, 4.f, [](float, float) { return -1e9f; });
    wind_grid_solve(&f, dir, 20);
    for (size_t c = 0; c < f.u.size(); ++c) CHECK(near(f.u[c], 1.f, 1e-3f) && near(f.w[c], 0.f, 1e-3f));
  }

  // the system on a terrain
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  register_terrain_components(world, schema);
  register_wind_components(world, schema);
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

  WindSystem ws;
  CHECK(!ws.update(world, &ts, 0.016f) && !ws.active() && ws.frame() == nullptr);  // no Wind entity: nothing to do
  float calm[3] = {1, 1, 1};
  ws.sample(1.f, 1.f, 1.f, calm);
  CHECK(calm[0] == 0.f && calm[2] == 0.f);

  Wind wp;
  wp.direction = 30.f; wp.speed = 8.f; wp.grid_cell = 4.f;
  const Entity we = world.create(Transform{}, wp);
  CHECK(ws.update(world, &ts, 0.016f) && ws.active() && ws.frame());
  CHECK(ws.solves() == 1 && world.get<Wind>(we)->ready == 1);
  const WindFrame* f = ws.frame();
  CHECK(f->map_nx == 32 && f->map_nz == 32 && f->map.size() == 32u * 32u * 2u);  // 128 m / 4 m
  CHECK(near(f->v[0], std::cos(30.f * 3.14159265f / 180.f)) && near(f->v[1], 0.5f) && f->v[3] == 8.f);
  CHECK(f->v[14] == 4.f);
  // the map is not the plain free stream everywhere (terrain relief), and the CPU twin follows it
  {
    float lo = 1e9f, hi = -1e9f;
    for (size_t i = 0; i < f->map.size(); i += 2) { const float m = std::sqrt(f->map[i] * f->map[i] + f->map[i + 1] * f->map[i + 1]); lo = std::min(lo, m); hi = std::max(hi, m); }
    CHECK(hi - lo > 0.05f);
    float v[3];
    ws.sample(64.f, 20.f, 64.f, v);
    CHECK(std::isfinite(v[0]) && std::isfinite(v[2]) && (std::fabs(v[0]) + std::fabs(v[2])) > 0.01f);
  }
  // time advances; a paused wind holds
  const float t0 = ws.time();
  ws.update(world, &ts, 0.5f);
  CHECK(near(ws.time(), t0 + 0.5f));
  world.get<Wind>(we)->paused = 1;
  ws.update(world, &ts, 0.5f);
  CHECK(near(ws.time(), t0 + 0.5f));
  world.get<Wind>(we)->paused = 0;
  // speed / gust changes do not re-solve; a direction change does (after the quiet time); a terrain edit too
  const uint32_t solves = ws.solves();
  world.get<Wind>(we)->speed = 12.f;
  ws.update(world, &ts, 0.1f);
  CHECK(ws.solves() == solves && ws.frame()->v[3] == 12.f);
  world.get<Wind>(we)->direction = 100.f;
  ws.update(world, &ts, 0.1f);
  CHECK(ws.solves() == solves);   // debounced
  ws.update(world, &ts, 0.5f);
  CHECK(ws.solves() == solves + 1);
  ts.data(te)->hf.revision++;
  ws.update(world, &ts, 0.1f);
  ws.update(world, &ts, 0.5f);
  CHECK(ws.solves() == solves + 2);
  // shelter off: no map
  world.get<Wind>(we)->shelter = 0;
  ws.update(world, &ts, 0.1f);
  ws.update(world, &ts, 0.5f);
  CHECK(ws.frame()->map_nx == 0 && ws.frame()->map.empty());

  // the renderer packs the frame (and the map after the palette)
  {
    WindSystem w2;
    world.get<Wind>(we)->shelter = 1;
    w2.update(world, &ts, 0.016f);
    DrawList dl;
    SceneAssets a2;
    std::vector<SceneLight> lights;
    Environment env;
    SceneBlockInputs in;
    in.list = &dl; in.assets = &a2; in.lights = &lights; in.env = &env; in.wind = w2.frame();
    std::vector<float> block;
    pack_scene_block(in, [](const MaterialData&, int) { return 0u; }, &block);
    using namespace sceneblock;
    CHECK(near(block[size_t(kWind) * 4 + 3], w2.frame()->v[3]) && near(block[size_t(kWind) * 4 + 4 + 3], w2.frame()->v[7]));
    uint32_t nx, base;
    std::memcpy(&nx, &block[size_t(kWind + 2) * 4 + 2], 4);
    std::memcpy(&base, &block[size_t(kWind + 3) * 4 + 3], 4);
    CHECK(nx == 32 && base >= kMaterials);
    CHECK(block.size() >= (size_t(base) + 32u * 32u / 2u) * 4u);
    CHECK(near(block[size_t(base) * 4], w2.frame()->map[0]) && near(block[size_t(base) * 4 + 1], w2.frame()->map[1]));
    in.wind = nullptr;
    pack_scene_block(in, [](const MaterialData&, int) { return 0u; }, &block);
    CHECK(block[size_t(kWind) * 4 + 3] == 0.f);  // still air without a wind frame
  }

  // bodies with WindDrag are pushed; others are not
  {
    world.get<Wind>(we)->shelter = 0;
    world.get<Wind>(we)->direction = 0.f;
    world.get<Wind>(we)->speed = 10.f;
    world.get<Wind>(we)->gust_strength = 0.f;
    world.get<Wind>(we)->turbulence = 0.f;
    RigidBody rb;
    rb.mass = 1.f;
    Transform tr;
    tr.position[0] = 30.f; tr.position[1] = 60.f; tr.position[2] = 30.f;
    const Entity pushed = world.create(tr, rb, WindDrag{4.f});
    const Entity plain = world.create(tr, rb);
    ignis_propagate_transforms(cworld);
    WindSystem w3;
    for (int i = 0; i < 120; ++i) w3.update(world, &ts, 1.f / 60.f);
    CHECK(world.get<RigidBody>(pushed)->linear_velocity[0] > 8.f);
    CHECK(world.get<RigidBody>(plain)->linear_velocity[0] == 0.f);
  }
  ignis_world_destroy(cworld);
  std::puts("wind OK");
  return 0;
}
