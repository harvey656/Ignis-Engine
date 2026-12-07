#include "render/env_map.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace ignis {

namespace {
constexpr float kPi = 3.14159265358979f;

struct Level {
  uint32_t w = 0, h = 0;
  std::vector<float> px;  // rgb
};

uint32_t pow2_floor(uint32_t v) {
  uint32_t p = 1;
  while (p * 2 <= v) p *= 2;
  return p;
}

// Area-averaging resample (box over the covered source texels); degenerates to nearest when enlarging.
Level resample(const float* src, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
  Level out;
  out.w = dw;
  out.h = dh;
  out.px.resize(size_t(dw) * dh * 3);
  for (uint32_t y = 0; y < dh; ++y) {
    const uint32_t y0 = uint32_t(uint64_t(y) * sh / dh), y1 = std::max(y0 + 1, uint32_t(uint64_t(y + 1) * sh / dh));
    for (uint32_t x = 0; x < dw; ++x) {
      const uint32_t x0 = uint32_t(uint64_t(x) * sw / dw), x1 = std::max(x0 + 1, uint32_t(uint64_t(x + 1) * sw / dw));
      double acc[3] = {0, 0, 0};
      for (uint32_t yy = y0; yy < std::min(y1, sh); ++yy)
        for (uint32_t xx = x0; xx < std::min(x1, sw); ++xx)
          for (int c = 0; c < 3; ++c) acc[c] += src[(size_t(yy) * sw + xx) * 3 + size_t(c)];
      const double n = double(std::min(y1, sh) - y0) * double(std::min(x1, sw) - x0);
      for (int c = 0; c < 3; ++c) out.px[(size_t(y) * dw + x) * 3 + size_t(c)] = float(acc[c] / n);
    }
  }
  return out;
}

Level halve(const Level& s) {
  Level o;
  o.w = std::max(s.w / 2, 1u);
  o.h = std::max(s.h / 2, 1u);
  o.px.resize(size_t(o.w) * o.h * 3);
  for (uint32_t y = 0; y < o.h; ++y)
    for (uint32_t x = 0; x < o.w; ++x)
      for (int c = 0; c < 3; ++c) {
        const uint32_t x0 = std::min(x * 2, s.w - 1), x1 = std::min(x * 2 + 1, s.w - 1), y0 = std::min(y * 2, s.h - 1), y1 = std::min(y * 2 + 1, s.h - 1);
        auto at = [&](uint32_t xx, uint32_t yy) { return s.px[(size_t(yy) * s.w + xx) * 3 + size_t(c)]; };
        o.px[(size_t(y) * o.w + x) * 3 + size_t(c)] = 0.25f * (at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1));
      }
  return o;
}

void bilinear(const Level& l, float u, float v, float out[3]) {
  const float fx = u * float(l.w) - 0.5f, fy = std::clamp(v * float(l.h) - 0.5f, 0.f, float(l.h - 1));
  const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
  const float tx = fx - float(x0), ty = fy - float(y0);
  auto wrapx = [&](int x) { return uint32_t(((x % int(l.w)) + int(l.w)) % int(l.w)); };
  const uint32_t xa = wrapx(x0), xb = wrapx(x0 + 1), ya = uint32_t(std::clamp(y0, 0, int(l.h) - 1)), yb = uint32_t(std::clamp(y0 + 1, 0, int(l.h) - 1));
  for (int c = 0; c < 3; ++c) {
    auto at = [&](uint32_t x, uint32_t y) { return l.px[(size_t(y) * l.w + x) * 3 + size_t(c)]; };
    out[c] = (at(xa, ya) * (1 - tx) + at(xb, ya) * tx) * (1 - ty) + (at(xa, yb) * (1 - tx) + at(xb, yb) * tx) * ty;
  }
}

