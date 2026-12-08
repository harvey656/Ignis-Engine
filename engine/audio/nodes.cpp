#include <cmath>
#include <vector>

#include "audio/graph.h"

namespace ignis::audio {

// ---- Node ------------------------------------------------------------------------------------------------------------------------------
Node::Node(std::string type, std::vector<ParamDef> defs, uint32_t channels)
    : type_(std::move(type)), defs_(std::move(defs)), params_(defs_.size()), channels_(std::min<uint32_t>(std::max<uint32_t>(channels, 1), kMaxChannels)) {
  for (size_t i = 0; i < defs_.size(); ++i) params_[i].init(defs_[i].def);
}

int Node::param_index(const std::string& name) const {
  for (size_t i = 0; i < defs_.size(); ++i)
    if (name == defs_[i].name) return int(i);
  return -1;
}

bool Node::set_param(int index, float v) {
  if (index < 0 || size_t(index) >= defs_.size() || !std::isfinite(v)) return false;
  const ParamDef& d = defs_[size_t(index)];
  params_[size_t(index)].set(clampf(v, d.min, d.max));
  return true;
}
bool Node::set_param(const std::string& name, float v) { return set_param(param_index(name), v); }
float Node::param(const std::string& name) const {
  const int i = param_index(name);
  return i < 0 ? 0.f : params_[size_t(i)].target();
}

// ---- input / meter ----------------------------------------------------------------------------------------------------------------------
InputNode::InputNode(uint32_t channels) : Node("input", {{"gain_db", 0.f, -96.f, 24.f}}, channels) { ext.channels = this->channels(); ext.clear(); }
void InputNode::process(const Block& in, const Block*, Block& out) {
  float g0, g1;
  p(0).ramp(g0, g1);
  out.clear();
  mix_add_ramp(out, ext, db_to_gain(g0), db_to_gain(g1));
  mix_add(out, in, 1.f);
}

MeterNode::MeterNode(uint32_t channels) : Node("meter", {}, channels) {
  for (auto& a : peak_) a.store(0.f);
  for (auto& a : hold_) a.store(0.f);
}
void MeterNode::process(const Block& in, const Block*, Block& out) {
  out = in;
  double sum = 0;
  for (uint32_t c = 0; c < in.channels; ++c) {
    float pk = 0;
    for (uint32_t i = 0; i < kBlock; ++i) {
      pk = std::max(pk, std::fabs(in.ch[c][i]));
      sum += double(in.ch[c][i]) * in.ch[c][i];
    }
    peak_[c].store(pk, std::memory_order_relaxed);
    if (pk > hold_[c].load(std::memory_order_relaxed)) hold_[c].store(pk, std::memory_order_relaxed);
  }
  rms_.store(float(std::sqrt(sum / double(kBlock * in.channels))), std::memory_order_relaxed);
}
void MeterNode::reset_hold() { for (auto& a : hold_) a.store(0.f); }

namespace {

// ---- gain --------------------------------------------------------------------------------------------------------------------------------
class GainNode : public Node {
public:
  explicit GainNode(uint32_t ch) : Node("gain", {{"gain_db", 0.f, -96.f, 24.f}, {"mute", 0.f, 0.f, 1.f}, {"invert", 0.f, 0.f, 1.f}}, ch) {}
  void process(const Block& in, const Block*, Block& out) override {
    float a, b;
    p(0).ramp(a, b);
    const float sign = p(2).target() > 0.5f ? -1.f : 1.f;
    const float mute = p(1).target() > 0.5f ? 0.f : 1.f;
    const float g1 = db_to_gain(b) * sign * mute;
    const float g0 = first_ ? g1 : last_;
    last_ = g1;
    first_ = false;
    out.channels = in.channels;
    out.clear();
    mix_add_ramp(out, in, g0, g1);
  }
private:
  float last_ = 1.f;
  bool first_ = true;
};

// ---- pan (equal power for mono sources, balance for stereo) ---------------------------------------------------------------------------------
class PanNode : public Node {
public:
  explicit PanNode(uint32_t ch) : Node("pan", {{"pan", 0.f, -1.f, 1.f}}, std::min<uint32_t>(ch, 2)) {}
  uint32_t out_channels() const override { return 2; }
  void process(const Block& in, const Block*, Block& out) override {
    float a, b;
    p(0).ramp(a, b);
    out.channels = 2;
    out.clear();
    auto gains = [&](float pan, float& gl, float& gr) {
      if (in.channels == 1) {
        const float ang = (pan + 1.f) * 0.25f * kPi;
        gl = std::cos(ang);
        gr = std::sin(ang);
      } else {
        gl = pan <= 0.f ? 1.f : std::cos(pan * 0.5f * kPi);
        gr = pan >= 0.f ? 1.f : std::cos(-pan * 0.5f * kPi);
      }
    };
    float l0, r0, l1, r1;
    gains(a, l0, r0);
    gains(b, l1, r1);
    const float step = 1.f / float(kBlock - 1);
    const float* L = in.ch[0];
    const float* R = in.channels >= 2 ? in.ch[1] : in.ch[0];
    for (uint32_t i = 0; i < kBlock; ++i) {
      const float t = float(i) * step;
      out.ch[0][i] = L[i] * (l0 + (l1 - l0) * t);
      out.ch[1][i] = R[i] * (r0 + (r1 - r0) * t);
    }
  }
};

// ---- biquad filter (RBJ cookbook) ------------------------------------------------------------------------------------------------------------
enum FilterType { kLowpass = 0, kHighpass, kBandpass, kNotch, kPeak, kLowShelf, kHighShelf, kAllpass };
struct BiquadCoef { float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0; };

BiquadCoef design_biquad(int type, float freq, float q, float gain_db, float sr) {
  freq = clampf(freq, 10.f, sr * 0.49f);
  q = std::max(q, 0.05f);
  const float w0 = 2.f * kPi * freq / sr, cw = std::cos(w0), sw = std::sin(w0);
  const float alpha = sw / (2.f * q);
  const float A = std::pow(10.f, gain_db / 40.f);
  float b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
  switch (type) {
    case kLowpass: b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    case kHighpass: b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    case kBandpass: b0 = alpha; b1 = 0; b2 = -alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    case kNotch: b0 = 1; b1 = -2 * cw; b2 = 1; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;
    case kPeak: b0 = 1 + alpha * A; b1 = -2 * cw; b2 = 1 - alpha * A; a0 = 1 + alpha / A; a1 = -2 * cw; a2 = 1 - alpha / A; break;
    case kLowShelf: {
      const float s = 2 * std::sqrt(A) * alpha;
      b0 = A * ((A + 1) - (A - 1) * cw + s); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - s);
      a0 = (A + 1) + (A - 1) * cw + s; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - s;
      break;
    }
    case kHighShelf: {
      const float s = 2 * std::sqrt(A) * alpha;
      b0 = A * ((A + 1) + (A - 1) * cw + s); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - s);
      a0 = (A + 1) - (A - 1) * cw + s; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - s;
      break;
    }
    default: b0 = 1 - alpha; b1 = -2 * cw; b2 = 1 + alpha; a0 = 1 + alpha; a1 = -2 * cw; a2 = 1 - alpha; break;  // allpass
  }
  BiquadCoef c;
  c.b0 = b0 / a0; c.b1 = b1 / a0; c.b2 = b2 / a0; c.a1 = a1 / a0; c.a2 = a2 / a0;
  return c;
}

