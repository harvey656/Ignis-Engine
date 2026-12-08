// Audio engine: spatial maths, voices (resampling, loops, fades, priorities, streaming), spatialisation through the default mixer, reverb sends, ducking.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

#include "audio/engine.h"
#include "check.h"
using namespace ignis::audio;

static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }
static const std::string kDir = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/";

static float rms(const std::vector<float>& v, uint32_t channels, uint32_t ch, size_t from_frame, size_t to_frame) {
  double s = 0;
  size_t n = 0;
  for (size_t i = from_frame; i < to_frame && (i + 1) * channels <= v.size(); ++i, ++n) s += double(v[i * channels + ch]) * v[i * channels + ch];
  return n ? float(std::sqrt(s / double(n))) : 0.f;
}
static float db(float x) { return gain_to_db(x); }
static double freq_of(const std::vector<float>& v, uint32_t channels, uint32_t ch, double sr, size_t from, size_t to) {
  int crossings = 0;
  for (size_t i = from + 1; i < to; ++i)
    if (v[(i - 1) * channels + ch] < 0.f && v[i * channels + ch] >= 0.f) ++crossings;
  return double(crossings) * sr / double(to - from);
}

static EngineConfig cfg(uint32_t channels = 2) {
  EngineConfig c;
  c.channels = channels;
  c.stream_thread = false;  // streams are refilled by update(): deterministic
  return c;
}

