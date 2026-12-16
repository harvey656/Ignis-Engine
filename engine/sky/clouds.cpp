#include "sky/clouds.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace ignis::sky {

CloudComponents register_cloud_components(World& world, SceneSchema& schema) {
  CloudComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(Clouds, name)), 1}
  c.clouds = schema.add<Clouds>(world, "Clouds",
                                {F(mode, U32), F(coverage, F32), F(density, F32), F(altitude, F32), F(thickness, F32), F(scale, F32), F(detail, F32),
                                 F(wind_scale, F32), F(wind_direction, F32), F(wind_speed, F32), F(shadow, F32), F(quality, U32)});
#undef F
  return c;
}

namespace {
constexpr uint32_t kN = 128;
uint32_t hash3(uint32_t x, uint32_t y, uint32_t s) {
  uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u ^ s * 0xcb1ab31fu;
  h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
  return h;
}
float rnd(uint32_t x, uint32_t y, uint32_t s) { return float(hash3(x, y, s) & 0xffffffu) / float(0x1000000); }
float fade(float t) { return t * t * t * (t * (t * 6.f - 15.f) + 10.f); }
// gradient noise with period `p` cells over the unit square, at (u, v) in [0, 1)
float perlin(float u, float v, uint32_t p, uint32_t seed) {
  const float x = u * float(p), y = v * float(p);
  const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
  const float fx = x - float(x0), fy = y - float(y0);
  auto grad = [&](int ix, int iy, float dx, float dy) {
    const uint32_t gx = uint32_t(((ix % int(p)) + int(p)) % int(p)), gy = uint32_t(((iy % int(p)) + int(p)) % int(p));
    const float a = rnd(gx, gy, seed) * 6.2831853f;
    return std::cos(a) * dx + std::sin(a) * dy;
  };
  const float n00 = grad(x0, y0, fx, fy), n10 = grad(x0 + 1, y0, fx - 1.f, fy);
  const float n01 = grad(x0, y0 + 1, fx, fy - 1.f), n11 = grad(x0 + 1, y0 + 1, fx - 1.f, fy - 1.f);
  const float ux = fade(fx), uy = fade(fy);
  return (n00 + (n10 - n00) * ux) + ((n01 + (n11 - n01) * ux) - (n00 + (n10 - n00) * ux)) * uy;
}
// 1 - distance to the nearest feature point (cellular, period p)
float worley(float u, float v, uint32_t p, uint32_t seed) {
  const float x = u * float(p), y = v * float(p);
  const int cx = int(std::floor(x)), cy = int(std::floor(y));
  float best = 4.f;
  for (int j = -1; j <= 1; ++j)
    for (int i = -1; i <= 1; ++i) {
      const int gx = cx + i, gy = cy + j;
      const uint32_t wx = uint32_t(((gx % int(p)) + int(p)) % int(p)), wy = uint32_t(((gy % int(p)) + int(p)) % int(p));
      const float px = float(gx) + rnd(wx, wy, seed), py = float(gy) + rnd(wx, wy, seed + 17u);
      best = std::min(best, (px - x) * (px - x) + (py - y) * (py - y));
    }
  return 1.f - std::min(std::sqrt(best), 1.f);
}
float fbm_perlin(float u, float v, uint32_t p, int oct, uint32_t seed) {
  float s = 0.f, a = 0.5f, w = 0.f;
  for (int o = 0; o < oct; ++o) { s += a * perlin(u, v, p << o, seed + uint32_t(o)); w += a; a *= 0.5f; }
  return s / w;
}
float fbm_worley(float u, float v, uint32_t p, int oct, uint32_t seed) {
  float s = 0.f, a = 0.6f, w = 0.f;
  for (int o = 0; o < oct; ++o) { s += a * worley(u, v, p << o, seed + uint32_t(o)); w += a; a *= 0.45f; }
  return s / w;
}

TextureData build_noise() {
  std::vector<float> ch[4];
  for (auto& c : ch) c.resize(size_t(kN) * kN);
  for (uint32_t y = 0; y < kN; ++y)
    for (uint32_t x = 0; x < kN; ++x) {
      const float u = (float(x) + 0.5f) / kN, v = (float(y) + 0.5f) / kN;
      const size_t i = size_t(y) * kN + x;
      ch[0][i] = 0.6f * fbm_perlin(u, v, 4, 5, 11u) + 0.4f * fbm_worley(u, v, 4, 3, 101u);
      ch[1][i] = fbm_worley(u, v, 4, 3, 101u);
      ch[2][i] = fbm_perlin(u, v, 8, 4, 211u);
      ch[3][i] = fbm_worley(u, v, 8, 3, 307u);
    }
  {   // the shape channel: equalised, so a coverage of c clouds about c of the sky
    std::vector<uint32_t> order(ch[0].size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return ch[0][a] < ch[0][b]; });
    for (size_t r = 0; r < order.size(); ++r) ch[0][order[r]] = float(r) / float(order.size() - 1);
  }
  std::vector<uint8_t> rgba(size_t(kN) * kN * 4);
  for (int c = 0; c < 4; ++c) {   // stretch each channel to the full range
    const auto [lo, hi] = std::minmax_element(ch[c].begin(), ch[c].end());
    const float a = *lo, b = std::max(*hi - *lo, 1e-6f);
    for (size_t i = 0; i < ch[c].size(); ++i) rgba[i * 4 + size_t(c)] = uint8_t(std::lround(std::clamp((ch[c][i] - a) / b, 0.f, 1.f) * 255.f));
  }
  return make_texture(rgba.data(), kN, kN, false);
}

