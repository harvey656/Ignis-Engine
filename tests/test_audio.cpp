// Audio DSP graph: mixing rules, every node's response against analytic expectations, compile / cycle / culling / state survival, side-chain.
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

#include <filesystem>
#include <fstream>
#include <iterator>

#include "audio/decode.h"
#include "audio/graph.h"
#include "check.h"
using namespace ignis::audio;

static const float kSr = 48000.f;

// Renders `blocks` blocks of the graph; `feed` fills the input node's ext before each block; returns channel `ch` of the master output.
static std::vector<float> run(Graph& g, int blocks, const std::function<void(Block&, int)>& feed, int input_id, uint32_t ch = 0, std::vector<float>* ch1 = nullptr) {
  std::vector<float> out;
  for (int b = 0; b < blocks; ++b) {
    g.begin_block();
    if (feed && input_id >= 0) feed(g.input(input_id)->ext, b);
    Block o;
    g.process_block(o);
    for (uint32_t i = 0; i < kBlock; ++i) out.push_back(o.ch[ch][i]);
    if (ch1 && o.channels > 1) for (uint32_t i = 0; i < kBlock; ++i) ch1->push_back(o.ch[1][i]);
  }
  return out;
}
static void sine_fill(Block& b, int blk, float freq, float amp) {
  for (uint32_t c = 0; c < b.channels; ++c)
    for (uint32_t i = 0; i < kBlock; ++i) b.ch[c][i] = amp * std::sin(2.f * kPi * freq * float(size_t(blk) * kBlock + i) / kSr);
}
static float rms(const std::vector<float>& v, size_t from, size_t to) {
  double s = 0;
  for (size_t i = from; i < to && i < v.size(); ++i) s += double(v[i]) * v[i];
  return float(std::sqrt(s / double(to - from)));
}
static float db(float x) { return gain_to_db(x); }
static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

// in -> fx(type, params) -> master
struct Chain {
  Graph g{kSr};
  int in, fx, master;
  Chain(const char* type, uint32_t channels = 2) {
    in = g.add_node("in", "input", channels);
    fx = g.add_node("fx", type, channels);
    master = g.add_node("master", "gain", type == std::string("pan") ? 2 : channels);
    CHECK(in >= 0 && fx >= 0 && master >= 0);
    CHECK(g.connect(in, fx));
    CHECK(g.connect(fx, master));
    std::string err;
    CHECK(g.compile(&err));
  }
  Node& n() { return *g.node(fx); }
};

