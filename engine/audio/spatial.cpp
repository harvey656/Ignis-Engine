#include "audio/spatial.h"

#include <cmath>
#include <limits>

namespace ignis::audio {

float distance_gain(Rolloff model, float dist, float min_dist, float max_dist, float factor) {
  min_dist = std::max(min_dist, 1e-3f);
  max_dist = std::max(max_dist, min_dist + 1e-3f);
  factor = std::max(factor, 0.f);
  const float d = clampf(dist, min_dist, max_dist);
  float g = 1.f;
  switch (model) {
    case Rolloff::None: g = 1.f; break;
    case Rolloff::Inverse: g = min_dist / (min_dist + factor * (d - min_dist)); break;
    case Rolloff::Linear: g = 1.f - clampf(factor, 0.f, 1.f) * (d - min_dist) / (max_dist - min_dist); break;
    case Rolloff::Exponential: g = std::pow(d / min_dist, -factor); break;
  }
  if (dist > max_dist) g *= std::max(0.f, 1.f - (dist - max_dist) / (0.25f * max_dist));
  return clampf(g, 0.f, 1.f);
}

float doppler_ratio(const float lv[3], const float ev[3], const float s[3], float factor) {
  if (factor <= 0.f) return 1.f;
  const float vl = clampf(lv[0] * s[0] + lv[1] * s[1] + lv[2] * s[2], -0.9f * kSpeedOfSound, 0.9f * kSpeedOfSound) * factor;
  const float ve = clampf(ev[0] * s[0] + ev[1] * s[1] + ev[2] * s[2], -0.9f * kSpeedOfSound, 0.9f * kSpeedOfSound) * factor;
  return (kSpeedOfSound + vl) / (kSpeedOfSound + ve);
}

namespace {
void cross(const float a[3], const float b[3], float o[3]) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void normalise(float v[3]) {
  const float n = std::sqrt(dot(v, v));
  if (n > 1e-9f) { v[0] /= n; v[1] /= n; v[2] /= n; }
}
}  // namespace

Direction listener_direction(const Listener& l, const float p[3]) {
  float d[3] = {p[0] - l.pos[0], p[1] - l.pos[1], p[2] - l.pos[2]};
  Direction r{};
  r.distance = std::sqrt(dot(d, d));
  if (r.distance < 1e-6f) { r.azimuth = 0; r.elevation = 0; r.to_emitter[2] = -1.f; return r; }
  r.to_emitter[0] = d[0] / r.distance; r.to_emitter[1] = d[1] / r.distance; r.to_emitter[2] = d[2] / r.distance;
  float fwd[3] = {l.fwd[0], l.fwd[1], l.fwd[2]}, up[3] = {l.up[0], l.up[1], l.up[2]}, right[3];
  normalise(fwd);
  cross(fwd, up, right);
  normalise(right);
  cross(right, fwd, up);  // re-orthogonalised up
  const float x = dot(d, right), y = dot(d, up), z = dot(d, fwd);
  r.azimuth = std::atan2(x, z);
  r.elevation = std::asin(clampf(y / r.distance, -1.f, 1.f));
  return r;
}

SpeakerLayout speaker_layout(uint32_t channels) {
  SpeakerLayout s;
  const float nan = std::numeric_limits<float>::quiet_NaN();
  switch (channels) {
    case 1: s.channels = 1; s.azimuth_deg[0] = 0; break;
    case 4: s.channels = 4; { const float a[4] = {-45, 45, -135, 135}; for (int i = 0; i < 4; ++i) s.azimuth_deg[i] = a[i]; } break;
    case 6: s.channels = 6; { const float a[6] = {-30, 30, 0, nan, -110, 110}; for (int i = 0; i < 6; ++i) s.azimuth_deg[i] = a[i]; } break;
    case 8: s.channels = 8; { const float a[8] = {-30, 30, 0, nan, -90, 90, -150, 150}; for (int i = 0; i < 8; ++i) s.azimuth_deg[i] = a[i]; } break;
    default: s.channels = 2; s.azimuth_deg[0] = -30; s.azimuth_deg[1] = 30; break;
  }
  return s;
}

void pan_gains(const SpeakerLayout& lay, float az, float el, float spread, float out[kMaxChannels]) {
  for (uint32_t i = 0; i < kMaxChannels; ++i) out[i] = 0.f;
  const uint32_t n = lay.channels;
  if (n == 1) { out[0] = 1.f; return; }
  if (n == 2) {
    const float x = clampf(std::sin(az) * std::cos(el), -1.f, 1.f);  // lateral position: front and back mirror
    const float ang = (x + 1.f) * 0.25f * kPi;
    out[0] = std::cos(ang);
    out[1] = std::sin(ang);
  } else {
    // pairwise panning on the horizontal circle (elevation is folded into the horizontal plane)
    uint32_t idx[kMaxChannels];
    float ang[kMaxChannels];
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i)
      if (!std::isnan(lay.azimuth_deg[i])) { idx[m] = i; ang[m] = lay.azimuth_deg[i] * kPi / 180.f; ++m; }
    for (uint32_t i = 1; i < m; ++i)  // sort by angle (insertion sort, m <= 7)
      for (uint32_t j = i; j > 0 && ang[j] < ang[j - 1]; --j) { std::swap(ang[j], ang[j - 1]); std::swap(idx[j], idx[j - 1]); }
    float a = std::atan2(std::sin(az), std::cos(az));
    uint32_t lo = m - 1, hi = 0;  // the pair that brackets `a` (wrapping around +-pi)
    for (uint32_t i = 0; i < m; ++i)
      if (ang[i] <= a) lo = i;
    hi = (lo + 1) % m;
    float a0 = ang[lo], a1 = ang[hi];
    if (a1 <= a0) a1 += 2.f * kPi;
    if (a < a0) a += 2.f * kPi;
    // solve g0*u0 + g1*u1 = u  (2D unit vectors)
    const float u0x = std::sin(a0), u0y = std::cos(a0), u1x = std::sin(a1), u1y = std::cos(a1), ux = std::sin(a), uy = std::cos(a);
    const float det = u0x * u1y - u1x * u0y;
    float g0 = 0.f, g1 = 0.f;
    if (std::fabs(det) > 1e-6f) { g0 = (ux * u1y - u1x * uy) / det; g1 = (u0x * uy - ux * u0y) / det; }
    g0 = std::max(g0, 0.f);
    g1 = std::max(g1, 0.f);
    const float nrm = std::sqrt(g0 * g0 + g1 * g1);
    if (nrm > 1e-6f) { g0 /= nrm; g1 /= nrm; } else { g0 = 1.f; g1 = 0.f; }
    out[idx[lo]] += g0;
    out[idx[hi]] += g1;
  }
  spread = clampf(spread, 0.f, 1.f);
  if (spread > 0.f) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) if (!std::isnan(lay.azimuth_deg[i])) ++m;
    const float even = 1.f / std::sqrt(float(std::max<uint32_t>(m, 1)));
    float sum = 0;
    for (uint32_t i = 0; i < n; ++i) {
      if (std::isnan(lay.azimuth_deg[i])) { out[i] = 0.f; continue; }
      out[i] = out[i] * (1.f - spread) + even * spread;
      sum += out[i] * out[i];
    }
    const float k = sum > 1e-9f ? 1.f / std::sqrt(sum) : 1.f;
    for (uint32_t i = 0; i < n; ++i) out[i] *= k;
  }
}