void sample_chain(const std::vector<Level>& chain, const float d[3], float lod, float out[3]) {
  float u, v;
  dir_to_equirect(d, &u, &v);
  lod = std::clamp(lod, 0.f, float(chain.size() - 1));
  const int l0 = int(std::floor(lod));
  const int l1 = std::min(l0 + 1, int(chain.size()) - 1);
  const float t = lod - float(l0);
  float a[3], b[3];
  bilinear(chain[size_t(l0)], u, v, a);
  bilinear(chain[size_t(l1)], u, v, b);
  for (int c = 0; c < 3; ++c) out[c] = a[c] * (1 - t) + b[c] * t;
}

float radical_inverse(uint32_t bits) {
  bits = (bits << 16u) | (bits >> 16u);
  bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
  bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
  bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
  bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
  return float(bits) * 2.3283064365386963e-10f;
}

std::atomic<uint64_t> g_next_id{1};
}  // namespace

uint16_t float_to_half(float f) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  const uint32_t sign = (x >> 16) & 0x8000u;
  const int32_t exp = int32_t((x >> 23) & 0xFF) - 127 + 15;
  uint32_t mant = x & 0x7FFFFFu;
  if (((x >> 23) & 0xFF) == 0xFF) return uint16_t(sign | 0x7C00u | (mant ? 0x200u : 0u));
  if (exp >= 31) return uint16_t(sign | 0x7BFFu);  // clamp to the largest finite half
  if (exp <= 0) {
    if (exp < -10) return uint16_t(sign);
    mant |= 0x800000u;
    const uint32_t shift = uint32_t(14 - exp);
    uint32_t h = mant >> shift;
    if ((mant >> (shift - 1)) & 1u) ++h;  // round half up (good enough for denormals)
    return uint16_t(sign | h);
  }
  uint32_t h = (uint32_t(exp) << 10) | (mant >> 13);
  const uint32_t rem = mant & 0x1FFFu;
  if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) ++h;  // round to nearest even (may carry into the exponent)
  if ((h & 0x7C00u) == 0x7C00u) h = 0x7BFFu;
  return uint16_t(sign | h);
}

float half_to_float(uint16_t h) {
  const uint32_t sign = uint32_t(h & 0x8000u) << 16;
  uint32_t exp = (h >> 10) & 0x1Fu, mant = h & 0x3FFu, x;
  if (exp == 0) {
    if (mant == 0) x = sign;
    else {
      exp = 1;
      while (!(mant & 0x400u)) { mant <<= 1; --exp; }
      mant &= 0x3FFu;
      x = sign | ((exp + 112) << 23) | (mant << 13);
    }
  } else if (exp == 31) {
    x = sign | 0x7F800000u | (mant << 13);
  } else {
    x = sign | ((exp + 112) << 23) | (mant << 13);
  }
  float f;
  std::memcpy(&f, &x, 4);
  return f;
}

void dir_to_equirect(const float d[3], float* u, float* v) {
  *u = std::atan2(d[0], -d[2]) / (2.f * kPi) + 0.5f;
  *v = std::acos(std::clamp(d[1], -1.f, 1.f)) / kPi;
}

void equirect_to_dir(float u, float v, float d[3]) {
  const float phi = (u - 0.5f) * 2.f * kPi, theta = v * kPi;
  const float s = std::sin(theta);
  d[0] = s * std::sin(phi);
  d[1] = std::cos(theta);
  d[2] = -s * std::cos(phi);
}

void sh_basis(const float n[3], float o[9]) {
  const float x = n[0], y = n[1], z = n[2];
  o[0] = 0.282095f;
  o[1] = 0.488603f * y;
  o[2] = 0.488603f * z;
  o[3] = 0.488603f * x;
  o[4] = 1.092548f * x * y;
  o[5] = 1.092548f * y * z;
  o[6] = 0.315392f * (3.f * z * z - 1.f);
  o[7] = 1.092548f * x * z;
  o[8] = 0.546274f * (x * x - y * y);
}

void eval_sh_irradiance(const EnvironmentMap& env, const float n[3], float rgb[3]) {
  float b[9];
  sh_basis(n, b);
  for (int c = 0; c < 3; ++c) {
    float a = 0;
    for (int i = 0; i < 9; ++i) a += env.sh[3 * i + c] * b[i];
    rgb[c] = a;
  }
}