class FilterNode : public Node {
public:
  explicit FilterNode(uint32_t ch)
      : Node("filter", {{"type", 0.f, 0.f, 7.f}, {"freq", 1000.f, 10.f, 24000.f}, {"q", 0.7071f, 0.05f, 20.f}, {"gain_db", 0.f, -24.f, 24.f}, {"bypass", 0.f, 0.f, 1.f}}, ch) {}
  void process(const Block& in, const Block*, Block& out) override {
    out.channels = in.channels;
    if (p(4).target() > 0.5f) { out = in; return; }
    const int type = int(p(0).target() + 0.5f);
    // frequency is smoothed on a log scale so sweeps sound even
    const float lf = std::log(std::max(p(1).target(), 10.f));
    f_ = first_ ? lf : f_ + (lf - f_) * 0.4f;
    first_ = false;
    const BiquadCoef c = design_biquad(type, std::exp(f_), p(2).advance(), p(3).advance(), sr_);
    for (uint32_t ch = 0; ch < in.channels; ++ch) {
      float z1 = z1_[ch], z2 = z2_[ch];
      for (uint32_t i = 0; i < kBlock; ++i) {
        const float x = in.ch[ch][i];
        const float y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        out.ch[ch][i] = y;
      }
      z1_[ch] = flush_denormal(z1);
      z2_[ch] = flush_denormal(z2);
    }
  }
  void reset() override { std::memset(z1_, 0, sizeof z1_); std::memset(z2_, 0, sizeof z2_); }
private:
  float z1_[kMaxChannels] = {}, z2_[kMaxChannels] = {}, f_ = 0;
  bool first_ = true;
};

