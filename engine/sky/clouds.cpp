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
                                 F(wind_scale, F32), F(wind_direction, F32), F(wind_speed, F32), F(shadow, F32), F(quality, U32), F(type, F32), F(resolution, U32), F(temporal, U32)});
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

// ---- 3D noise (periodic in all three axes over the unit cube) ----
uint32_t hash4(uint32_t x, uint32_t y, uint32_t z, uint32_t s) { return hash3(x ^ (z * 0x27d4eb2du), y, s + z * 0x165667b1u); }
float rnd3(uint32_t x, uint32_t y, uint32_t z, uint32_t s) { return float(hash4(x, y, z, s) & 0xffffffu) / float(0x1000000); }
uint32_t wrapi(int i, uint32_t p) { return uint32_t(((i % int(p)) + int(p)) % int(p)); }
float perlin3(float u, float v, float w, uint32_t p, uint32_t seed) {
  const float x = u * float(p), y = v * float(p), z = w * float(p);
  const int x0 = int(std::floor(x)), y0 = int(std::floor(y)), z0 = int(std::floor(z));
  const float fx = x - float(x0), fy = y - float(y0), fz = z - float(z0);
  auto grad = [&](int ix, int iy, int iz, float dx, float dy, float dz) {
    const uint32_t gx = wrapi(ix, p), gy = wrapi(iy, p), gz = wrapi(iz, p);
    const float a = rnd3(gx, gy, gz, seed) * 6.2831853f, cz = rnd3(gx, gy, gz, seed + 7u) * 2.f - 1.f, r = std::sqrt(1.f - cz * cz);
    return std::cos(a) * r * dx + std::sin(a) * r * dy + cz * dz;
  };
  const float ux = fade(fx), uy = fade(fy), uz = fade(fz);
  float c[2];
  for (int k = 0; k < 2; ++k) {
    const float dz = fz - float(k);
    const float n00 = grad(x0, y0, z0 + k, fx, fy, dz), n10 = grad(x0 + 1, y0, z0 + k, fx - 1.f, fy, dz);
    const float n01 = grad(x0, y0 + 1, z0 + k, fx, fy - 1.f, dz), n11 = grad(x0 + 1, y0 + 1, z0 + k, fx - 1.f, fy - 1.f, dz);
    const float a = n00 + (n10 - n00) * ux, b = n01 + (n11 - n01) * ux;
    c[k] = a + (b - a) * uy;
  }
  return c[0] + (c[1] - c[0]) * uz;
}
float worley3(float u, float v, float w, uint32_t p, uint32_t seed) {
  const float x = u * float(p), y = v * float(p), z = w * float(p);
  const int cx = int(std::floor(x)), cy = int(std::floor(y)), cz = int(std::floor(z));
  float best = 4.f;
  for (int k = -1; k <= 1; ++k)
    for (int j = -1; j <= 1; ++j)
      for (int i = -1; i <= 1; ++i) {
        const int gx = cx + i, gy = cy + j, gz = cz + k;
        const uint32_t wx = wrapi(gx, p), wy = wrapi(gy, p), wz = wrapi(gz, p);
        const float px = float(gx) + rnd3(wx, wy, wz, seed), py = float(gy) + rnd3(wx, wy, wz, seed + 17u), pz = float(gz) + rnd3(wx, wy, wz, seed + 31u);
        best = std::min(best, (px - x) * (px - x) + (py - y) * (py - y) + (pz - z) * (pz - z));
      }
  return 1.f - std::min(std::sqrt(best), 1.f);
}
float fbm_perlin3(float u, float v, float w, uint32_t p, int oct, uint32_t seed) {
  float s = 0.f, a = 0.5f, t = 0.f;
  for (int o = 0; o < oct; ++o) { s += a * perlin3(u, v, w, p << o, seed + uint32_t(o)); t += a; a *= 0.5f; }
  return s / t;
}
float fbm_worley3(float u, float v, float w, uint32_t p, int oct, uint32_t seed) {
  float s = 0.f, a = 0.625f, t = 0.f;
  for (int o = 0; o < oct; ++o) { s += a * worley3(u, v, w, p << o, seed + uint32_t(o)); t += a; a *= 0.4f; }
  return s / t;
}