std::vector<float> make_gradient_equirect(uint32_t width, const float top[3], const float horizon[3], const float ground[3], const float sun_dir[3],
                                          const float sun_radiance[3], float sun_cos) {
  const uint32_t w = width, h = std::max(width / 2, 1u);
  std::vector<float> px(size_t(w) * h * 3);
  float sd[3] = {0, 1, 0};
  if (sun_dir) {
    const float l = std::sqrt(sun_dir[0] * sun_dir[0] + sun_dir[1] * sun_dir[1] + sun_dir[2] * sun_dir[2]);
    for (int i = 0; i < 3; ++i) sd[i] = sun_dir[i] / std::max(l, 1e-6f);
  }
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      float d[3];
      equirect_to_dir((float(x) + 0.5f) / float(w), (float(y) + 0.5f) / float(h), d);
      const float t = d[1];
      for (int c = 0; c < 3; ++c) {
        float v = t >= 0 ? horizon[c] + (top[c] - horizon[c]) * std::sqrt(t) : horizon[c] + (ground[c] - horizon[c]) * std::sqrt(-t);
        if (sun_dir && sun_radiance && d[0] * sd[0] + d[1] * sd[1] + d[2] * sd[2] > sun_cos) v += sun_radiance[c];
        px[(size_t(y) * w + x) * 3 + size_t(c)] = v;
      }
    }
  return px;
}

