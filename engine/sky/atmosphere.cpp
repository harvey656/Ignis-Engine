#include "sky/atmosphere.h"

#include <algorithm>
#include <cmath>

#include "render/env_map.h"

namespace ignis::sky {
namespace {
constexpr float kPi = 3.14159265358979f;

float safe_sqrt(float x) { return std::sqrt(std::max(x, 0.f)); }
float clamp01(float x) { return std::min(std::max(x, 0.f), 1.f); }
float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// Texel centres at the borders: x in [0, 1] -> [0.5 / n, 1 - 0.5 / n].
float to_texel(float x, uint32_t n) { return 0.5f / float(n) + x * (1.f - 1.f / float(n)); }
float from_texel(float u, uint32_t n) { return (u - 0.5f / float(n)) / (1.f - 1.f / float(n)); }

void bilinear(const std::vector<float>& tex, uint32_t w, uint32_t h, float u, float v, float out[3]) {
  const float x = clamp01(u) * float(w) - 0.5f, y = clamp01(v) * float(h) - 0.5f;
  const int x0 = std::clamp(int(std::floor(x)), 0, int(w) - 1), y0 = std::clamp(int(std::floor(y)), 0, int(h) - 1);
  const int x1 = std::min(x0 + 1, int(w) - 1), y1 = std::min(y0 + 1, int(h) - 1);
  const float fx = clamp01(x - float(x0)), fy = clamp01(y - float(y0));
  for (int c = 0; c < 3; ++c) {
    const float a = tex[(size_t(y0) * w + size_t(x0)) * 3 + size_t(c)], b = tex[(size_t(y0) * w + size_t(x1)) * 3 + size_t(c)];
    const float d = tex[(size_t(y1) * w + size_t(x0)) * 3 + size_t(c)], e = tex[(size_t(y1) * w + size_t(x1)) * 3 + size_t(c)];
    out[c] = (a + (b - a) * fx) + ((d + (e - d) * fx) - (a + (b - a) * fx)) * fy;
  }
}

// Optical depth integrated along a ray, then transmittance.
void integrate_transmittance(const AtmosphereParams& a, float r, float mu, uint32_t steps, float out[3]) {
  const float d = distance_to_top(a, r, mu);
  float od[3] = {0, 0, 0};
  const float dt = d / float(steps);
  for (uint32_t i = 0; i < steps; ++i) {
    const float t = (float(i) + 0.5f) * dt;
    const float ri = safe_sqrt(r * r + t * t + 2.f * r * mu * t);
    const Medium m = medium_at(a, ri - a.bottom_radius);
    for (int c = 0; c < 3; ++c) od[c] += m.extinction[c] * dt;
  }
  for (int c = 0; c < 3; ++c) out[c] = std::exp(-od[c]);
}
}  // namespace

Medium medium_at(const AtmosphereParams& a, float h) {
  h = std::max(h, 0.f);
  Medium m{};
  const float dr = std::exp(-h / a.rayleigh_scale_height), dm = std::exp(-h / a.mie_scale_height);
  const float oz = std::max(0.f, 1.f - std::fabs(h - a.ozone_center) / std::max(a.ozone_width, 1e-3f));
  m.mie = a.mie_scattering * dm;
  for (int c = 0; c < 3; ++c) {
    m.rayleigh[c] = a.rayleigh_scattering[c] * dr;
    m.extinction[c] = m.rayleigh[c] + (a.mie_scattering + a.mie_absorption) * dm + a.ozone_absorption[c] * oz;
  }
  return m;
}

float distance_to_top(const AtmosphereParams& a, float r, float mu) {
  const float disc = r * r * (mu * mu - 1.f) + a.top_radius * a.top_radius;
  return std::max(-r * mu + safe_sqrt(disc), 0.f);
}

float distance_to_ground(const AtmosphereParams& a, float r, float mu) {
  const float disc = r * r * (mu * mu - 1.f) + a.bottom_radius * a.bottom_radius;
  if (disc < 0.f) return -1.f;
  const float t = -r * mu - std::sqrt(disc);
  return t >= 0.f ? t : -1.f;
}

float rayleigh_phase(float c) { return 3.f / (16.f * kPi) * (1.f + c * c); }

float mie_phase(float c, float g) {
  const float g2 = g * g;
  const float k = 3.f / (8.f * kPi) * (1.f - g2) / (2.f + g2);
  return k * (1.f + c * c) / std::pow(std::max(1.f + g2 - 2.f * g * c, 1e-4f), 1.5f);
}

void lut_transmittance_uv(const AtmosphereParams& a, float r, float mu, float* u, float* v) {
  const float H = safe_sqrt(a.top_radius * a.top_radius - a.bottom_radius * a.bottom_radius);
  const float rho = safe_sqrt(r * r - a.bottom_radius * a.bottom_radius);
  const float d = distance_to_top(a, r, mu);
  const float d_min = a.top_radius - r, d_max = rho + H;
  const float xm = d_max > d_min ? (d - d_min) / (d_max - d_min) : 0.f;
  *u = to_texel(clamp01(xm), AtmosphereLuts::kTransW);
  *v = to_texel(clamp01(rho / H), AtmosphereLuts::kTransH);
}

void transmittance_reference(const AtmosphereParams& a, float r, float mu, float out[3]) { integrate_transmittance(a, r, mu, 2000, out); }

void sample_transmittance(const AtmosphereLuts& l, float r, float mu, float out[3]) {
  float u, v;
  lut_transmittance_uv(l.params, r, mu, &u, &v);
  bilinear(l.transmittance, AtmosphereLuts::kTransW, AtmosphereLuts::kTransH, u, v, out);
}

void sample_multiscatter(const AtmosphereLuts& l, float r, float mu_sun, float out[3]) {
  const float u = to_texel(clamp01(mu_sun * 0.5f + 0.5f), AtmosphereLuts::kMsSize);
  const float v = to_texel(clamp01((r - l.params.bottom_radius) / (l.params.top_radius - l.params.bottom_radius)), AtmosphereLuts::kMsSize);
  bilinear(l.multiscatter, AtmosphereLuts::kMsSize, AtmosphereLuts::kMsSize, u, v, out);
}

void build_luts(const AtmosphereParams& a, AtmosphereLuts* out) {
  out->params = a;
  const float H = safe_sqrt(a.top_radius * a.top_radius - a.bottom_radius * a.bottom_radius);
  // ---- transmittance
  out->transmittance.assign(size_t(AtmosphereLuts::kTransW) * AtmosphereLuts::kTransH * 3, 0.f);
  for (uint32_t y = 0; y < AtmosphereLuts::kTransH; ++y) {
    const float xr = from_texel((float(y) + 0.5f) / float(AtmosphereLuts::kTransH), AtmosphereLuts::kTransH);
    const float rho = H * clamp01(xr);
    const float r = safe_sqrt(rho * rho + a.bottom_radius * a.bottom_radius);
    for (uint32_t x = 0; x < AtmosphereLuts::kTransW; ++x) {
      const float xm = clamp01(from_texel((float(x) + 0.5f) / float(AtmosphereLuts::kTransW), AtmosphereLuts::kTransW));
      const float d_min = a.top_radius - r, d_max = rho + H;
      const float d = d_min + xm * (d_max - d_min);
      const float mu = d == 0.f ? 1.f : std::clamp((H * H - rho * rho - d * d) / (2.f * r * d), -1.f, 1.f);
      integrate_transmittance(a, r, mu, 40, &out->transmittance[(size_t(y) * AtmosphereLuts::kTransW + x) * 3]);
    }
  }
  // ---- multiple scattering (Hillaire 2020, section 5.5): second order from 64 directions, then the geometric series 1 / (1 - f_ms)
  const uint32_t N = AtmosphereLuts::kMsSize;
  out->multiscatter.assign(size_t(N) * N * 3, 0.f);
  constexpr uint32_t kDirs = 8;   // 8 x 8 directions over the sphere
  constexpr uint32_t kSteps = 20;
  const float iso = 1.f / (4.f * kPi);
  for (uint32_t y = 0; y < N; ++y) {
    const float h = clamp01(from_texel((float(y) + 0.5f) / float(N), N)) * (a.top_radius - a.bottom_radius);
    const float r = a.bottom_radius + std::max(h, 0.01f);
    for (uint32_t x = 0; x < N; ++x) {
      const float mu_s = clamp01(from_texel((float(x) + 0.5f) / float(N), N)) * 2.f - 1.f;
      const float sun[3] = {safe_sqrt(1.f - mu_s * mu_s), mu_s, 0.f};
      float L2[3] = {0, 0, 0}, fms[3] = {0, 0, 0};
      for (uint32_t i = 0; i < kDirs; ++i)
        for (uint32_t j = 0; j < kDirs; ++j) {
          // stratified over the sphere: uniform in cos theta and phi
          const float ct = 1.f - 2.f * (float(i) + 0.5f) / float(kDirs), st = safe_sqrt(1.f - ct * ct);
          const float ph = 2.f * kPi * (float(j) + 0.5f) / float(kDirs);
          const float dir[3] = {st * std::cos(ph), ct, st * std::sin(ph)};
          const float mu = ct;
          const float tg = distance_to_ground(a, r, mu);
          const float tmax = tg >= 0.f ? tg : distance_to_top(a, r, mu);
          const float dt = tmax / float(kSteps);
          float T[3] = {1, 1, 1}, L[3] = {0, 0, 0}, F[3] = {0, 0, 0};
          for (uint32_t s = 0; s < kSteps; ++s) {
            const float t = (float(s) + 0.5f) * dt;
            const float px = dir[0] * t, py = r + dir[1] * t, pz = dir[2] * t;
            const float ri = std::sqrt(px * px + py * py + pz * pz);
            const Medium m = medium_at(a, ri - a.bottom_radius);
            const float up[3] = {px / ri, py / ri, pz / ri};
            const float mu_l = dot3(up, sun);
            float ts[3] = {0, 0, 0};
            if (distance_to_ground(a, ri, mu_l) < 0.f) sample_transmittance(*out, ri, mu_l, ts);
            for (int c = 0; c < 3; ++c) {
              const float sc = m.rayleigh[c] + m.mie;
              const float ext = std::max(m.extinction[c], 1e-7f);
              const float step_t = std::exp(-ext * dt);
              const float integ = (1.f - step_t) / ext;   // analytic integral of the step
              L[c] += T[c] * sc * iso * ts[c] * integ;
              F[c] += T[c] * sc * integ;
              T[c] *= step_t;
            }
          }
          if (tg >= 0.f) {   // the lit ground bounces
            const float gp[3] = {dir[0] * tg, r + dir[1] * tg, dir[2] * tg};
            const float gl = std::sqrt(gp[0] * gp[0] + gp[1] * gp[1] + gp[2] * gp[2]);
            const float n[3] = {gp[0] / gl, gp[1] / gl, gp[2] / gl};
            const float ndl = std::max(dot3(n, sun), 0.f);
            float ts[3];
            sample_transmittance(*out, a.bottom_radius + 0.001f, dot3(n, sun), ts);
            for (int c = 0; c < 3; ++c) L[c] += T[c] * ts[c] * ndl * a.ground_albedo[c] / kPi;
          }
          for (int c = 0; c < 3; ++c) { L2[c] += L[c]; fms[c] += F[c] * iso; }
        }
      const float inv = 4.f * kPi / float(kDirs * kDirs);   // sphere integral -> times the isotropic phase below
      for (int c = 0; c < 3; ++c) {
        const float l2 = L2[c] * inv * iso;           // the second order, integrated with the isotropic phase
        const float f = std::min(fms[c] * inv, 0.99f);
        out->multiscatter[(size_t(y) * N + x) * 3 + size_t(c)] = l2 / (1.f - f);
      }
    }
  }
}

void light_at(const AtmosphereLuts& l, float height_km, const SkyLight& light, float out[3]) {
  const float r = l.params.bottom_radius + std::max(height_km, 0.001f);
  const float mu = light.dir[1];
  if (distance_to_ground(l.params, r, mu) >= 0.f) { out[0] = out[1] = out[2] = 0.f; return; }
  float t[3];
  sample_transmittance(l, r, mu, t);
  for (int c = 0; c < 3; ++c) out[c] = light.illuminance[c] * t[c];
}

void inscatter_point(const AtmosphereLuts& l, const float p[3], const float view[3], const SkyLight* lights, uint32_t light_count, float S[3], float ext[3]) {
  const AtmosphereParams& a = l.params;
  const float ri = std::max(std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]), 1e-3f);
  const Medium m = medium_at(a, ri - a.bottom_radius);
  const float up[3] = {p[0] / ri, p[1] / ri, p[2] / ri};
  S[0] = S[1] = S[2] = 0.f;
  for (uint32_t k = 0; k < light_count; ++k) {
    const float c = dot3(view, lights[k].dir);
    const float pr = rayleigh_phase(c), pm = mie_phase(c, a.mie_g);
    const float mu_l = dot3(up, lights[k].dir);
    float ts[3] = {0, 0, 0}, ms[3];
    if (distance_to_ground(a, ri, mu_l) < 0.f) sample_transmittance(l, ri, mu_l, ts);
    sample_multiscatter(l, ri, mu_l, ms);
    for (int ch = 0; ch < 3; ++ch)
      S[ch] += lights[k].illuminance[ch] * ((m.rayleigh[ch] * pr + m.mie * pm) * ts[ch] + (m.rayleigh[ch] + m.mie) * ms[ch]);
  }
  for (int ch = 0; ch < 3; ++ch) ext[ch] = std::max(m.extinction[ch], 1e-7f);
}