TextureData build_detail_noise() {
  constexpr uint32_t N = kCloud3DSize, W = kCloud3DSlice * kCloud3DCols, H = kCloud3DSlice * kCloud3DRows;
  std::vector<float> ch[4];
  for (auto& c : ch) c.resize(size_t(N) * N * N);
  for (uint32_t z = 0; z < N; ++z)
    for (uint32_t y = 0; y < N; ++y)
      for (uint32_t x = 0; x < N; ++x) {
        const float u = (float(x) + 0.5f) / N, v = (float(y) + 0.5f) / N, w = (float(z) + 0.5f) / N;
        const size_t i = (size_t(z) * N + y) * N + x;
        const float pn = fbm_perlin3(u, v, w, 4, 3, 401u) * 0.5f + 0.5f, wn = fbm_worley3(u, v, w, 4, 3, 503u);
        ch[0][i] = std::clamp((pn - (wn - 1.f)) / (1.f - (wn - 1.f)) , 0.f, 1.f);   // Perlin-Worley: Perlin remapped by Worley
        ch[1][i] = wn;
        ch[2][i] = fbm_worley3(u, v, w, 8, 2, 607u);
        ch[3][i] = pn;
      }
  std::vector<uint8_t> q[4];
  for (auto& c : q) c.resize(size_t(N) * N * N);
  for (int c = 0; c < 4; ++c) {   // stretch each channel to the full range
    const auto [lo, hi] = std::minmax_element(ch[c].begin(), ch[c].end());
    const float a = *lo, b = std::max(*hi - *lo, 1e-6f);
    for (size_t i = 0; i < ch[c].size(); ++i) q[c][i] = uint8_t(std::lround(std::clamp((ch[c][i] - a) / b, 0.f, 1.f) * 255.f));
  }
  std::vector<uint8_t> rgba(size_t(W) * H * 4, 0);
  for (uint32_t z = 0; z < N; ++z) {
    const uint32_t ox = (z % kCloud3DCols) * kCloud3DSlice, oy = (z / kCloud3DCols) * kCloud3DSlice;
    for (uint32_t y = 0; y < kCloud3DSlice; ++y)
      for (uint32_t x = 0; x < kCloud3DSlice; ++x) {
        const uint32_t sx = (x + N - 1) % N, sy = (y + N - 1) % N;   // border texels repeat the opposite edge
        const size_t src = (size_t(z) * N + sy) * N + sx, dst = (size_t(oy + y) * W + ox + x) * 4;
        for (int c = 0; c < 4; ++c) rgba[dst + size_t(c)] = q[c][src];
      }
  }
  return make_texture(rgba.data(), W, H, false);
}

float finite_or(float v, float d) { return std::isfinite(v) ? v : d; }
float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
}  // namespace

const TextureData& cloud_noise() {
  static const TextureData t = build_noise();
  return t;
}

const TextureData& cloud_detail_noise() {
  static const TextureData t = build_detail_noise();
  return t;
}

void cloud_detail_sample(const float p[3], float out[4]) {
  const TextureData& t = cloud_detail_noise();
  const std::vector<uint8_t>& m = t.mips[0];
  constexpr float N = float(kCloud3DSize);
  float q[3];
  for (int i = 0; i < 3; ++i) q[i] = (p[i] - std::floor(p[i])) * N;
  const float zf = q[2] - 0.5f, z0 = std::floor(zf), fz = zf - z0;
  const uint32_t s[2] = {wrapi(int(z0), kCloud3DSize), wrapi(int(z0) + 1, kCloud3DSize)};
  const float u = q[0] + 0.5f, v = q[1] + 0.5f;   // slice coordinates (q + 1, past the border) less half a texel
  const int x0 = int(std::floor(u)), y0 = int(std::floor(v));
  const float fx = u - float(x0), fy = v - float(y0);
  for (int c = 0; c < 4; ++c) out[c] = 0.f;
  for (int k = 0; k < 2; ++k) {
    const uint32_t ox = (s[k] % kCloud3DCols) * kCloud3DSlice, oy = (s[k] / kCloud3DCols) * kCloud3DSlice;
    auto tex = [&](int ix, int iy, int c) {
      const uint32_t xx = ox + uint32_t(std::clamp(ix, 0, int(kCloud3DSlice) - 1)), yy = oy + uint32_t(std::clamp(iy, 0, int(kCloud3DSlice) - 1));
      return float(m[(size_t(yy) * t.width + xx) * 4 + size_t(c)]) / 255.f;
    };
    const float wk = k == 0 ? 1.f - fz : fz;
    for (int c = 0; c < 4; ++c) {
      const float a = tex(x0, y0, c) + (tex(x0 + 1, y0, c) - tex(x0, y0, c)) * fx;
      const float b = tex(x0, y0 + 1, c) + (tex(x0 + 1, y0 + 1, c) - tex(x0, y0 + 1, c)) * fx;
      out[c] += wk * (a + (b - a) * fy);
    }
  }
}