// ---- delay -------------------------------------------------------------------------------------------------------------------------------------
class DelayNode : public Node {
public:
  explicit DelayNode(uint32_t ch) : Node("delay", {{"time_ms", 250.f, 1.f, 2000.f}, {"feedback", 0.35f, 0.f, 0.95f}, {"mix", 0.3f, 0.f, 1.f}}, ch) {}
  void prepare(float sr) override {
    Node::prepare(sr);
    len_ = size_t(2.05f * sr) + 4;
    for (auto& b : buf_) b.assign(len_, 0.f);
    pos_ = 0;
  }
  void process(const Block& in, const Block*, Block& out) override {
    if (buf_[0].empty()) prepare(sr_);
    out.channels = in.channels;
    const float t_ms = p(0).advance(), fb = p(1).advance(), mix = p(2).advance();
    const float delay = clampf(t_ms * 0.001f * sr_, 1.f, float(len_ - 3));
    for (uint32_t i = 0; i < kBlock; ++i) {
      float rp = float(pos_) - delay;
      while (rp < 0) rp += float(len_);
      const size_t i0 = size_t(rp) % len_, i1 = (i0 + 1) % len_;
      const float fr = rp - std::floor(rp);
      for (uint32_t c = 0; c < in.channels; ++c) {
        const float d = buf_[c][i0] * (1 - fr) + buf_[c][i1] * fr;
        const float x = in.ch[c][i];
        buf_[c][pos_] = flush_denormal(x + d * fb);
        out.ch[c][i] = x * (1.f - mix) + d * mix;
      }
      pos_ = (pos_ + 1) % len_;
    }
  }
  void reset() override { for (auto& b : buf_) std::fill(b.begin(), b.end(), 0.f); }
private:
  std::vector<float> buf_[kMaxChannels];
  size_t len_ = 0, pos_ = 0;
};

