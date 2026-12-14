// Navigation through the script host ABI (IgnisHost::nav_*): queries, agent control, obstacles, and graceful refusal without a mesh.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "nav/nav_scene.h"
#include "script/script_host.h"
using namespace ignis;

static bool near(float a, float b, float e = 0.1f) { return std::fabs(a - b) <= e; }

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  const nav::NavComponents nc = nav::register_nav_components(world, schema);
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, nav_remove_obstacle) + sizeof(void*));

  const float a[3] = {-10, 0, 0}, b[3] = {10, 0, 0};
  IgnisNavPoint pts[16];
  uint32_t complete = 7;
  CHECK(host.nav_find_path(host.user, a, b, nullptr, pts, 16, &complete) == 0 && complete == 0);   // no NavSystem: refused
  nav::NavSystem sys(nc);
  hs.nav = &sys;
  CHECK(host.nav_find_path(host.user, a, b, nullptr, pts, 16, &complete) == 0);                     // no mesh yet
  float out[3];
  CHECK(host.nav_nearest_point(host.user, a, nullptr, out) == 0 && host.nav_random_point(host.user, a, 5.f, 1, out) == 0);
  CHECK(host.nav_add_obstacle(host.user, a, b, nullptr, 0) == 0);

  // a floor with a wall across the middle (gap at z > 8)
  {
    Transform floor_t; floor_t.position[1] = -0.5f;
    Collider floor_c; floor_c.size[0] = 30; floor_c.size[1] = 0.5f; floor_c.size[2] = 30;
    world.create(floor_t, floor_c);
    Transform wall_t; wall_t.position[1] = 2.f; wall_t.position[2] = -11.f;
    Collider wall_c; wall_c.size[0] = 0.5f; wall_c.size[1] = 2.f; wall_c.size[2] = 19.f;
    world.create(wall_t, wall_c);
    Transform vt; vt.position[1] = 5.f;
    nav::NavMeshVolume vol; vol.size[0] = 60; vol.size[1] = 30; vol.size[2] = 60;
    world.create(vt, vol);
  }
  ignis_propagate_transforms(cworld);
  sys.update(world, 1.f / 30, nav::NavInputs{});
  CHECK(sys.ready());

  const uint32_t n = host.nav_find_path(host.user, a, b, nullptr, pts, 16, &complete);
  CHECK(n >= 3 && complete == 1);
  CHECK(near(pts[0].p[0], -10) && near(pts[n - 1].p[0], 10) && pts[0].flag == 0);
  CHECK(host.nav_find_path(host.user, a, b, nullptr, pts, 2, &complete) == 2);                      // truncated to `max`
  // exclude ground entirely: nothing to walk on
  IgnisNavFilter none{};
  none.include = 0;
  CHECK(host.nav_find_path(host.user, a, b, &none, pts, 16, &complete) == 0);

  float t = 0, hit[3], nrm[3];
  CHECK(host.nav_raycast(host.user, a, b, nullptr, &t, hit, nrm) == 1 && t > 0.2f && t < 0.8f && near(std::fabs(nrm[0]), 1.f, 0.01f));
  const float c[3] = {-10, 0, 20}, d[3] = {10, 0, 20};
  CHECK(host.nav_raycast(host.user, c, d, nullptr, &t, hit, nrm) == 0 && near(t, 1.f, 0.001f));    // clear way beyond the wall's end

  const float far[3] = {500, 0, 500};
  CHECK(host.nav_nearest_point(host.user, far, nullptr, out) == 0);
  const float near_p[3] = {3, 0.5f, 3};
  CHECK(host.nav_nearest_point(host.user, near_p, nullptr, out) == 1 && near(out[1], 0.f, 0.05f));
  for (uint32_t i = 0; i < 40; ++i) {
    CHECK(host.nav_random_point(host.user, near_p, 6.f, i, out) == 1);
    CHECK(std::sqrt((out[0] - 3) * (out[0] - 3) + (out[2] - 3) * (out[2] - 3)) <= 6.f + 1e-3f && near(out[1], 0.f, 0.05f));
  }

  // agents: move_to / stop / info
  Transform at; at.position[0] = -10.f;
  const Entity agent = world.create(at, nav::NavAgent{});
  const IgnisEntity ia{agent.index, agent.generation};
  IgnisNavAgentInfo info{};
  CHECK(host.nav_agent_info(host.user, ia, &info) == 1 && info.state == 0);
  CHECK(host.nav_move_to(host.user, ia, b) == IGNIS_OK);
  for (int i = 0; i < 30; ++i) { ignis_propagate_transforms(cworld); sys.update(world, 1.f / 30, nav::NavInputs{}); }
  CHECK(host.nav_agent_info(host.user, ia, &info) == 1 && info.state == 1 && info.remaining > 10.f && info.position[0] > -9.f);
  CHECK(host.nav_stop(host.user, ia) == IGNIS_OK);
  for (int i = 0; i < 30; ++i) { ignis_propagate_transforms(cworld); sys.update(world, 1.f / 30, nav::NavInputs{}); }
  CHECK(host.nav_agent_info(host.user, ia, &info) == 1 && info.state == 0);
  const IgnisEntity bogus{9999, 1};
  CHECK(host.nav_move_to(host.user, bogus, b) != IGNIS_OK && host.nav_stop(host.user, bogus) != IGNIS_OK && host.nav_agent_info(host.user, bogus, &info) == 0);

  // obstacles: close the gap beyond the wall's end; the way is gone
  const float oc[3] = {0, 1, 19}, oh[3] = {1, 1, 12};
  const uint32_t ob = host.nav_add_obstacle(host.user, oc, oh, nullptr, 0);
  CHECK(ob != 0);
  sys.update(world, 1.f / 30, nav::NavInputs{});
  for (int i = 0; i < 8; ++i) sys.update(world, 1.f / 30, nav::NavInputs{});
  CHECK(host.nav_find_path(host.user, a, b, nullptr, pts, 16, &complete) >= 1 && complete == 0);
  CHECK(host.nav_remove_obstacle(host.user, ob) == IGNIS_OK && host.nav_remove_obstacle(host.user, ob) != IGNIS_OK);
  for (int i = 0; i < 8; ++i) sys.update(world, 1.f / 30, nav::NavInputs{});
  CHECK(host.nav_find_path(host.user, a, b, nullptr, pts, 16, &complete) >= 3 && complete == 1);
  const float cyl_c[3] = {0, 1, 12}, cyl_h[3] = {2.5f, 1.f, 2.5f};
  CHECK(host.nav_add_obstacle(host.user, cyl_c, cyl_h, nullptr, 1) != 0);

  ignis_world_destroy(cworld);
  std::printf("nav_host ok\n");
  return 0;
}