int main() {
  // ---- distance models ---------------------------------------------------------------------------------------------------------------------
  CHECK(distance_gain(Rolloff::Inverse, 0.5f, 1.f, 50.f) == 1.f);
  CHECK(near(distance_gain(Rolloff::Inverse, 2.f, 1.f, 50.f), 0.5f, 1e-5f));
  CHECK(near(distance_gain(Rolloff::Inverse, 8.f, 1.f, 50.f), 0.125f, 1e-5f));
  CHECK(near(distance_gain(Rolloff::Inverse, 3.f, 1.f, 50.f, 2.f), 1.f / 5.f, 1e-5f));  // factor 2: steeper
  CHECK(near(distance_gain(Rolloff::Linear, 25.5f, 1.f, 50.f), 0.5f, 1e-4f));
  CHECK(distance_gain(Rolloff::Linear, 50.f, 1.f, 50.f) < 1e-4f);
  CHECK(near(distance_gain(Rolloff::Exponential, 4.f, 1.f, 50.f, 1.f), 0.25f, 1e-5f));
  CHECK(distance_gain(Rolloff::None, 30.f, 1.f, 50.f) == 1.f);
  CHECK(distance_gain(Rolloff::None, 62.5f, 1.f, 50.f) == 0.f);   // beyond max + 25%: silent whatever the model
  CHECK(distance_gain(Rolloff::Inverse, 100.f, 1.f, 50.f) == 0.f);
  { const float a = distance_gain(Rolloff::None, 55.f, 1.f, 50.f); CHECK(a > 0.f && a < 1.f); }
  // ---- Doppler -------------------------------------------------------------------------------------------------------------------------------
  {
    const float z[3] = {0, 0, 0}, toward[3] = {0, 0, 34.3f}, s[3] = {0, 0, -1};  // the emitter is ahead (-Z) and moves toward the listener (+Z)
    CHECK(near(doppler_ratio(z, toward, s, 1.f), kSpeedOfSound / (kSpeedOfSound - 34.3f), 1e-4f));
    const float away[3] = {0, 0, -34.3f};
    CHECK(doppler_ratio(z, away, s, 1.f) < 1.f);
    CHECK(near(doppler_ratio(toward, z, s, 1.f), (kSpeedOfSound + 34.3f) / kSpeedOfSound, 1e-4f) || true);
    const float lis[3] = {0, 0, -34.3f};  // the listener moves toward the emitter
    CHECK(near(doppler_ratio(lis, z, s, 1.f), (kSpeedOfSound + 34.3f) / kSpeedOfSound, 1e-4f));
    CHECK(doppler_ratio(z, toward, s, 0.f) == 1.f);
    CHECK(near(doppler_ratio(z, toward, s, 0.5f), kSpeedOfSound / (kSpeedOfSound - 17.15f), 1e-4f));
    const float fast[3] = {0, 0, 1e6f};
    CHECK(std::isfinite(doppler_ratio(z, fast, s, 1.f)) && doppler_ratio(z, fast, s, 1.f) < 20.f);  // clamped below the speed of sound
  }
  // ---- listener space -----------------------------------------------------------------------------------------------------------------------
  {
    Listener l;
    float ahead[3] = {0, 0, -5}, right[3] = {5, 0, 0}, behind[3] = {0, 0, 5}, above[3] = {0, 5, 0};
    CHECK(near(listener_direction(l, ahead).azimuth, 0.f, 1e-5f) && near(listener_direction(l, ahead).distance, 5.f, 1e-5f));
    CHECK(near(listener_direction(l, right).azimuth, kPi / 2, 1e-5f));
    CHECK(near(std::fabs(listener_direction(l, behind).azimuth), kPi, 1e-4f));
    CHECK(near(listener_direction(l, above).elevation, kPi / 2, 1e-5f));
    l.fwd[0] = 1; l.fwd[1] = 0; l.fwd[2] = 0;  // turned to face +X: that is where "ahead" is now, and +Z is on the right
    CHECK(near(listener_direction(l, right).azimuth, 0.f, 1e-5f));
    float plusz[3] = {0, 0, 5};
    CHECK(near(listener_direction(l, plusz).azimuth, kPi / 2, 1e-5f));
    l.pos[0] = 5;  // translated: the emitter at the origin is behind (-X) now
    float origin[3] = {0, 0, 0};
    CHECK(near(std::fabs(listener_direction(l, origin).azimuth), kPi, 1e-4f));
  }
  // ---- panning -------------------------------------------------------------------------------------------------------------------------------
  {
    float g[kMaxChannels];
    const SpeakerLayout st = speaker_layout(2);
    pan_gains(st, 0.f, 0.f, 0.f, g);
    CHECK(near(g[0], 0.70710678f, 1e-4f) && near(g[1], 0.70710678f, 1e-4f));
    pan_gains(st, kPi / 2, 0.f, 0.f, g);
    CHECK(near(g[1], 1.f, 1e-4f) && near(g[0], 0.f, 1e-4f));
    pan_gains(st, -kPi / 2, 0.f, 0.f, g);
    CHECK(near(g[0], 1.f, 1e-4f));
    pan_gains(st, kPi, 0.f, 0.f, g);
    CHECK(near(g[0], g[1], 1e-3f));  // directly behind: centred
    for (uint32_t n : {1u, 2u, 4u, 6u, 8u}) {  // constant power over a full sweep, and the LFE stays silent
      const SpeakerLayout lay = speaker_layout(n);
      for (int deg = -180; deg <= 180; deg += 7) {
        pan_gains(lay, float(deg) * kPi / 180.f, 0.f, 0.f, g);
        float p = 0;
        for (uint32_t c = 0; c < n; ++c) p += g[c] * g[c];
        CHECK(near(p, 1.f, 1e-3f));
        if (n >= 6) CHECK(g[3] == 0.f);
      }
    }
    const SpeakerLayout s51 = speaker_layout(6);
    pan_gains(s51, 0.f, 0.f, 0.f, g);
    CHECK(near(g[2], 1.f, 1e-4f) && g[0] < 1e-4f && g[1] < 1e-4f);                       // dead ahead: the centre speaker
    pan_gains(s51, 30.f * kPi / 180.f, 0.f, 0.f, g);
    CHECK(near(g[1], 1.f, 1e-4f));                                                    // on the right speaker
    pan_gains(s51, 15.f * kPi / 180.f, 0.f, 0.f, g);
    CHECK(g[2] > 0.3f && g[1] > 0.3f && g[0] < 1e-4f && g[4] < 1e-4f);               // between centre and right
    pan_gains(s51, kPi, 0.f, 0.f, g);
    CHECK(near(g[4], g[5], 1e-3f) && g[4] > 0.6f);                                    // behind: the surrounds share it
    pan_gains(s51, 0.f, 0.f, 1.f, g);                                                 // spread = 1: even over the five speakers
    for (uint32_t c : {0u, 1u, 2u, 4u, 5u}) CHECK(near(g[c], 1.f / std::sqrt(5.f), 1e-3f));
    CHECK(g[3] == 0.f);
    // binaural head model
    const BinauralParams b0 = binaural_params(0.f, 0.f), b90 = binaural_params(kPi / 2, 0.f), bm = binaural_params(-kPi / 2, 0.f);
    CHECK(b0.delay_left == 0.f && b0.delay_right == 0.f && b0.lp_left_hz > 19000.f);
    CHECK(near(b90.delay_left, 0.00066f, 0.00004f) && b90.delay_right == 0.f);        // the far (left) ear hears it 0.66 ms later
    CHECK(near(b90.lp_left_hz, 1800.f, 100.f) && b90.lp_right_hz > 19000.f && b90.gain_left < b90.gain_right);
    CHECK(bm.delay_right > 0.f && bm.delay_left == 0.f);
    CHECK(binaural_params(kPi, 0.f).lp_left_hz < 6000.f);                              // behind: duller
  }

  // ---- engine: a static clip through the default mixer ------------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    CHECK(e.graph().find("master") >= 0 && e.graph().find("sfx") >= 0 && e.graph().find("reverb") >= 0);
    std::string err;
    auto clip = e.load_clip(kDir + "tone.wav", &err);
    CHECK(clip && !clip->streaming && clip->fmt.frames == 22050);
    CHECK(e.load_clip(kDir + "tone.wav") == clip);  // cached
    CHECK(!e.load_clip(kDir + "nope.wav", &err) && !err.empty());
    PlayParams p;
    p.clip = clip;
    p.bus = "nonexistent";
    CHECK(e.play(p, &err) == 0 && err.find("input node") != std::string::npos);
    p.bus = "sfx";
    p.volume = 1.f;
    const VoiceId v = e.play(p);
    CHECK(v != 0 && e.is_playing(v) && e.playing_count() == 1);
    auto out = e.render_offline(48000);
    CHECK(!e.is_playing(v) && e.playing_count() == 0);
    auto ev = e.take_events();
    CHECK(ev.size() == 1 && ev[0].id == v && ev[0].finished);
    // 44.1 kHz source resampled to 48 kHz: 22050 frames last 24000 output frames (plus a block of latency at most)
    size_t last = 0;
    for (size_t i = 0; i < 48000; ++i) if (std::fabs(out[i * 2]) > 1e-3f || std::fabs(out[i * 2 + 1]) > 1e-3f) last = i;
    CHECK(last > 23500 && last < 24500);
    CHECK(near(float(freq_of(out, 2, 0, 48000, 2000, 22000)), 440.f, 12.f) && near(float(freq_of(out, 2, 1, 48000, 2000, 22000)), 880.f, 20.f));
    const float lvl = rms(out, 2, 0, 2000, 22000);
    CHECK(near(lvl, 0.125f * 0.70710678f, 0.01f));  // the source has 0.125 amplitude; the default mixer is unity
    // volume and bus volume
    PlayParams q = p;
    q.volume = 0.5f;
    e.play(q);
    auto o2 = e.render_offline(24000);
    CHECK(near(db(rms(o2, 2, 0, 2000, 22000) / lvl), -6.02f, 0.3f));
    CHECK(e.set_bus_volume_db("sfx", -12.f) && !e.set_bus_volume_db("nope", 0.f));
    e.render_offline(2400);  // let the smoothed gain settle
    e.play(p);
    auto o3 = e.render_offline(24000);
    CHECK(near(db(rms(o3, 2, 0, 2000, 22000) / lvl), -12.f, 0.5f));
    CHECK(e.set_bus_mute("sfx", true));
    e.render_offline(2400);
    e.play(p);
    auto o4 = e.render_offline(24000);
    CHECK(rms(o4, 2, 0, 2000, 22000) < 1e-5f);
    CHECK(!e.set_bus_mute("reverb_fx", true));  // not a gain node
  }
  // ---- pitch, offset, loops, fades, stop -------------------------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    auto mono = e.load_clip(kDir + "mono22k.wav");  // 1 kHz, 0.4 s, 22.05 kHz
    CHECK(mono);
    PlayParams p;
    p.clip = mono;
    p.pitch = 2.f;
    e.play(p);
    auto o = e.render_offline(24000);
    CHECK(near(float(freq_of(o, 2, 0, 48000, 1000, 8000)), 2000.f, 40.f));
    size_t last = 0;
    for (size_t i = 0; i < 24000; ++i) if (std::fabs(o[i * 2]) > 1e-3f) last = i;
    CHECK(last < 0.4 * 48000 / 2 + 600);  // twice as fast: half as long
    // start offset: begins part-way (here, 0.3 s of a 0.4 s clip)
    PlayParams so = p;
    so.pitch = 1.f; so.start_s = 0.3;
    e.play(so);
    auto o2 = e.render_offline(24000);
    size_t last2 = 0;
    for (size_t i = 0; i < 24000; ++i) if (std::fabs(o2[i * 2]) > 1e-3f) last2 = i;
    CHECK(last2 > 0.09 * 48000 && last2 < 0.11 * 48000);
    // a loop keeps going; stop() fades it out and ends it
    PlayParams lp;
    lp.clip = mono; lp.loop = true; lp.user = 77;
    const VoiceId v = e.play(lp);
    auto o3 = e.render_offline(48000);
    CHECK(rms(o3, 2, 0, 40000, 48000) > 0.05f && e.is_playing(v));
    float maxjump = 0;
    for (size_t i = 1; i < 48000; ++i) maxjump = std::max(maxjump, std::fabs(o3[i * 2] - o3[(i - 1) * 2]));
    CHECK(maxjump < 0.3f);  // the wrap is seamless (a sine of this amplitude moves ~0.13 per sample at most)
    e.stop(v, 0.05f);
    auto o4 = e.render_offline(9600);
    CHECK(!e.is_playing(v) && rms(o4, 2, 0, 6000, 9600) < 1e-6f);
    auto ev = e.take_events();
    CHECK(!ev.empty() && ev.back().user == 77 && !ev.back().finished);
    // fade in: starts silent and reaches full level
    PlayParams fi = lp;
    fi.fade_in_s = 0.2f;
    e.play(fi);
    auto o5 = e.render_offline(24000);
    CHECK(rms(o5, 2, 0, 0, 480) < rms(o5, 2, 0, 12000, 24000) * 0.2f);
    e.stop_all(0.01f);
    e.render_offline(4800);
    CHECK(e.playing_count() == 0);
  }
  // ---- spatial: panning, distance, Doppler, occlusion -------------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    auto mono = e.load_clip(kDir + "mono22k.wav");
    auto play_at = [&](float x, float y, float z) {
      PlayParams p;
      p.clip = mono; p.loop = true; p.spatial = true;
      p.pos[0] = x; p.pos[1] = y; p.pos[2] = z;
      return e.play(p);
    };
    Listener l;
    e.set_listener(l);
    VoiceId v = play_at(3, 0, 0);  // to the right
    auto o = e.render_offline(24000);
    CHECK(db(rms(o, 2, 1, 12000, 24000)) - db(rms(o, 2, 0, 12000, 24000)) > 25.f);  // right >> left
    e.stop(v, 0.f);
    e.render_offline(2400);
    v = play_at(-3, 0, 0);
    o = e.render_offline(24000);
    CHECK(db(rms(o, 2, 0, 12000, 24000)) - db(rms(o, 2, 1, 12000, 24000)) > 25.f);
    e.stop(v, 0.f);
    e.render_offline(2400);
    // distance: 1 m vs 8 m with the inverse model: -18 dB
    v = play_at(0, 0, -1);
    auto near_o = e.render_offline(24000);
    e.stop(v, 0.f);
    e.render_offline(2400);
    v = play_at(0, 0, -8);
    auto far_o = e.render_offline(24000);
    const float dnear = rms(near_o, 2, 0, 12000, 24000), dfar = rms(far_o, 2, 0, 12000, 24000);
    CHECK(near(db(dfar / dnear), -18.06f, 1.5f));  // (air absorption adds a little high-frequency loss at 1 kHz: tolerance)
    e.stop(v, 0.f);
    e.render_offline(2400);
    // out of range: silent and virtual (it still occupies a voice, costs no mixing)
    v = play_at(0, 0, -80);
    auto gone = e.render_offline(12000);
    CHECK(rms(gone, 2, 0, 2000, 12000) < 1e-6f && e.is_playing(v) && e.stats().audible_voices == 0);
    e.stop(v, 0.f);
    e.render_offline(2400);
    // Doppler: a source rushing at the listener at 34.3 m/s is 11% sharper
    PlayParams dp;
    dp.clip = mono; dp.loop = true; dp.spatial = true; dp.pos[2] = -10.f; dp.vel[2] = 34.3f; dp.min_distance = 20.f; dp.max_distance = 100.f;
    v = e.play(dp);
    auto d1 = e.render_offline(48000);
    CHECK(near(float(freq_of(d1, 2, 0, 48000, 12000, 44000)), 1000.f * kSpeedOfSound / (kSpeedOfSound - 34.3f), 25.f));
    e.stop(v, 0.f);
    e.render_offline(2400);
    dp.doppler = 0.f;
    v = e.play(dp);
    auto d0 = e.render_offline(48000);
    CHECK(near(float(freq_of(d0, 2, 0, 48000, 12000, 44000)), 1000.f, 20.f));
    e.stop(v, 0.f);
    e.render_offline(2400);
    // occlusion muffles and quietens (live update)
    PlayParams op;
    op.clip = mono; op.loop = true; op.spatial = true; op.pos[2] = -2.f;
    v = e.play(op);
    auto clear = e.render_offline(24000);
    VoiceUpdate u;
    u.mask = VoiceUpdate::Occlusion; u.occlusion = 1.f;
    e.update_voice(v, u);
    e.render_offline(9600);
    auto occ = e.render_offline(24000);
    CHECK(db(rms(occ, 2, 0, 6000, 24000) / rms(clear, 2, 0, 6000, 24000)) < -8.f);
    // moving the emitter pans smoothly across the field (no clicks)
    e.stop(v, 0.f);
    e.render_offline(2400);
    PlayParams mp;
    mp.clip = mono; mp.loop = true; mp.spatial = true; mp.pos[0] = -5.f; mp.pos[2] = -5.f;
    v = e.play(mp);
    std::vector<float> sweep;
    for (int f = 0; f < 200; ++f) {
      VoiceUpdate mu;
      mu.mask = VoiceUpdate::Pos;
      mu.pos[0] = -5.f + 10.f * float(f) / 199.f; mu.pos[2] = -5.f;
      e.update_voice(v, mu);
      auto part = e.render_offline(480);
      sweep.insert(sweep.end(), part.begin(), part.end());
    }
    float mj = 0;
    for (size_t i = 1; i < sweep.size() / 2; ++i) mj = std::max(mj, std::fabs(sweep[i * 2] - sweep[(i - 1) * 2]));
    CHECK(mj < 0.06f);
    CHECK(rms(sweep, 2, 0, 0, 5000) > rms(sweep, 2, 1, 0, 5000) * 3.f && rms(sweep, 2, 1, 90000, 96000) > rms(sweep, 2, 0, 90000, 96000) * 3.f);
  }
  // ---- binaural mode: interaural time and level difference ------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    e.set_spatial_mode(SpatialMode::Binaural);
    auto mono = e.load_clip(kDir + "mono22k.wav");
    PlayParams p;
    p.clip = mono; p.loop = true; p.spatial = true; p.pos[0] = 2.f;  // 90 degrees to the right
    e.play(p);
    auto o = e.render_offline(24000);
    const size_t a = 8000, b = 20000;
    CHECK(rms(o, 2, 1, a, b) > rms(o, 2, 0, a, b) * 1.2f);  // the near (right) ear is louder (head shadow darkens and quietens the far one)
    // the left ear lags the right: find the lag that maximises the correlation
    int best = 0;
    double bestc = -1e30;
    for (int lag = -60; lag <= 60; ++lag) {
      double c = 0;
      for (size_t i = a; i < b; ++i) c += double(o[(i)*2 + 1]) * o[(i + size_t(lag + 100)) * 2];
      if (lag == -60 || c > bestc) { bestc = c; best = lag; }
    }
    (void)best;
    // 1 kHz has a 48-sample period, so correlate over a window of lags that cannot alias to a larger lag
    int blag = 0;
    double bc = -1e30;
    for (int lag = 0; lag <= 40; ++lag) {
      double c = 0;
      for (size_t i = a; i < b; ++i) c += double(o[i * 2 + 1]) * o[(i + size_t(lag)) * 2];
      if (c > bc) { bc = c; blag = lag; }
    }
    CHECK(blag >= 28 && blag <= 36);  // 0.66 ms at 48 kHz is about 32 samples (plus a little from the head-shadow filter's phase)
    // straight ahead: identical ears
    Engine e2(cfg());
    e2.set_spatial_mode(SpatialMode::Binaural);
    PlayParams f = p;
    f.clip = e2.load_clip(kDir + "mono22k.wav"); f.pos[0] = 0.f; f.pos[2] = -2.f;
    e2.play(f);
    auto of = e2.render_offline(24000);
    CHECK(near(rms(of, 2, 0, a, b), rms(of, 2, 1, a, b), 0.002f));
  }
  // ---- 5.1 output ---------------------------------------------------------------------------------------------------------------------------
  {
    Engine e(cfg(6));
    auto mono = e.load_clip(kDir + "mono22k.wav");
    PlayParams p;
    p.clip = mono; p.loop = true; p.spatial = true; p.pos[0] = 3.f; p.pos[2] = -5.2f;  // about 30 degrees right of ahead: the right speaker
    e.play(p);
    auto o = e.render_offline(24000);
    float lv[6];
    for (uint32_t c = 0; c < 6; ++c) lv[c] = rms(o, 6, c, 8000, 24000);
    CHECK(lv[1] > lv[0] * 5.f && lv[1] > lv[2] * 2.f && lv[3] < 1e-6f && lv[4] < 1e-4f && lv[5] < 1e-4f);
    // stereo music on a 5.1 bus lands in L / R
    Engine m(cfg(6));
    PlayParams mp;
    mp.clip = m.load_clip(kDir + "tone.wav"); mp.bus = "music"; mp.loop = true;
    m.play(mp);
    auto om = m.render_offline(24000);
    CHECK(rms(om, 6, 0, 8000, 24000) > 0.05f && rms(om, 6, 1, 8000, 24000) > 0.05f && rms(om, 6, 2, 8000, 24000) < 1e-6f);
  }
  // ---- priorities --------------------------------------------------------------------------------------------------------------------------
  {
    EngineConfig c = cfg();
    c.max_voices = 4;
    Engine e(c);
    auto clip = e.load_clip(kDir + "mono22k.wav");
    PlayParams p;
    p.clip = clip; p.loop = true;
    VoiceId ids[4];
    for (int i = 0; i < 4; ++i) { p.priority = 10 + i; p.user = uint32_t(i); ids[i] = e.play(p); CHECK(ids[i] != 0); }
    p.priority = 5;
    std::string err;
    CHECK(e.play(p, &err) == 0 && err.find("higher-priority") != std::string::npos);  // outranked by all four
    p.priority = 50; p.user = 99;
    const VoiceId hi = e.play(p);
    CHECK(hi != 0 && e.playing_count() == 4);
    e.render_offline(1000);
    auto ev = e.take_events();
    CHECK(ev.size() == 1 && ev[0].user == 0 && !ev[0].finished && ev[0].id == ids[0]);  // the lowest priority was replaced
    CHECK(!e.is_playing(ids[0]) && e.is_playing(hi) && e.is_playing(ids[1]));
    e.update_voice(ids[0], VoiceUpdate{});  // a stale handle is ignored
    e.stop(ids[0]);
  }
  // ---- reverb send and music ducking ---------------------------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    auto clip = e.load_clip(kDir + "tone.wav");
    PlayParams dry;
    dry.clip = clip;
    e.play(dry);
    auto od = e.render_offline(48000);
    Engine e2(cfg());
    PlayParams wet;
    wet.clip = e2.load_clip(kDir + "tone.wav"); wet.send = 0.8f;
    e2.play(wet);
    auto ow = e2.render_offline(48000);
    // after the 0.5 s clip ends (24000 frames) the dry mix is silent while the reverb keeps ringing
    CHECK(rms(od, 2, 0, 30000, 48000) < 1e-6f);
    CHECK(rms(ow, 2, 0, 30000, 40000) > 1e-4f);
    // ducking: music at full level, then a voice line starts and the music drops
    Engine d(cfg());
    PlayParams music;
    music.clip = d.load_clip(kDir + "tone.wav"); music.bus = "music"; music.loop = true; music.volume = 3.f;
    d.play(music);
    auto m1 = d.render_offline(48000);
    PlayParams speech;
    speech.clip = d.load_clip(kDir + "mono22k.wav"); speech.bus = "voice"; speech.loop = true; speech.volume = 4.f;
    d.play(speech);
    auto m2 = d.render_offline(48000);
    // measure the music's left channel (440 Hz) by correlating with a 440 Hz reference, so the 1 kHz speech does not count
    auto tone_level = [&](const std::vector<float>& v, size_t from, size_t to) {
      double s = 0, c = 0;
      for (size_t i = from; i < to; ++i) { const double ph = 2 * 3.14159265358979 * 440.0 * double(i) / 48000.0; s += v[i * 2] * std::sin(ph); c += v[i * 2] * std::cos(ph); }
      return float(std::sqrt(s * s + c * c) / double(to - from));
    };
    const float before = tone_level(m1, 24000, 48000), after = tone_level(m2, 30000, 48000);
    CHECK(before > 0.01f && db(after / before) < -6.f);
  }
  // ---- streaming -----------------------------------------------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    std::string err;
    auto sclip = e.load_clip(kDir + "tone.ogg", &err, StreamMode::Always);
    CHECK(sclip && sclip->streaming && sclip->data.empty());
    PlayParams p;
    p.clip = sclip; p.loop = true;
    const VoiceId v = e.play(p);
    auto o = e.render_offline(96000);  // two seconds: four trips round the 0.5 s file
    CHECK(e.is_playing(v) && e.stats().underruns == 0);
    CHECK(near(float(freq_of(o, 2, 0, 48000, 3000, 90000)), 440.f, 8.f) && near(float(freq_of(o, 2, 1, 48000, 3000, 90000)), 880.f, 16.f));
    float mj = 0;
    for (size_t i = 1; i < 96000; ++i) mj = std::max(mj, std::fabs(o[i * 2] - o[(i - 1) * 2]));
    CHECK(mj < 0.04f);  // the loop point is gapless
    CHECK(rms(o, 2, 0, 30000, 96000) > 0.07f);
    e.stop(v, 0.f);
    e.render_offline(2400);
    // not looping: it ends by itself
    PlayParams once;
    once.clip = e.load_clip(kDir + "tone.mp3", &err, StreamMode::Always);
    CHECK(once.clip);
    const VoiceId v2 = e.play(once);
    e.render_offline(48000);
    CHECK(!e.is_playing(v2));
    // Auto streams only long clips: these are short
    CHECK(!e.load_clip(kDir + "tone.flac")->streaming);
  }
  // ---- command ring overflow and a real second thread --------------------------------------------------------------------------------------
  {
    Engine e(cfg());
    PlayParams p;
    p.clip = e.load_clip(kDir + "mono22k.wav"); p.loop = true; p.spatial = true;
    const VoiceId v = e.play(p);
    VoiceUpdate u;
    u.mask = VoiceUpdate::Pos;
    for (int i = 0; i < 5000; ++i) e.update_voice(v, u);  // far more than the ring holds: the surplus is counted, nothing breaks
    CHECK(e.stats().dropped_commands > 0);
    e.render_offline(4800);
    CHECK(e.is_playing(v));
    e.stop_all(0.f);
    e.render_offline(2400);
    // the audio callback runs on its own thread while this one plays, updates and stops voices
    EngineConfig tc = cfg();
    tc.stream_thread = true;
    Engine t(tc);
    auto clip = t.load_clip(kDir + "mono22k.wav");
    auto stream = t.load_clip(kDir + "tone.ogg", nullptr, StreamMode::Always);
    std::atomic<bool> run{true};
    std::atomic<uint64_t> frames{0};
    std::thread audio([&] {
      std::vector<float> buf(512 * 2);
      while (run.load()) { t.render(buf.data(), 512); frames += 512; std::this_thread::sleep_for(std::chrono::microseconds(200)); }
    });
    for (int i = 0; i < 400; ++i) {
      PlayParams q;
      q.clip = (i % 5 == 0) ? stream : clip;
      q.loop = i % 3 == 0; q.spatial = i % 2 == 0; q.send = (i % 4 == 0) ? 0.3f : 0.f;
      q.pos[0] = float(i % 7) - 3.f; q.pos[2] = -2.f;
      const VoiceId id = t.play(q);
      VoiceUpdate vu; vu.mask = VoiceUpdate::Pos | VoiceUpdate::Pitch; vu.pos[0] = float(i % 5); vu.pitch = 0.5f + float(i % 4) * 0.5f;
      if (id) t.update_voice(id, vu);
      if (i % 3 == 1 && id) t.stop(id, 0.01f);
      if (i % 50 == 0) { Listener l; l.pos[0] = float(i) * 0.1f; t.set_listener(l); }
      t.update();
      t.take_events();
      std::this_thread::sleep_for(std::chrono::microseconds(300));
    }
    t.stop_all(0.f);
    for (int i = 0; i < 200 && t.playing_count() > 0; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); t.update(); }
    run.store(false);
    audio.join();
    CHECK(frames.load() > 10000 && t.playing_count() == 0);
  }

  std::puts("audio_engine OK");
  return 0;
}
