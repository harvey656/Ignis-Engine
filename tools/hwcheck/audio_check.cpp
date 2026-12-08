// ignis_audiocheck: opens the default audio output device and plays a test sequence through the real engine: a 440 Hz tone panned left, then right, then
// centre (so you can hear that the channels are the right way round), and verifies that the device pulls audio at the pace it should.
//   ignis_audiocheck [--seconds S] [--silent] [--report FILE]
// Exit code: 0 pass, 1 fail, 77 skipped (no output device). With SDL_AUDIODRIVER=dummy it runs without hardware (used by CI).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "audio/engine.h"
#include "platform/audio_device.h"

using namespace ignis;
using clk = std::chrono::steady_clock;

int main(int argc, char** argv) {
  double seconds = 2.4;
  bool silent = false;
  std::string report;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atof(argv[++i]);
    else if (!std::strcmp(argv[i], "--silent")) silent = true;  // plays the sequence at zero volume (still exercises the device)
    else if (!std::strcmp(argv[i], "--report") && i + 1 < argc) report = argv[++i];
    else { std::fprintf(stderr, "usage: ignis_audiocheck [--seconds S] [--silent] [--report FILE]\n"); return 2; }
  }
  std::string out;
  auto say = [&](const char* fmt, auto... a) {
    char b[512];
    std::snprintf(b, sizeof b, fmt, a...);
    std::fputs(b, stdout);
    out += b;
  };

  audio::EngineConfig cfg;
  cfg.stream_thread = false;
  audio::Engine engine(cfg);
  std::string err;
  auto dev = AudioDevice::open(engine, &err);
  if (!dev) {
    say("SKIP  audio device: %s\n", err.c_str());
    if (!report.empty()) if (FILE* f = std::fopen(report.c_str(), "w")) { std::fputs(out.c_str(), f); std::fclose(f); }
    return 77;
  }
  const auto& di = dev->info();
  say("INFO  driver %s, device \"%s\"\n", di.driver.c_str(), di.device.c_str());
  say("INFO  device %u Hz x %u ch, engine %u Hz x %u ch, buffer %u frames (%.1f ms)\n", di.device_rate, di.device_channels, di.engine_rate, di.engine_channels, di.buffer_frames,
      di.device_rate ? 1000.0 * di.buffer_frames / di.device_rate : 0.0);

  // a sine as a clip: one second of 440 Hz, looped
  auto clip = std::make_shared<audio::Clip>();
  clip->path = "sine440";
  clip->fmt.channels = 1;
  clip->fmt.sample_rate = 48000;
  clip->fmt.frames = 48000;
  clip->data.resize(48000);
  for (size_t i = 0; i < clip->data.size(); ++i) clip->data[i] = 0.25f * float(std::sin(2.0 * 3.14159265358979 * 440.0 * double(i) / 48000.0));
  audio::PlayParams p;
  p.clip = clip;
  p.loop = true;
  p.spatial = true;
  p.volume = silent ? 0.f : 1.f;
  p.rolloff = audio::Rolloff::None;
  const auto t0 = clk::now();
  const float stops[3] = {-3.f, 3.f, 0.f};  // left, right, centre
  audio::VoiceId v = 0;
  size_t seg = 99;
  while (true) {
    const double t = std::chrono::duration<double>(clk::now() - t0).count();
    if (t >= seconds) break;
    const size_t s = std::min<size_t>(2, size_t(t / (seconds / 3.0)));
    if (s != seg) {
      seg = s;
      if (v) engine.stop(v, 0.02f);
      p.pos[0] = stops[s]; p.pos[2] = -0.5f;
      v = engine.play(p, &err);
      say("INFO  %s\n", s == 0 ? "tone: left" : s == 1 ? "tone: right" : "tone: centre");
    }
    engine.update();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  engine.stop_all(0.02f);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const double wall = std::chrono::duration<double>(clk::now() - t0).count();

  const uint64_t frames = dev->frames_rendered();
  const double expected = double(di.engine_rate) * (wall - 0.1);  // the device starts (and pre-buffers) a little ahead of the first poll
  const double ratio = expected > 0 ? double(frames) / expected : 0.0;
  const auto st = engine.stats();
  const double buf_ms = di.device_rate ? 1000.0 * double(di.buffer_frames) / double(di.device_rate) : 10.0;
  say("INFO  %llu callbacks, %llu frames rendered in %.2f s (%.0f%% of real time), worst callback %.2f ms, cpu %.1f%%\n", (unsigned long long)dev->callbacks(),
      (unsigned long long)frames, wall, ratio * 100.0, double(dev->worst_callback_ms()), double(st.cpu_load * 100.f));
  bool ok = true;
  auto check = [&](bool c, const char* what) { say("%s  %s\n", c ? "PASS" : "FAIL", what); ok &= c; };
  check(dev->callbacks() > 5, "the device calls back");
  check(ratio > 0.9 && ratio < 1.5, "audio is pulled at real-time pace (90%..150%)");
  check(double(dev->worst_callback_ms()) < std::max(buf_ms * 2.0, 20.0), "no callback took longer than two buffers");
  check(st.dropped_commands == 0, "no control message was dropped");
  dev.reset();
  if (!report.empty()) if (FILE* f = std::fopen(report.c_str(), "w")) { std::fputs(out.c_str(), f); std::fclose(f); }
  say("%s\n", ok ? "audio check: PASS" : "audio check: FAIL");
  return ok ? 0 : 1;
}
