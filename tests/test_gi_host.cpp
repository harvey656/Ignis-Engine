// Lumina GI through the script host ABI (IgnisHost::gi_info / gi_sample / gi_set_quality / gi_reset): a GiVolume under an open sky, sampled
// inside and outside, its quality changed and its probes forgotten.
#include <cstdio>

#include "check.h"
#include "gi/gi_component.h"
#include "script/script_host.h"
using namespace ignis;

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneAssets assets;
  GiSystem gi;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost h{};
  fill_host(h, hs);
  CHECK(h.size >= offsetof(IgnisHost, gi_reset) + sizeof(void*));
  IgnisGiInfo info{};
  float out[4];
  const float p[3] = {0, 1, 0}, up[3] = {0, 1, 0}, far[3] = {100, 1, 0};
  CHECK(h.gi_info(h.user, &info) == 0 && h.gi_sample(h.user, p, up, out) == 0 && h.gi_reset(h.user) == IGNIS_ERR_INVALID_ARG);   // no GiSystem
  hs.gi = &gi;
  CHECK(h.gi_info(h.user, &info) == 0);   // no volume yet

  Transform t;
  t.position[1] = 1.f;
  GiVolume v;
  v.size[0] = v.size[1] = v.size[2] = 4.f;
  v.spacing = 2.f;
  v.probes_per_frame = 0;
  v.intensity = 2.f;
  world.create(t, v);
  propagate_transforms(world);
  SceneRenderOptions ro;
  for (int c = 0; c < 3; ++c) ro.env.sky_top[c] = ro.env.sky_horizon[c] = ro.env.ground[c] = 0.25f;   // a uniform sky
  ro.env.intensity = 1.f;
  gi.update(world, assets, ro);
  CHECK(h.gi_info(h.user, &info) == 1);
  std::printf("gi_info: %u probes (%u active), %u levels, quality %u, reflections %u, %llu updates\n", info.probes, info.active_probes, info.levels, info.quality,
              info.reflections, (unsigned long long)info.probe_updates);
  CHECK(info.probes == 8 && info.active_probes == 8 && info.levels == 1 && info.quality == 2 && info.reflections == 1 && info.probe_updates > 0);
  CHECK(h.gi_sample(h.user, p, up, out) == 1);
  std::printf("gi_sample: (%.3f %.3f %.3f) cover %.2f\n", out[0], out[1], out[2], out[3]);
  CHECK(out[3] == 1.f && out[0] > 0.45f && out[0] < 0.55f && out[1] == out[0]);   // 0.25 x intensity 2
  CHECK(h.gi_sample(h.user, far, up, out) == 0 && out[3] == 0.f);
  const float zero[3] = {0, 0, 0};
  CHECK(h.gi_sample(h.user, p, zero, out) == 0);   // no normal
  CHECK(h.gi_set_quality(h.user, 4) == IGNIS_ERR_INVALID_ARG && h.gi_set_quality(h.user, 0) == IGNIS_OK);
  gi.update(world, assets, ro);
  CHECK(h.gi_info(h.user, &info) == 1 && info.quality == 0 && info.reflections == 0);
  CHECK(h.gi_reset(h.user) == IGNIS_OK && h.gi_info(h.user, &info) == 0);   // forgotten until the next update
  gi.update(world, assets, ro);
  CHECK(h.gi_info(h.user, &info) == 1);
  ignis_world_destroy(cworld);
  std::printf("gi_host: ok\n");
  return 0;
}
