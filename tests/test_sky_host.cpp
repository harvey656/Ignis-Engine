// The sky and weather through the script host ABI (IgnisHost::sky_info / sky_set_time / sky_set_time_speed / weather_set / clouds_get / clouds_set).
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "script/script_host.h"
using namespace ignis;

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  sky::register_sky_components(world, schema);
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, clouds_set) + sizeof(void*));
  IgnisSkyInfo info{};
  IgnisCloudSettings cs{};
  // no sky system: refused, no crash
  CHECK(host.sky_info(host.user, &info) == 0);
  CHECK(host.clouds_get(host.user, &cs) == 0 && host.clouds_set(host.user, &cs) == IGNIS_ERR_INVALID_ARG);
  CHECK(host.sky_set_time(host.user, 12.f) == IGNIS_ERR_INVALID_ARG && host.weather_set(host.user, "storm", 1.f) == IGNIS_ERR_INVALID_ARG);

  sky::SkySystem sys;
  hs.sky = &sys;
  sys.update(world, 0.f, true);
  CHECK(host.sky_info(host.user, &info) == 0);   // no Sky entity yet
  CHECK(host.sky_set_time(host.user, 12.f) == IGNIS_ERR_INVALID_ARG && host.sky_set_time_speed(host.user, 60.f) == IGNIS_ERR_INVALID_ARG);

  sky::Sky s;
  s.year = 2026; s.month = 6; s.day = 21; s.time = 12.f; s.utc_offset = 2.f; s.latitude = 48.f; s.longitude = 11.f;
  const Entity se = world.create(s);
  sys.update(world, 0.f, true);
  CHECK(host.sky_info(host.user, &info) == 1);
  CHECK(info.year == 2026 && info.month == 6 && info.day == 21 && std::fabs(info.hours - 12.f) < 1e-3f);
  CHECK(info.sun_elevation > 50.f && !info.night && info.sun_dir[1] > 0.8f && info.light[0] > 1.f && info.cloud_coverage == 0.f);
  CHECK(info.weather[0] == 0 && info.weather_progress == 1.f && info.wind == 0.f);
  CHECK(host.sky_info(host.user, nullptr) == 0);
  CHECK(host.clouds_get(host.user, &cs) == 0);   // a sky without clouds

  // the clouds' settings: read, change, refused garbage
  world.add(se, sky::Clouds{});
  CHECK(host.clouds_get(host.user, &cs) == 1 && cs.mode == 2 && cs.quality == 2 && cs.resolution == 0 && !cs.temporal);
  CHECK(std::fabs(cs.coverage - 0.45f) < 1e-6f && cs.type == 2.f && std::fabs(cs.light_shafts - 0.5f) < 1e-6f);
  CHECK(host.clouds_get(host.user, nullptr) == 0 && host.clouds_set(host.user, nullptr) == IGNIS_ERR_INVALID_ARG);
  cs.mode = 1; cs.resolution = 1; cs.temporal = 1; cs.coverage = 0.8f; cs.type = 0.5f; cs.light_shafts = 0.f;
  CHECK(host.clouds_set(host.user, &cs) == IGNIS_OK);
  const sky::Clouds* wc = world.get<sky::Clouds>(se);
  CHECK(wc->mode == 1 && wc->resolution == 1 && wc->temporal == 1 && wc->coverage == 0.8f && wc->type == 0.5f && world.get<sky::Sky>(se)->light_shafts == 0.f);
  sys.update(world, 0.f, true);
  CHECK(host.sky_info(host.user, &info) == 1 && std::fabs(info.cloud_coverage - 0.8f) < 1e-6f);
  IgnisCloudSettings bad = cs;
  bad.coverage = NAN;
  CHECK(host.clouds_set(host.user, &bad) == IGNIS_ERR_INVALID_ARG && world.get<sky::Clouds>(se)->coverage == 0.8f);
  cs.mode = 2; cs.resolution = 0; cs.temporal = 0; cs.coverage = 0.45f; cs.type = 2.f; cs.light_shafts = 0.5f;
  CHECK(host.clouds_set(host.user, &cs) == IGNIS_OK);
  world.remove<sky::Clouds>(se);
  sys.update(world, 0.f, true);

  // the clock: midnight of the same day, then a speed
  CHECK(host.sky_set_time(host.user, 0.5f) == IGNIS_OK);
  sys.update(world, 0.f, true);
  CHECK(host.sky_info(host.user, &info) == 1 && std::fabs(info.hours - 0.5f) < 1e-3f && info.day == 21 && info.sun_elevation < 0.f);
  CHECK(info.star_visibility > 0.5f);
  CHECK(host.sky_set_time(host.user, NAN) == IGNIS_ERR_INVALID_ARG);
  CHECK(host.sky_set_time_speed(host.user, 3600.f) == IGNIS_OK && world.get<sky::Sky>(se)->time_speed == 3600.f);
  CHECK(host.sky_set_time_speed(host.user, INFINITY) == IGNIS_ERR_INVALID_ARG);
  sys.update(world, 1.f, true);   // an hour of game time
  CHECK(host.sky_info(host.user, &info) == 1 && std::fabs(info.hours - 1.5f) < 1e-3f);
  CHECK(host.sky_set_time_speed(host.user, 0.f) == IGNIS_OK);

  // the weather: added on demand, blended over the given time
  CHECK(host.weather_set(host.user, "snow", 1.f) == IGNIS_ERR_INVALID_ARG && host.weather_set(host.user, nullptr, 1.f) == IGNIS_ERR_INVALID_ARG);
  CHECK(!world.get<sky::Weather>(se));
  CHECK(host.sky_set_time(host.user, 14.f) == IGNIS_OK);
  CHECK(host.weather_set(host.user, "storm", 4.f) == IGNIS_OK && world.get<sky::Weather>(se) && !std::strcmp(world.get<sky::Weather>(se)->preset, "storm"));
  sys.update(world, 1.f, true);   // (update() takes at most a second per call)
  sys.update(world, 1.f, true);
  CHECK(host.sky_info(host.user, &info) == 1 && !std::strcmp(info.weather, "storm") && std::fabs(info.weather_progress - 0.5f) < 1e-4f);
  CHECK(info.cloud_coverage > 0.2f && info.cloud_coverage < 0.97f && info.wind > 0.f);
  sys.update(world, 1.f, true);
  sys.update(world, 1.f, true);
  CHECK(host.sky_info(host.user, &info) == 1 && info.weather_progress == 1.f && std::fabs(info.cloud_coverage - 0.97f) < 1e-5f);
  CHECK(std::fabs(info.wind - 16.f) < 1e-4f && info.cloud_transmittance >= 0.f && info.cloud_transmittance < 1.f);
  CHECK(host.weather_set(host.user, "clear", 0.f) == IGNIS_OK);   // at once
  sys.update(world, 0.1f, true);
  CHECK(host.sky_info(host.user, &info) == 1 && info.weather_progress == 1.f && info.cloud_coverage == 0.f && !std::strcmp(info.weather, "clear"));

  ignis_world_destroy(cworld);
  std::puts("sky_host OK");
  return 0;
}