float finite_or(float v, float d) { return std::isfinite(v) ? v : d; }
float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
}  // namespace

const TextureData& cloud_noise() {
  static const TextureData t = build_noise();
  return t;
}

CloudParams cloud_params_from(const Clouds& c, const float offset[2]) {
  CloudParams p;
  p.mode = c.mode == 1 ? CloudMode::Layer : c.mode == 2 ? CloudMode::Volume : CloudMode::Off;
  p.coverage = clampf(finite_or(c.coverage, 0.45f), 0.f, 1.f);
  p.sigma = clampf(finite_or(c.density, 1.f), 0.f, 100.f) * kCloudSigma;
  p.base = clampf(finite_or(c.altitude, 1500.f), -1e4f, 2e4f);
  p.thickness = clampf(finite_or(c.thickness, 1200.f), 10.f, 1e4f);
  p.inv_tile = 1.f / (kCloudTileMetres * clampf(finite_or(c.scale, 1.f), 0.01f, 100.f));
  p.detail = clampf(finite_or(c.detail, 0.5f), 0.f, 1.f);
  p.shadow = clampf(finite_or(c.shadow, 1.f), 0.f, 1.f);
  p.quality = std::min(c.quality, 3u);
  for (int i = 0; i < 2; ++i) p.offset[i] = std::isfinite(offset[i]) ? offset[i] : 0.f;
  if (p.coverage <= 0.f || p.sigma <= 0.f) p.mode = CloudMode::Off;
  return p;
}

float cloud_shape(const CloudParams& p, float x, float z, int lod) {
  const TextureData& t = cloud_noise();
  lod = std::clamp(lod, 0, int(t.mips.size()) - 1);
  const uint32_t w = t.mip_width(size_t(lod)), h = t.mip_height(size_t(lod));
  const std::vector<uint8_t>& m = t.mips[size_t(lod)];
  float u = (x + p.offset[0]) * p.inv_tile, v = (z + p.offset[1]) * p.inv_tile;
  u = (u - std::floor(u)) * float(w) - 0.5f;
  v = (v - std::floor(v)) * float(h) - 0.5f;
  const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
  const float fx = u - float(x0), fy = v - float(y0);
  auto tex = [&](int ix, int iy, int c) {
    const uint32_t xx = uint32_t(((ix % int(w)) + int(w)) % int(w)), yy = uint32_t(((iy % int(h)) + int(h)) % int(h));
    return float(m[(size_t(yy) * w + xx) * 4 + size_t(c)]) / 255.f;
  };
  const float a = tex(x0, y0, 0) + (tex(x0 + 1, y0, 0) - tex(x0, y0, 0)) * fx;
  const float b = tex(x0, y0 + 1, 0) + (tex(x0 + 1, y0 + 1, 0) - tex(x0, y0 + 1, 0)) * fx;
  const float s = a + (b - a) * fy;
  return clampf((s - (1.f - p.coverage)) / std::max(p.coverage, 0.05f), 0.f, 1.f);
}

float cloud_transmittance(const CloudParams& p, const float pos[3], const float to_light[3]) {
  if (p.mode == CloudMode::Off || to_light[1] <= 0.02f) return 1.f;
  const float mid = p.base + 0.5f * p.thickness;
  const float t = (mid - pos[1]) / to_light[1];
  if (t < 0.f) return 1.f;   // above the deck
  const float s = cloud_shape(p, pos[0] + to_light[0] * t, pos[2] + to_light[2] * t, int(kCloudShadowLod));
  return std::exp(-s * p.sigma * p.thickness * 0.15f);
}

}  // namespace ignis::sky