CloudTypeParams cloud_type_params(float type) {
  //                                  top_min top_shape billow anvil
  static constexpr CloudTypeParams kRows[4] = {{0.12f, 0.10f, 0.25f, 0.f},    // stratus: a thin, even sheet
                                               {0.20f, 0.30f, 0.55f, 0.f},    // stratocumulus: low, lumpy rolls
                                               {0.00f, 1.00f, 0.80f, 0.f},    // cumulus: domes as tall as they are dense
                                               {0.35f, 0.65f, 0.60f, 1.f}};   // cumulonimbus: towers through the deck, an anvil on top
  const float t = std::clamp(std::isfinite(type) ? type : 2.f, 0.f, 3.f);
  const int i = std::min(int(t), 2);
  const float f = t - float(i);
  const CloudTypeParams& a = kRows[i];
  const CloudTypeParams& b = kRows[i + 1];
  return {a.top_min + (b.top_min - a.top_min) * f, a.top_shape + (b.top_shape - a.top_shape) * f, a.billow + (b.billow - a.billow) * f,
          a.anvil + (b.anvil - a.anvil) * f};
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
  p.type = clampf(finite_or(c.type, 2.f), 0.f, 3.f);
  p.resolution = std::min(c.resolution, 2u);
  p.temporal = c.temporal != 0;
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

float cloud_column(const CloudParams& p, float shape) {
  if (shape <= 0.f) return 0.f;
  const CloudTypeParams t = cloud_type_params(p.type);
  const float x = std::min(shape / 0.25f, 1.f);
  return std::min(t.top_min * x * x * (3.f - 2.f * x) + t.top_shape * shape, 1.f);
}

float cloud_transmittance(const CloudParams& p, const float pos[3], const float to_light[3]) {
  if (p.mode == CloudMode::Off || to_light[1] <= 0.02f) return 1.f;
  const float mid = p.base + 0.5f * p.thickness;
  const float t = (mid - pos[1]) / to_light[1];
  if (t < 0.f) return 1.f;   // above the deck
  const float s = cloud_shape(p, pos[0] + to_light[0] * t, pos[2] + to_light[2] * t, int(kCloudShadowLod));
  return std::exp(-cloud_column(p, s) * p.sigma * p.thickness * 0.15f);
}

void cloud_sky_cover(const CloudParams& p, const float pos[3], float* cover, float* through) {
  *cover = 0.f;
  *through = 0.f;
  if (p.mode == CloudMode::Off) return;
  const float mid = p.base + 0.5f * p.thickness;
  if (mid <= pos[1]) return;   // above the deck: the sky above is clear
  double wsum = 0.0, wc = 0.0, wt = 0.0;
  constexpr int kAz = 24, kEl = 10;
  for (int e = 0; e < kEl; ++e) {
    const float el = (float(e) + 0.5f) / float(kEl) * 0.5f * 3.14159265f;   // elevation
    const float cy = std::sin(el), cr = std::cos(el);
    const double w = double(cy) * double(cr);   // cosine weight x solid angle (cos elevation)
    for (int a = 0; a < kAz; ++a) {
      const float az = (float(a) + 0.5f) / float(kAz) * 2.f * 3.14159265f;
      const float d[3] = {cr * std::cos(az), cy, cr * std::sin(az)};
      const float t = (mid - pos[1]) / std::max(d[1], 0.02f);
      const float s = cloud_shape(p, pos[0] + d[0] * t, pos[2] + d[2] * t, int(kCloudShadowLod));
      const float col = cloud_column(p, s);
      const float od = col * p.sigma * p.thickness;
      // the deck towards d: hidden sky (as the layer mode), faded into the haze far away (as the drawn clouds)
      const float hide = (1.f - std::exp(-0.5f * od / std::max(d[1], 0.08f))) * std::exp(-t / 40000.f);
      wsum += w;
      wc += w * hide;
      wt += w * hide * (0.05 + 0.25 * std::exp(-0.3f * od));   // light through the cloud to its base (multiple scattering: a slow fall)
    }
  }
  *cover = wsum > 0.0 ? float(wc / wsum) : 0.f;
  *through = wc > 1e-9 ? float(wt / wc) : 0.f;
}

}  // namespace ignis::sky