void sky_radiance(const AtmosphereLuts& l, float height_km, const float view[3], const SkyLight* lights, uint32_t light_count, float max_km,
                  bool include_ground, float out[3], float transmittance[3], uint32_t steps) {
  const AtmosphereParams& a = l.params;
  const float r = a.bottom_radius + std::max(height_km, 0.001f);
  const float mu = view[1];
  const float tg = distance_to_ground(a, r, mu);
  const float ttop = distance_to_top(a, r, mu);
  const bool hits_ground = tg >= 0.f && tg <= max_km;
  const float tmax = std::min(tg >= 0.f ? tg : ttop, max_km);
  float L[3] = {0, 0, 0}, T[3] = {1, 1, 1};
  steps = std::max(steps, 1u);
  float t_prev = 0.f;
  for (uint32_t s = 0; s < steps; ++s) {
    // quadratic spacing: short steps near the eye, where the air is densest
    const float f1 = (float(s) + 1.f) / float(steps);
    const float t1 = tmax * f1 * f1;
    const float dt = t1 - t_prev;
    const float t = 0.5f * (t_prev + t1);
    t_prev = t1;
    const float p[3] = {view[0] * t, r + view[1] * t, view[2] * t};
    float S[3], ext[3];
    inscatter_point(l, p, view, lights, light_count, S, ext);
    for (int c = 0; c < 3; ++c) {
      const float st = std::exp(-ext[c] * dt);
      L[c] += T[c] * S[c] * (1.f - st) / ext[c];
      T[c] *= st;
    }
  }
  if (hits_ground && include_ground) {
    const float gp[3] = {view[0] * tg, r + view[1] * tg, view[2] * tg};
    const float gl = std::sqrt(gp[0] * gp[0] + gp[1] * gp[1] + gp[2] * gp[2]);
    const float n[3] = {gp[0] / gl, gp[1] / gl, gp[2] / gl};
    for (uint32_t k = 0; k < light_count && k < 4; ++k) {
      const float ndl = std::max(dot3(n, lights[k].dir), 0.f);
      float ts[3];
      sample_transmittance(l, a.bottom_radius + 0.001f, dot3(n, lights[k].dir), ts);
      for (int c = 0; c < 3; ++c) L[c] += T[c] * lights[k].illuminance[c] * ts[c] * ndl * a.ground_albedo[c] / kPi;
    }
  }
  for (int c = 0; c < 3; ++c) out[c] = L[c];
  if (transmittance)
    for (int c = 0; c < 3; ++c) transmittance[c] = T[c];
}

