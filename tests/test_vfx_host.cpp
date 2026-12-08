// Particle effects through the script host ABI (IgnisHost::vfx_*) and the sound hooks of the emitters playing through the audio engine.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "script/script_host.h"
using namespace ignis;

static const std::string kMono = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/mono22k.wav";

static float rms(const std::vector<float>& v) {
  double s = 0;
  for (float x : v) s += double(x) * x;
  return v.empty() ? 0.f : float(std::sqrt(s / double(v.size())));
}

int main() {
  const auto dir = std::filesystem::temp_directory_path() / "ignis_vfx_host";
  std::filesystem::create_directories(dir);
  const std::string fx = (dir / "pop.vfx").string();
  {
    std::ofstream f(fx);
    f << R"({ "format": "ignis-vfx", "version": 1, "duration": 1, "loop": false, "seed": 3, "emitters": [
      { "name": "a", "max_particles": 50, "rate": 0, "lifetime": [0.3, 0.3], "speed": [1, 1],
        "sounds": [ { "on": "birth", "sound": ")" << kMono << R"(", "min_interval": 0.5 } ] },
      { "name": "b", "max_particles": 50, "rate": 0, "lifetime": [0.3, 0.3], "speed": [1, 1] } ] })";
  }
  IgnisWorld* cworld = ignis_world_create();
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, vfx_is_alive) + sizeof(void*));
  CHECK(host.vfx_spawn(host.user, fx.c_str(), nullptr, 0) == 0);  // particle effects not enabled yet: refused, no crash
  audio::EngineConfig ec;
  ec.stream_thread = false;
  audio::AudioHost& a = host_enable_audio(hs, ec);
  a.start_capture();
  VfxHost& v = host_enable_vfx(hs);  // enabled after audio: the sound hooks still get bound

  auto run = [&](float seconds) { for (int i = 0; i < int(seconds * 60); ++i) { ignis_propagate_transforms(cworld); v.update(1.f / 60); a.update(1.f / 60); } };

  const uint32_t h = host.vfx_spawn(host.user, fx.c_str(), nullptr, 0);
  CHECK(h != 0 && host.vfx_is_alive(host.user, h) == 1);
  CHECK(host.vfx_spawn(host.user, "/no/such/effect.vfx", nullptr, 0) == 0);
  CHECK(host.vfx_burst(host.user, h, "nope", 5) == IGNIS_OK);  // unknown emitter: ignored
  CHECK(host.vfx_burst(host.user, 999, "a", 5) == IGNIS_ERR_INVALID_ARG);
  run(0.1f);
  CHECK(v.system.particle_count() == 0);
  CHECK(host.vfx_burst(host.user, h, "b", 20) == IGNIS_OK);
  run(0.1f);
  CHECK(v.system.particle_count() == 20);
  CHECK(rms(a.captured()) < 1e-4f);          // emitter b has no sound
  const float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 3, 0, 0, 1};
  CHECK(host.vfx_move(host.user, h, m) == IGNIS_OK);
  CHECK(host.vfx_burst(host.user, h, "a", 10) == IGNIS_OK);  // births: one sound (min_interval limits the 10 births to a single play)
  run(0.3f);
  CHECK(v.sounds.played() == 1);
  CHECK(rms(a.captured()) > 0.005f);
  CHECK(host.vfx_stop(host.user, h) == IGNIS_OK);
  run(1.f);
  CHECK(host.vfx_is_alive(host.user, h) == 0);
  CHECK(host.vfx_stop(host.user, h) == IGNIS_ERR_INVALID_ARG);

  hs.vfx.reset();
  hs.audio.reset();
  ignis_world_destroy(cworld);
  std::filesystem::remove_all(dir);
  std::puts("vfx_host OK");
  return 0;
}