std::shared_ptr<EnvironmentMap> make_environment_map(const float* rgb, uint32_t width, uint32_t height, const std::string& name) {
  if (!rgb || width < 4 || height < 2) throw std::runtime_error("environment map: image too small");
  const uint32_t w0 = std::min(1024u, pow2_floor(width)), h0 = std::max(w0 / 2, 1u);
  std::vector<Level> chain;
  chain.push_back(resample(rgb, width, height, w0, h0));
  for (float& v : chain[0].px) {
    if (!std::isfinite(v) || v < 0) v = 0;
    v = std::min(v, 60000.f);
  }
  while (chain.back().w > 2) chain.push_back(halve(chain.back()));

  auto env = std::make_shared<EnvironmentMap>();
  env->id = g_next_id++;
  env->name = name;

  // ---- irradiance SH from a ~64-wide level --------------------------------------------------------------------------------------------
  {
    size_t li = 0;
    while (li + 1 < chain.size() && chain[li].w > 64) ++li;
    const Level& l = chain[li];
    double sh[27] = {};
    for (uint32_t y = 0; y < l.h; ++y) {
      const float v = (float(y) + 0.5f) / float(l.h);
      const double dw = (2.0 * kPi / l.w) * (double(kPi) / l.h) * std::sin(double(v) * kPi);
      for (uint32_t x = 0; x < l.w; ++x) {
        float d[3], b[9];
        equirect_to_dir((float(x) + 0.5f) / float(l.w), v, d);
        sh_basis(d, b);
        for (int i = 0; i < 9; ++i)
          for (int c = 0; c < 3; ++c) sh[3 * i + c] += double(l.px[(size_t(y) * l.w + x) * 3 + size_t(c)]) * double(b[i]) * dw;
      }
    }
    // cosine-lobe convolution A_l / pi: 1, 2/3, 1/4
    const double conv[9] = {1.0, 2.0 / 3, 2.0 / 3, 2.0 / 3, 0.25, 0.25, 0.25, 0.25, 0.25};
    for (int i = 0; i < 9; ++i)
      for (int c = 0; c < 3; ++c) env->sh[3 * i + c] = float(sh[3 * i + c] * conv[i]);
  }

  // ---- prefiltered specular chain -----------------------------------------------------------------------------------------------------
  const uint32_t mips = uint32_t(std::min<size_t>(7, chain.size()));
  std::vector<Level> out(mips);
  out[0] = chain[0];
  const float texel_omega = 4.f * kPi / float(w0 * h0);
  constexpr uint32_t kSamples = 64;
  for (uint32_t m = 1; m < mips; ++m) {
    Level& dst = out[m];
    dst.w = std::max(w0 >> m, 1u);
    dst.h = std::max(h0 >> m, 1u);
    dst.px.resize(size_t(dst.w) * dst.h * 3);
    const float rough = float(m) / float(mips - 1), a = rough * rough, a2 = a * a;
    for (uint32_t y = 0; y < dst.h; ++y)
      for (uint32_t x = 0; x < dst.w; ++x) {
        float N[3];
        equirect_to_dir((float(x) + 0.5f) / float(dst.w), (float(y) + 0.5f) / float(dst.h), N);
        // tangent frame around N
        const float up[3] = {std::fabs(N[1]) < 0.999f ? 0.f : 1.f, std::fabs(N[1]) < 0.999f ? 1.f : 0.f, 0.f};
        float T[3] = {up[1] * N[2] - up[2] * N[1], up[2] * N[0] - up[0] * N[2], up[0] * N[1] - up[1] * N[0]};
        const float tl = std::sqrt(T[0] * T[0] + T[1] * T[1] + T[2] * T[2]);
        for (float& t : T) t /= tl;
        const float B[3] = {N[1] * T[2] - N[2] * T[1], N[2] * T[0] - N[0] * T[2], N[0] * T[1] - N[1] * T[0]};
        double acc[3] = {0, 0, 0}, wsum = 0;
        for (uint32_t k = 0; k < kSamples; ++k) {
          const float e1 = (float(k) + 0.5f) / float(kSamples), e2 = radical_inverse(k);
          const float phi = 2.f * kPi * e2;
          const float cos_t = std::sqrt((1.f - e1) / (1.f + (a2 - 1.f) * e1)), sin_t = std::sqrt(std::max(0.f, 1.f - cos_t * cos_t));
          const float hx = sin_t * std::cos(phi), hy = sin_t * std::sin(phi);
          float H[3], L[3];
          for (int i = 0; i < 3; ++i) H[i] = T[i] * hx + B[i] * hy + N[i] * cos_t;
          const float nh = cos_t;
          for (int i = 0; i < 3; ++i) L[i] = 2.f * nh * H[i] - N[i];  // V = N
          const float nl = L[0] * N[0] + L[1] * N[1] + L[2] * N[2];
          if (nl <= 0) continue;
          const float dd = nh * nh * (a2 - 1.f) + 1.f;
          const float D = a2 / (kPi * dd * dd);
          const float pdf = D / 4.f;  // D * nh / (4 vh), with V = N so nh == vh
          const float omega_s = 1.f / (float(kSamples) * pdf + 1e-6f);
          const float lod = std::max(0.f, 0.5f * std::log2(omega_s / texel_omega) + 1.f);
          float c[3];
          sample_chain(chain, L, lod, c);
          for (int i = 0; i < 3; ++i) acc[i] += double(c[i]) * nl;
          wsum += nl;
        }
        for (int i = 0; i < 3; ++i) dst.px[(size_t(y) * dst.w + x) * 3 + size_t(i)] = float(wsum > 0 ? acc[i] / wsum : 0.0);
      }
  }

  env->texture.width = w0;
  env->texture.height = h0;
  env->texture.srgb = false;
  env->texture.half_float = true;
  for (const Level& l : out) {
    std::vector<uint8_t> bytes(size_t(l.w) * l.h * 8);
    auto* hp = reinterpret_cast<uint16_t*>(bytes.data());
    for (size_t i = 0; i < size_t(l.w) * l.h; ++i) {
      for (int c = 0; c < 3; ++c) hp[i * 4 + size_t(c)] = float_to_half(l.px[i * 3 + size_t(c)]);
      hp[i * 4 + 3] = float_to_half(1.f);
    }
    env->texture.mips.push_back(std::move(bytes));
  }
  return env;
}

}  // namespace ignis