// ---- reverb: 8-line feedback delay network with Hadamard mixing, per-line damping, input diffusion and pre-delay -------------------------------------
class ReverbNode : public Node {
public:
  explicit ReverbNode(uint32_t ch)
      : Node("reverb", {{"size", 1.f, 0.25f, 3.f}, {"decay_s", 1.8f, 0.1f, 20.f}, {"damping", 0.4f, 0.f, 1.f}, {"predelay_ms", 15.f, 0.f, 200.f}, {"mix", 0.3f, 0.f, 1.f}}, ch) {}
  void prepare(float sr) override {
    Node::prepare(sr);
    static const float base_ms[kLines] = {29.7f, 37.1f, 41.1f, 43.7f, 53.3f, 59.9f, 67.7f, 73.1f};
    for (int i = 0; i < kLines; ++i) {
      base_[i] = base_ms[i] * 0.001f * sr;
      line_[i].assign(size_t(base_[i] * 3.f) + 8, 0.f);
      pos_[i] = 0;
      lp_[i] = 0;
      len_cur_[i] = base_[i];
    }
    static const float ap_ms[2] = {3.2f, 4.9f};
    for (int i = 0; i < 2; ++i) { ap_[i].assign(size_t(ap_ms[i] * 0.001f * sr) + 2, 0.f); ap_pos_[i] = 0; }
    pre_.assign(size_t(0.205f * sr) + 4, 0.f);
    pre_pos_ = 0;
  }
  void process(const Block& in, const Block*, Block& out) override {
    if (line_[0].empty()) prepare(sr_);
    out.channels = in.channels;
    const float size = p(0).advance(), rt60 = p(1).advance(), damp = p(2).advance(), pre = p(3).advance(), mix = p(4).advance();
    const float damp_a = 1.f - damp * 0.92f;
    float g[kLines], target_len[kLines];
    for (int i = 0; i < kLines; ++i) {
      target_len[i] = std::max(base_[i] * size, 2.f);
      g[i] = std::pow(10.f, -3.f * target_len[i] / (std::max(rt60, 0.05f) * sr_));
    }
    const float pre_samples = clampf(pre * 0.001f * sr_, 0.f, float(pre_.size() - 2));
    for (uint32_t i = 0; i < kBlock; ++i) {
      float x = 0;
      for (uint32_t c = 0; c < in.channels; ++c) x += in.ch[c][i];
      x *= 1.f / float(in.channels);
      // pre-delay
      pre_[pre_pos_] = x;
      float rp = float(pre_pos_) - pre_samples;
      if (rp < 0) rp += float(pre_.size());
      { const size_t a = size_t(rp) % pre_.size(), b = (a + 1) % pre_.size(); const float f = rp - std::floor(rp); x = pre_[a] * (1 - f) + pre_[b] * f; }
      pre_pos_ = (pre_pos_ + 1) % pre_.size();
      // two Schroeder all-pass stages
      for (int k = 0; k < 2; ++k) {
        const float d = ap_[k][ap_pos_[k]];
        const float v = x - 0.6f * d;
        ap_[k][ap_pos_[k]] = flush_denormal(v);
        x = d + 0.6f * v;
        ap_pos_[k] = (ap_pos_[k] + 1) % ap_[k].size();
      }
      // delay network
      float v[kLines];
      for (int k = 0; k < kLines; ++k) {
        len_cur_[k] += (target_len[k] - len_cur_[k]) * 0.002f;  // size changes glide (pitch-shifts the tail, never clicks)
        const size_t n = line_[k].size();
        float rpk = float(pos_[k]) - len_cur_[k];
        if (rpk < 0) rpk += float(n);
        const size_t a = size_t(rpk) % n, b = (a + 1) % n;
        const float f = rpk - std::floor(rpk);
        float d = line_[k][a] * (1 - f) + line_[k][b] * f;
        lp_[k] += (d - lp_[k]) * damp_a;
        lp_[k] = flush_denormal(lp_[k]);
        v[k] = lp_[k] * g[k];
      }
      // fast Walsh-Hadamard transform (normalised): an orthogonal mixing matrix, so only the per-line gains decide the decay
      for (int len = 1; len < kLines; len <<= 1)
        for (int a = 0; a < kLines; a += len << 1)
          for (int b = a; b < a + len; ++b) { const float s = v[b], t = v[b + len]; v[b] = s + t; v[b + len] = s - t; }
      const float norm = 0.35355339f;  // 1/sqrt(8)
      float wl = 0, wr = 0;
      for (int k = 0; k < kLines; ++k) {
        const float fb = v[k] * norm;
        line_[k][pos_[k]] = flush_denormal(fb + x * 0.5f);
        pos_[k] = (pos_[k] + 1) % line_[k].size();
        const float tap = fb * ((k & 2) ? -1.f : 1.f);
        if (k & 1) wr += tap; else wl += tap;
      }
      wl *= 0.5f;
      wr *= 0.5f;
      for (uint32_t c = 0; c < in.channels; ++c) {
        const float wet = c == 0 ? wl : c == 1 ? wr : 0.f;
        const float wmono = in.channels == 1 ? 0.5f * (wl + wr) : wet;
        out.ch[c][i] = in.ch[c][i] * (1.f - mix) + wmono * mix;
      }
    }
  }
  void reset() override {
    for (auto& l : line_) std::fill(l.begin(), l.end(), 0.f);
    for (auto& a : ap_) std::fill(a.begin(), a.end(), 0.f);
    std::fill(pre_.begin(), pre_.end(), 0.f);
    std::fill(lp_, lp_ + kLines, 0.f);
  }
private:
  static constexpr int kLines = 8;
  std::vector<float> line_[kLines], ap_[2], pre_;
  size_t pos_[kLines] = {}, ap_pos_[2] = {}, pre_pos_ = 0;
  float base_[kLines] = {}, len_cur_[kLines] = {}, lp_[kLines] = {};
};

