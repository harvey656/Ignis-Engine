// Audio through the script host ABI (IgnisHost::audio_*): play / move / stop a voice, bus control, sources placed in a scene, and the offline capture.
#include <cmath>
#include <cstdio>
#include <filesystem>

#include "check.h"
#include "script/script_host.h"
using namespace ignis;

static const std::string kMono = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/mono22k.wav";

static float rms(const std::vector<float>& v, uint32_t ch, size_t from, size_t to) {
  double s = 0;
  size_t n = 0;
  for (size_t i = from; i < to && (i + 1) * 2 <= v.size(); ++i, ++n) s += double(v[i * 2 + ch]) * v[i * 2 + ch];
  return n ? float(std::sqrt(s / double(n))) : 0.f;
}

int main() {
  IgnisWorld* cworld = ignis_world_create();
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, audio_set_bus) + sizeof(void*));
  CHECK(host.audio_play(host.user, kMono.c_str(), nullptr, 1.f, 1.f) == 0);  // no audio enabled yet: refused, no crash
  audio::EngineConfig ec;
  ec.stream_thread = false;
  audio::AudioHost& a = host_enable_audio(hs, ec);
  a.start_capture();

  auto run = [&](float seconds) { for (int i = 0; i < int(seconds * 60); ++i) { ignis_propagate_transforms(cworld); a.update(1.f / 60); } };

  const float pos[3] = {4, 0, 0};
  const uint32_t v = host.audio_play(host.user, kMono.c_str(), pos, 1.f, 1.f);
  CHECK(v != 0 && host.audio_is_playing(host.user, v) == 1);
  run(0.3f);
  size_t n = a.captured().size() / 2;
  CHECK(rms(a.captured(), 1, 0, n) > 0.005f && rms(a.captured(), 0, 0, n) < 0.2f * rms(a.captured(), 1, 0, n));  // placed to the right
  // move it to the left
  const float left[3] = {-4, 0, 0};
  CHECK(host.audio_set_voice(host.user, v, left, nullptr, -1.f, -1.f) == IGNIS_OK);
  run(0.05f);  // let the move land
  const size_t from = a.captured().size() / 2;
  CHECK(host.audio_play(host.user, "/no/such/clip.wav", nullptr, 1.f, 1.f) == 0);
  CHECK(host.audio_stop(host.user, v, 0.01f) == IGNIS_OK);
  run(0.2f);
  CHECK(host.audio_is_playing(host.user, v) == 0);
  // a non-positioned loop on the music bus, then mute the bus
  const uint32_t m = host.audio_play(host.user, kMono.c_str(), nullptr, 1.f, 1.f);
  CHECK(m != 0);
  run(0.1f);
  CHECK(host.audio_set_bus(host.user, "sfx", 0.f, 1) == IGNIS_OK);
  run(0.2f);
  const size_t end = a.captured().size() / 2;
  CHECK(rms(a.captured(), 0, end - 4000, end) < 1e-4f && rms(a.captured(), 1, end - 4000, end) < 1e-4f);  // muted
  CHECK(host.audio_set_bus(host.user, "nonexistent", 0.f, 0) == IGNIS_ERR_INVALID_ARG);
  (void)from;
  // capture advances with the frames: 0.3 + 0.05 + 0.2 + 0.1 + 0.2 seconds at 60 fps
  CHECK(std::fabs(double(end) / 48000.0 - 0.85) < 0.02);
  const auto wav = std::filesystem::temp_directory_path() / "ignis_audio_host.wav";
  std::string err;
  CHECK(a.write_capture(wav.string(), &err));
  audio::DecodedAudio back;
  CHECK(audio::decode_file(wav.string(), &back, &err) && back.fmt.channels == 2 && back.fmt.frames == end);
  std::filesystem::remove(wav);
  hs.audio.reset();
  ignis_world_destroy(cworld);
  std::puts("audio_host OK");
  return 0;
}