BinauralParams binaural_params(float az, float el) {
  BinauralParams b{};
  const float lateral = clampf(std::sin(az) * std::cos(el), -1.f, 1.f);  // -1 left .. +1 right
  const float theta = std::asin(lateral);
  const float head_radius = 0.0875f;
  const float itd = head_radius / kSpeedOfSound * (std::fabs(theta) + std::sin(std::fabs(theta)));  // Woodworth: 0.66 ms at 90 degrees
  const float shadow = std::fabs(lateral);
  const float far_cut = 20000.f * std::pow(1800.f / 20000.f, shadow), near_cut = 20000.f;  // far ear: 20 kHz ahead, 1.8 kHz at the side
  const float far_gain = 1.f - 0.3f * shadow;
  if (lateral >= 0.f) { b.delay_left = itd; b.delay_right = 0.f; b.lp_left_hz = far_cut; b.lp_right_hz = near_cut; b.gain_left = far_gain; b.gain_right = 1.f; }
  else { b.delay_right = itd; b.delay_left = 0.f; b.lp_right_hz = far_cut; b.lp_left_hz = near_cut; b.gain_right = far_gain; b.gain_left = 1.f; }
  const float rear = clampf((std::fabs(az) - 0.5f * kPi) / (0.5f * kPi), 0.f, 1.f);  // 0 at the sides, 1 directly behind
  if (rear > 0.f) {
    const float cut = 20000.f * std::pow(5000.f / 20000.f, rear);
    b.lp_left_hz = std::min(b.lp_left_hz, cut);
    b.lp_right_hz = std::min(b.lp_right_hz, cut);
    b.gain_left *= 1.f - 0.15f * rear;
    b.gain_right *= 1.f - 0.15f * rear;
  }
  return b;
}

}  // namespace ignis::audio