int main() {
  // ---- mixing rules ----------------------------------------------------------------------------------------------------------------------
  {
    Block mono, st, out;
    mono.channels = 1; st.channels = 2; out.channels = 2;
    mono.clear(); st.clear(); out.clear();
    for (uint32_t i = 0; i < kBlock; ++i) { mono.ch[0][i] = 0.5f; st.ch[0][i] = 1.f; st.ch[1][i] = -1.f; }
    mix_add(out, mono, 1.f);  // mono fans out
    CHECK(near(out.ch[0][5], 0.5f, 1e-6f) && near(out.ch[1][5], 0.5f, 1e-6f));
    Block m2; m2.channels = 1; m2.clear();
    mix_add(m2, st, 1.f);  // stereo folds to the average
    CHECK(near(m2.ch[0][5], 0.f, 1e-6f));
    Block s51; s51.channels = 6; s51.clear();
    for (uint32_t i = 0; i < kBlock; ++i) s51.ch[2][i] = 1.f;  // centre only
    Block f; f.channels = 2; f.clear();
    mix_add(f, s51, 1.f);
    CHECK(near(f.ch[0][3], 0.70710678f, 1e-5f) && near(f.ch[1][3], 0.70710678f, 1e-5f));
    Block r; r.channels = 2; r.clear();
    mix_add_ramp(r, st, 0.f, 1.f);  // ramp from silence to full
    CHECK(near(r.ch[0][0], 0.f, 1e-6f) && near(r.ch[0][kBlock - 1], 1.f, 1e-5f) && r.ch[0][60] < r.ch[0][61]);
  }

  // ---- gain: dB, ramp without discontinuities, mute, invert -----------------------------------------------------------------------------------
  {
    Chain c("gain");
    c.n().set_param("gain_db", -6.0206f);
    auto o = run(c.g, 40, [](Block& b, int k) { sine_fill(b, k, 440.f, 0.8f); }, c.in);
    CHECK(near(rms(o, 128 * 30, 128 * 40) / (0.8f * 0.70710678f), 0.5f, 0.01f));
    // a step from 0 dB to -40 dB is ramped inside one block: no sample-to-sample jump larger than a sine's own slope
    c.n().set_param("gain_db", 0.f);
    run(c.g, 10, [](Block& b, int k) { sine_fill(b, k, 100.f, 0.5f); }, c.in);
    c.n().set_param("gain_db", -40.f);
    auto o2 = run(c.g, 6, [](Block& b, int k) { sine_fill(b, k + 10, 100.f, 0.5f); }, c.in);
    float maxjump = 0;
    for (size_t i = 1; i < o2.size(); ++i) maxjump = std::max(maxjump, std::fabs(o2[i] - o2[i - 1]));
    CHECK(maxjump < 0.5f * 2.f * kPi * 100.f / kSr * 1.2f);
    c.n().set_param("mute", 1.f);
    auto o3 = run(c.g, 6, [](Block& b, int k) { sine_fill(b, k, 440.f, 0.8f); }, c.in);
    CHECK(rms(o3, 128 * 3, 128 * 6) < 1e-6f);
    c.n().set_param("mute", 0.f);
    c.n().set_param("invert", 1.f);
    c.n().set_param("gain_db", 0.f);
    auto o4 = run(c.g, 12, [](Block& b, int) { for (uint32_t k = 0; k < kBlock; ++k) b.ch[0][k] = b.ch[1][k] = 0.25f; }, c.in);
    CHECK(near(o4.back(), -0.25f, 1e-3f));
    CHECK(!c.n().set_param("nope", 1.f) && c.n().param("gain_db") == 0.f);
    c.n().set_param("gain_db", 1000.f);
    CHECK(c.n().param("gain_db") == 24.f);  // clamped to the parameter range
  }

  // ---- pan: equal power for mono, balance for stereo --------------------------------------------------------------------------------------------
  {
    Chain c("pan", 1);
    for (float pan : {-1.f, -0.5f, 0.f, 0.5f, 1.f}) {
      c.n().set_param("pan", pan);
      std::vector<float> r;
      auto l = run(c.g, 10, [](Block& b, int) { for (uint32_t k = 0; k < kBlock; ++k) b.ch[0][k] = 1.f; }, c.in, 0, &r);
      const float L = l.back(), R = r.back();
      CHECK(near(L * L + R * R, 1.f, 1e-3f));  // constant power
      if (pan == -1.f) CHECK(near(L, 1.f, 1e-3f) && near(R, 0.f, 1e-3f));
      if (pan == 1.f) CHECK(near(R, 1.f, 1e-3f) && near(L, 0.f, 1e-3f));
      if (pan == 0.f) CHECK(near(L, R, 1e-4f));
    }
    Chain s("pan", 2);  // stereo balance leaves the near channel untouched
    s.n().set_param("pan", 1.f);
    std::vector<float> r;
    auto l = run(s.g, 10, [](Block& b, int) { for (uint32_t k = 0; k < kBlock; ++k) b.ch[0][k] = b.ch[1][k] = 1.f; }, s.in, 0, &r);
    CHECK(near(r.back(), 1.f, 1e-3f) && near(l.back(), 0.f, 1e-3f));
  }

  // ---- filters: measured gain at test frequencies ----------------------------------------------------------------------------------------------
  {
    auto gain_at = [&](Chain& c, float f) {
      c.n().reset();
      auto o = run(c.g, 80, [&](Block& b, int k) { sine_fill(b, k, f, 0.5f); }, c.in);
      return db(rms(o, 128 * 60, 128 * 80) / (0.5f * 0.70710678f));
    };
    Chain lp("filter");
    lp.n().set_param("type", 0); lp.n().set_param("freq", 500.f);
    CHECK(near(gain_at(lp, 100.f), 0.f, 0.5f));
    CHECK(near(gain_at(lp, 500.f), -3.f, 0.8f));
    CHECK(gain_at(lp, 5000.f) < -35.f);
    Chain hp("filter");
    hp.n().set_param("type", 1); hp.n().set_param("freq", 2000.f);
    CHECK(gain_at(hp, 200.f) < -35.f);
    CHECK(near(gain_at(hp, 10000.f), 0.f, 0.5f));
    Chain nt("filter");
    nt.n().set_param("type", 3); nt.n().set_param("freq", 1000.f); nt.n().set_param("q", 4.f);
    CHECK(gain_at(nt, 1000.f) < -30.f);
    CHECK(near(gain_at(nt, 100.f), 0.f, 0.5f));
    Chain pk("filter");
    pk.n().set_param("type", 4); pk.n().set_param("freq", 1000.f); pk.n().set_param("gain_db", 9.f); pk.n().set_param("q", 1.f);
    CHECK(near(gain_at(pk, 1000.f), 9.f, 0.6f));
    CHECK(near(gain_at(pk, 60.f), 0.f, 0.6f));
    Chain ls("filter");
    ls.n().set_param("type", 5); ls.n().set_param("freq", 300.f); ls.n().set_param("gain_db", -12.f);
    CHECK(near(gain_at(ls, 30.f), -12.f, 0.8f));
    CHECK(near(gain_at(ls, 8000.f), 0.f, 0.5f));
    Chain bp("filter");
    bp.n().set_param("bypass", 1.f);
    CHECK(near(gain_at(bp, 3000.f), 0.f, 0.01f));
  }

  // ---- delay: echo timing and feedback --------------------------------------------------------------------------------------------------------
  {
    Chain c("delay");
    c.n().set_param("time_ms", 100.f); c.n().set_param("feedback", 0.5f); c.n().set_param("mix", 1.f);
    run(c.g, 4, nullptr, -1);  // settle the smoothed parameters
    auto o = run(c.g, 120, [](Block& b, int k) { if (k == 0) b.ch[0][0] = 1.f; }, c.in);
    const size_t d = size_t(0.1f * kSr);
    float best = 0; size_t at = 0;
    for (size_t i = 100; i < o.size(); ++i) if (std::fabs(o[i]) > best) { best = std::fabs(o[i]); at = i; }
    CHECK(near(float(at), float(d), 3.f) && near(best, 1.f, 0.05f));
    CHECK(near(std::fabs(o[2 * d]), 0.5f, 0.05f));  // first repeat at half level
    CHECK(near(std::fabs(o[3 * d]), 0.25f, 0.05f));
  }

  // ---- reverb: decays at the requested RT60, is stable, and its wet signal is stereo --------------------------------------------------------------
  {
    Chain c("reverb");
    c.n().set_param("mix", 1.f); c.n().set_param("decay_s", 1.0f); c.n().set_param("predelay_ms", 0.f); c.n().set_param("damping", 0.1f);
    run(c.g, 8, nullptr, -1);
    std::vector<float> r;
    auto l = run(c.g, 700, [](Block& b, int k) { if (k == 0) b.ch[0][0] = b.ch[1][0] = 1.f; }, c.in, 0, &r);
    auto win = [&](double t0, double t1) { return db(rms(l, size_t(t0 * kSr), size_t(t1 * kSr))); };
    const float e1 = win(0.10, 0.20), e2 = win(0.60, 0.70), e3 = win(1.0, 1.1);
    std::printf("reverb windows: %.1f dB, %.1f dB, %.1f dB\n", e1, e2, e3);
    CHECK(e1 > -70.f);          // there is a tail
    CHECK(e2 < e1 - 15.f);      // it decays, roughly -60 dB per second
    CHECK(e3 < e2 - 10.f);
    CHECK(e1 - e3 > 25.f && e1 - e3 < 90.f);
    float asym = 0;
    for (size_t i = 0; i < l.size() && i < r.size(); ++i) asym = std::max(asym, std::fabs(l[i] - r[i]));
    CHECK(asym > 1e-4f);        // decorrelated channels
    for (float v : l) CHECK(std::isfinite(v) && std::fabs(v) < 2.f);
    // a long decay stays bounded under continuous noise
    Chain h("reverb");
    h.n().set_param("decay_s", 20.f); h.n().set_param("mix", 1.f); h.n().set_param("damping", 0.f);
    unsigned seed = 1;
    auto hl = run(h.g, 800, [&](Block& b, int) { for (uint32_t c2 = 0; c2 < 2; ++c2) for (uint32_t k = 0; k < kBlock; ++k) { seed = seed * 1664525u + 1013904223u; b.ch[c2][k] = (float(seed >> 8) / 8388608.f - 1.f) * 0.5f; } }, h.in);
    for (float v : hl) CHECK(std::isfinite(v) && std::fabs(v) < 20.f);
  }

  // ---- compressor: static curve and side-chain ducking ------------------------------------------------------------------------------------------
  {
    Chain c("compressor");
    c.n().set_param("threshold_db", -20.f); c.n().set_param("ratio", 4.f); c.n().set_param("knee_db", 0.f); c.n().set_param("attack_ms", 1.f); c.n().set_param("release_ms", 50.f);
    const float amp = db_to_gain(-6.f);  // peak -6 dBFS: 14 dB over the threshold -> 10.5 dB of reduction
    auto o = run(c.g, 200, [&](Block& b, int k) { sine_fill(b, k, 220.f, amp); }, c.in);
    const float out_db = db(rms(o, 128 * 150, 128 * 200) / 0.70710678f);
    CHECK(near(out_db, -6.f - 10.5f, 1.5f));
    CHECK(c.n().param("ratio") == 4.f);
    // below the threshold nothing changes
    Chain q("compressor");
    q.n().set_param("threshold_db", -20.f);
    auto o2 = run(q.g, 100, [&](Block& b, int k) { sine_fill(b, k, 220.f, db_to_gain(-40.f)); }, q.in);
    CHECK(near(db(rms(o2, 128 * 60, 128 * 100) / 0.70710678f), -40.f, 0.5f));

    // side-chain: a loud kick on the side input ducks the (quiet) main signal
    Graph g(kSr);
    const int main_in = g.add_node("main", "input", 2), key_in = g.add_node("key", "input", 2), comp = g.add_node("comp", "compressor", 2), master = g.add_node("master", "gain", 2);
    CHECK(g.connect(main_in, comp) && g.connect(key_in, comp, 1.f, true) && g.connect(comp, master));
    CHECK(!g.connect(main_in, master, 1.f, true));  // a gain node has no side-chain port
    g.node(comp)->set_param("threshold_db", -30.f); g.node(comp)->set_param("ratio", 10.f); g.node(comp)->set_param("attack_ms", 1.f); g.node(comp)->set_param("knee_db", 0.f);
    std::string err;
    CHECK(g.compile(&err));
    std::vector<float> mo;
    for (int b = 0; b < 200; ++b) {
      g.begin_block();
      sine_fill(g.input(main_in)->ext, b, 300.f, 0.05f);          // -26 dBFS: under the threshold on its own
      if (b >= 100) sine_fill(g.input(key_in)->ext, b, 80.f, 0.9f);  // the key arrives at block 100
      Block o; g.process_block(o);
      for (uint32_t i = 0; i < kBlock; ++i) mo.push_back(o.ch[0][i]);
    }
    const float before = rms(mo, 128 * 60, 128 * 100), after = rms(mo, 128 * 160, 128 * 200);
    CHECK(db(after) < db(before) - 10.f);
  }

  // ---- limiter: never above the ceiling -----------------------------------------------------------------------------------------------------------
  {
    Chain c("limiter");
    c.n().set_param("ceiling_db", -6.f);
    auto o = run(c.g, 60, [](Block& b, int k) { sine_fill(b, k, 150.f, 4.f); }, c.in);
    float pk = 0;
    for (size_t i = 128 * 20; i < o.size(); ++i) pk = std::max(pk, std::fabs(o[i]));  // (the ceiling parameter glides to its target first)
    CHECK(pk <= db_to_gain(-6.f) + 1e-4f && pk > db_to_gain(-6.f) * 0.9f);
  }

  // ---- meter ---------------------------------------------------------------------------------------------------------------------------------
  {
    Chain c("meter");
    run(c.g, 4, [](Block& b, int) { for (uint32_t k = 0; k < kBlock; ++k) { b.ch[0][k] = 0.5f; b.ch[1][k] = -0.25f; } }, c.in);
    auto* m = static_cast<MeterNode*>(&c.n());
    CHECK(near(m->peak(0), 0.5f, 1e-4f) && near(m->peak(1), 0.25f, 1e-4f));
    CHECK(near(m->rms(), std::sqrt((0.25f + 0.0625f) / 2.f), 1e-3f));
    m->reset_hold();
    CHECK(m->hold_peak(0) == 0.f);
  }

  // ---- graph structure ------------------------------------------------------------------------------------------------------------------------
  {
    Graph g(kSr);
    std::string err;
    CHECK(!g.compile(&err) && err.find("master") != std::string::npos);
    const int a = g.add_node("a", "gain"), b = g.add_node("b", "gain"), m = g.add_node("master", "gain");
    CHECK(g.add_node("a", "gain") == -1);                          // duplicate name
    CHECK(g.add_node("x", "nonsense", 2, &err) == -1 && err.find("unknown") != std::string::npos);
    CHECK(g.add_node("y", "gain", 99) == -1);
    CHECK(g.connect(a, b) && !g.connect(a, b) && g.connect(b, m) && !g.connect(a, a) && !g.connect(a, 999));
    CHECK(g.connect(m, a));  // a cycle: a -> b -> master -> a
    CHECK(!g.compile(&err) && err.find("cycle") != std::string::npos);
    CHECK(g.disconnect(m, a) && g.compile(&err));
    const int dead = g.add_node("dead", "reverb");  // reaches nothing: culled, but still a valid node
    CHECK(dead >= 0 && g.compile(&err));
    CHECK(g.find("master") == m && g.name_of(a) == "a" && g.ids().size() == 4 && g.edges().size() == 2);
    CHECK(g.remove_node(dead) && !g.remove_node(dead));
    // the same node objects survive a recompile, so a reverb tail rings through it
    Graph h(kSr);
    const int in = h.add_node("in", "input", 2), rv = h.add_node("rv", "reverb", 2), ms = h.add_node("master", "gain", 2);
    h.connect(in, rv); h.connect(rv, ms);
    h.node(rv)->set_param("mix", 1.f); h.node(rv)->set_param("decay_s", 2.f);
    CHECK(h.compile(&err));
    std::vector<float> o;
    for (int k = 0; k < 40; ++k) {
      h.begin_block();
      if (k == 0) h.input(in)->ext.ch[0][0] = 1.f;
      if (k == 20) { const int extra = h.add_node("extra", "gain", 2); h.connect(in, extra); h.connect(extra, ms); CHECK(h.compile(&err)); }
      Block bl; h.process_block(bl);
      for (uint32_t i = 0; i < kBlock; ++i) o.push_back(bl.ch[0][i]);
    }
    CHECK(rms(o, 128 * 21, 128 * 40) > 1e-3f);  // the tail did not restart from silence
    // live edge gain
    CHECK(h.set_edge_gain(in, rv, 0.f) && !h.set_edge_gain(rv, in, 0.f));
  }

  // ---- an input node alone passes audio, gain ramps on edges -----------------------------------------------------------------------------------------
  {
    Graph g(kSr);
    const int in = g.add_node("in", "input", 1), m = g.add_node("master", "gain", 1);
    g.connect(in, m, 0.5f);
    CHECK(g.compile());
    auto o = run(g, 4, [](Block& b, int) { for (uint32_t i = 0; i < kBlock; ++i) b.ch[0][i] = 1.f; }, in);
    CHECK(near(o.back(), 0.5f, 1e-4f));
    g.set_edge_gain(in, m, 1.f);
    auto o2 = run(g, 2, [](Block& b, int) { for (uint32_t i = 0; i < kBlock; ++i) b.ch[0][i] = 1.f; }, in);
    CHECK(near(o2[0], 0.5f, 1e-3f) && near(o2.back(), 1.f, 1e-3f) && o2[10] > o2[5]);  // ramped across the first block
  }

  // ---- decoders: all four formats, streaming reads, seeking, memory and file sources, error paths, WAV writer -------------------------------------------------
  {
    const std::string dir = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/";
    // frequency estimate from rising zero crossings (channel `ch` of an interleaved buffer)
    auto freq_of = [](const std::vector<float>& s, uint32_t channels, uint32_t ch, double sr, size_t from, size_t to) {
      int crossings = 0;
      for (size_t i = from + 1; i < to; ++i)
        if (s[(i - 1) * channels + ch] < 0.f && s[i * channels + ch] >= 0.f) ++crossings;
      return double(crossings) * sr / double(to - from);
    };
    for (const char* ext : {"wav", "ogg", "flac", "mp3"}) {
      DecodedAudio a;
      std::string err;
      CHECK(decode_file(dir + "tone." + ext, &a, &err));
      CHECK(a.fmt.channels == 2 && a.fmt.sample_rate == 44100);
      CHECK(a.fmt.frames >= 22050 && a.fmt.frames <= 22050 + 2400);  // lossy encoders add a little padding
      CHECK(a.samples.size() == size_t(a.fmt.frames * 2));
      // skip the codec's start-up transient
      const size_t from = 3000, to = 20000;
      CHECK(near(float(freq_of(a.samples, 2, 0, 44100, from, to)), 440.f, 15.f));   // left is 440 Hz, right 880 Hz
      CHECK(near(float(freq_of(a.samples, 2, 1, 44100, from, to)), 880.f, 25.f));
      float pk = 0;
      for (size_t i = 6000; i < 20000; ++i) pk = std::max(pk, std::fabs(a.samples[i * 2]));
      CHECK(pk > 0.1f && pk < 0.15f);  // ffmpeg sine amplitude is 1/8
      // streaming + seek: reading in odd chunk sizes gives the same samples as the one-shot decode, and seeking back reproduces them
      auto d = open_decoder_file(dir + std::string("tone.") + ext, &err);
      CHECK(d && d->format().channels == 2);
      std::vector<float> buf(777 * 2), all;
      for (;;) { const uint64_t g = d->read(buf.data(), 777); if (!g) break; all.insert(all.end(), buf.begin(), buf.begin() + std::ptrdiff_t(g * 2)); }
      CHECK(all.size() == a.samples.size());
      CHECK(d->seek(5000));
      std::vector<float> again(1000 * 2);
      CHECK(d->read(again.data(), 1000) == 1000);
      float maxd = 0;
      for (size_t i = 0; i < again.size(); ++i) maxd = std::max(maxd, std::fabs(again[i] - a.samples[5000 * 2 + i]));
      CHECK(maxd < 0.02f);  // MP3 / Vorbis seeks land with tiny differences; lossless ones are exact
      if (std::string(ext) == "wav" || std::string(ext) == "flac") CHECK(maxd == 0.f);
      // the memory source decodes the same
      std::ifstream f(dir + std::string("tone.") + ext, std::ios::binary);
      std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      auto dm = open_decoder_memory(bytes.data(), bytes.size(), &err);
      CHECK(dm && dm->format().sample_rate == 44100);
      std::vector<float> first(500 * 2);
      CHECK(dm->read(first.data(), 500) == 500);
      float md = 0;
      for (size_t i = 0; i < first.size(); ++i) md = std::max(md, std::fabs(first[i] - a.samples[i]));
      CHECK(md < 1e-6f);
    }
    DecodedAudio m;
    std::string err;
    CHECK(decode_file(dir + "mono22k.wav", &m, &err) && m.fmt.channels == 1 && m.fmt.sample_rate == 22050 && m.fmt.frames == 8820);
    CHECK(near(float(freq_of(m.samples, 1, 0, 22050, 500, 8000)), 1000.f, 20.f));
    // length limit, missing file, garbage
    DecodedAudio x;
    CHECK(!decode_file(dir + "tone.wav", &x, &err, 1000) && err.find("longer") != std::string::npos);
    CHECK(!decode_file(dir + "missing.wav", &x, &err) && err.find("cannot open") != std::string::npos);
    const std::string junk = (std::filesystem::temp_directory_path() / "ignis_audio_junk.wav").string();
    { std::ofstream j(junk, std::ios::binary); j << "this is not audio at all, just text"; }
    CHECK(!decode_file(junk, &x, &err) && err.find("not a WAV") != std::string::npos);
    { std::ofstream j(junk, std::ios::binary); j << "RIFF....WAVEjunkjunkjunk"; }  // right magic, broken body
    CHECK(!decode_file(junk, &x, &err));
    { std::ofstream j(junk, std::ios::binary); j << "OggS"; }
    CHECK(!decode_file(junk, &x, &err));
    // WAV writer round trip: 16-bit within one LSB, float exactly
    std::vector<float> src(2000 * 2);
    for (size_t i = 0; i < src.size(); ++i) src[i] = 0.9f * std::sin(float(i) * 0.05f);
    const std::string w16 = (std::filesystem::temp_directory_path() / "ignis_audio_16.wav").string(), w32 = (std::filesystem::temp_directory_path() / "ignis_audio_32.wav").string();
    CHECK(write_wav(w16, src.data(), 2000, 2, 48000, false) && write_wav(w32, src.data(), 2000, 2, 48000, true));
    DecodedAudio r16, r32;
    CHECK(decode_file(w16, &r16) && decode_file(w32, &r32));
    CHECK(r16.fmt.sample_rate == 48000 && r16.fmt.frames == 2000 && r32.fmt.frames == 2000);
    float e16 = 0, e32 = 0;
    for (size_t i = 0; i < src.size(); ++i) { e16 = std::max(e16, std::fabs(r16.samples[i] - src[i])); e32 = std::max(e32, std::fabs(r32.samples[i] - src[i])); }
    CHECK(e16 < 1.f / 32000.f && e32 == 0.f);
    std::filesystem::remove(junk); std::filesystem::remove(w16); std::filesystem::remove(w32);
  }

  std::puts("audio OK");
  return 0;
}