void sky_ambient_sh(const AtmosphereLuts& l, float height_km, const SkyLight* lights, uint32_t light_count, float out_sh[27], uint32_t res) {
  res = std::max(res, 4u);
  const uint32_t rows = res, cols = res * 2;
  double sh[27] = {};
  // the upper hemisphere first: its irradiance on the ground lights the ground below the horizon
  std::vector<float> rad(size_t(rows) * cols * 3);
  double sky_irr[3] = {0, 0, 0};
  for (uint32_t y = 0; y < rows; ++y) {
    const float theta = (float(y) + 0.5f) / float(rows) * kPi;
    for (uint32_t x = 0; x < cols; ++x) {
      const float phi = (float(x) + 0.5f) / float(cols) * 2.f * kPi;
      const float d[3] = {std::sin(theta) * std::sin(phi), std::cos(theta), -std::sin(theta) * std::cos(phi)};
      float* L = &rad[(size_t(y) * cols + x) * 3];
      if (d[1] >= 0.f) {
        sky_radiance(l, height_km, d, lights, light_count, 1e9f, false, L, nullptr, 16);
        const double dw = (2.0 * kPi / cols) * (double(kPi) / rows) * std::sin(theta);
        for (int c = 0; c < 3; ++c) sky_irr[c] += double(L[c]) * d[1] * dw;
      }
    }
  }
  float sun_ground[3] = {0, 0, 0};
  for (uint32_t k = 0; k < light_count; ++k) {
    float lg[3];
    light_at(l, height_km, lights[k], lg);
    for (int c = 0; c < 3; ++c) sun_ground[c] += lg[c] * std::max(lights[k].dir[1], 0.f);
  }
  for (uint32_t y = 0; y < rows; ++y) {
    const float theta = (float(y) + 0.5f) / float(rows) * kPi;
    const double dw = (2.0 * kPi / cols) * (double(kPi) / rows) * std::sin(theta);
    for (uint32_t x = 0; x < cols; ++x) {
      const float phi = (float(x) + 0.5f) / float(cols) * 2.f * kPi;
      const float d[3] = {std::sin(theta) * std::sin(phi), std::cos(theta), -std::sin(theta) * std::cos(phi)};
      float* L = &rad[(size_t(y) * cols + x) * 3];
      if (d[1] < 0.f)   // a lit Lambertian ground
        for (int c = 0; c < 3; ++c) L[c] = float(l.params.ground_albedo[c] / kPi * (sun_ground[c] + sky_irr[c]));
      float b[9];
      sh_basis(d, b);
      for (int i = 0; i < 9; ++i)
        for (int c = 0; c < 3; ++c) sh[3 * i + c] += double(L[c]) * double(b[i]) * dw;
    }
  }
  const double conv[9] = {1.0, 2.0 / 3, 2.0 / 3, 2.0 / 3, 0.25, 0.25, 0.25, 0.25, 0.25};
  for (int i = 0; i < 9; ++i)
    for (int c = 0; c < 3; ++c) out_sh[3 * i + c] = float(sh[3 * i + c] * conv[i]);
}

}  // namespace ignis::sky