// ---- compressor (feed-forward, soft knee, optional side-chain) --------------------------------------------------------------------------------
class CompressorNode : public Node {
public:
  explicit CompressorNode(uint32_t ch)
      : Node("compressor", {{"threshold_db", -18.f, -60.f, 0.f}, {"ratio", 4.f, 1.f, 40.f}, {"attack_ms", 10.f, 0.1f, 200.f}, {"release_ms", 120.f, 5.f, 2000.f}, {"knee_db", 6.f, 0.f, 24.f}, {"makeup_db", 0.f, -24.f, 24.f}}, ch) {}
  bool uses_side() const override { return true; }
  float gain_reduction_db() const { return gr_db_.load(std::memory_order_relaxed); }
  void process(const Block& in, const Block* side, Block& out) override {
    out.channels = in.channels;
    const float thr = p(0).advance(), ratio = p(1).advance(), knee = p(4).advance(), makeup = p(5).advance();
    const float att = std::exp(-1.f / (std::max(p(2).advance(), 0.1f) * 0.001f * sr_)), rel = std::exp(-1.f / (std::max(p(3).advance(), 1.f) * 0.001f * sr_));
    const Block& det = side ? *side : in;
    float min_gr = 0;
    for (uint32_t i = 0; i < kBlock; ++i) {
      float lvl = 0;
      for (uint32_t c = 0; c < det.channels; ++c) lvl = std::max(lvl, std::fabs(det.ch[c][i]));
      const float lvl_db = gain_to_db(lvl);
      const float coef = lvl_db > env_db_ ? att : rel;
      env_db_ = lvl_db + coef * (env_db_ - lvl_db);
      const float over = env_db_ - thr;
      float gr;
      if (2.f * over < -knee) gr = 0.f;
      else if (2.f * std::fabs(over) <= knee) gr = (1.f / ratio - 1.f) * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.f * std::max(knee, 1e-3f));
      else gr = (1.f / ratio - 1.f) * over;
      min_gr = std::min(min_gr, gr);
      const float g = db_to_gain(gr + makeup);
      for (uint32_t c = 0; c < in.channels; ++c) out.ch[c][i] = in.ch[c][i] * g;
    }
    gr_db_.store(min_gr, std::memory_order_relaxed);
  }
  void reset() override { env_db_ = -120.f; }
private:
  float env_db_ = -120.f;
  std::atomic<float> gr_db_{0.f};
};

// ---- limiter: instant attack, smooth release, final hard clip so the output can never exceed the ceiling ----------------------------------------
class LimiterNode : public Node {
public:
  explicit LimiterNode(uint32_t ch) : Node("limiter", {{"ceiling_db", -0.3f, -24.f, 0.f}, {"release_ms", 80.f, 5.f, 1000.f}}, ch) {}
  void process(const Block& in, const Block*, Block& out) override {
    out.channels = in.channels;
    const float ceil = db_to_gain(p(0).advance());
    const float rel = std::exp(-1.f / (std::max(p(1).advance(), 1.f) * 0.001f * sr_));
    for (uint32_t i = 0; i < kBlock; ++i) {
      float pk = 0;
      for (uint32_t c = 0; c < in.channels; ++c) pk = std::max(pk, std::fabs(in.ch[c][i]));
      const float want = pk > ceil ? ceil / pk : 1.f;
      g_ = want < g_ ? want : want + rel * (g_ - want);
      for (uint32_t c = 0; c < in.channels; ++c) out.ch[c][i] = clampf(in.ch[c][i] * g_, -ceil, ceil);
    }
  }
  void reset() override { g_ = 1.f; }
private:
  float g_ = 1.f;
};

}  // namespace

std::unique_ptr<Node> make_node(const std::string& type, uint32_t channels) {
  if (type == "input") return std::make_unique<InputNode>(channels);
  if (type == "gain") return std::make_unique<GainNode>(channels);
  if (type == "pan") return std::make_unique<PanNode>(channels);
  if (type == "filter") return std::make_unique<FilterNode>(channels);
  if (type == "delay") return std::make_unique<DelayNode>(channels);
  if (type == "reverb") return std::make_unique<ReverbNode>(channels);
  if (type == "compressor") return std::make_unique<CompressorNode>(channels);
  if (type == "limiter") return std::make_unique<LimiterNode>(channels);
  if (type == "meter") return std::make_unique<MeterNode>(channels);
  return nullptr;
}

std::vector<std::string> node_types() { return {"input", "gain", "pan", "filter", "delay", "reverb", "compressor", "limiter", "meter"}; }

}  // namespace ignis::audio
