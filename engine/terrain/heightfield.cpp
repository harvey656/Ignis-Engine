#include "terrain/heightfield.h"

#include "terrain/height_tiles.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace ignis::terrain {

namespace {
constexpr float kInf = std::numeric_limits<float>::infinity();

void normalize3(float v[3]) {
  const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (l > 1e-20f) { v[0] /= l; v[1] /= l; v[2] /= l; }
}
void cross3(const float a[3], const float b[3], float o[3]) {
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}
float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// Two-sided ray / triangle test (Moller-Trumbore). On a hit returns the distance along d.
bool ray_triangle(const float o[3], const float d[3], const float a[3], const float b[3], const float c[3], float* t_out) {
  const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
  const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
  float p[3];
  cross3(d, e2, p);
  const float det = dot3(e1, p);
  if (std::fabs(det) < 1e-12f) return false;
  const float inv = 1.f / det;
  const float s[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
  const float u = dot3(s, p) * inv;
  if (u < -1e-6f || u > 1.f + 1e-6f) return false;
  float q[3];
  cross3(s, e1, q);
  const float v = dot3(d, q) * inv;
  if (v < -1e-6f || u + v > 1.f + 1e-6f) return false;
  *t_out = dot3(e2, q) * inv;
  return true;
}
}  // namespace

Heightfield::Heightfield(uint32_t width, uint32_t height, float cell, float fill)
    : heights(size_t(width) * height, fill), width_(width), height_(height), cell_(cell) {}

void Heightfield::attach_pager(std::shared_ptr<HeightPager> pager) {
  pager_ = std::move(pager);
  heights.clear();
  heights.shrink_to_fit();
  if (pager_) {
    width_ = pager_->info().width;
    height_ = pager_->info().height;
    cell_ = pager_->info().cell;
  }
  ++revision;
}

float Heightfield::at(uint32_t i, uint32_t j) const {
  if (!valid()) return 0.f;
  i = std::min(i, width_ - 1);
  j = std::min(j, height_ - 1);
  if (pager_) return pager_->sample(i, j);
  return heights[size_t(j) * width_ + i];
}

void Heightfield::set(uint32_t i, uint32_t j, float h) {
  if (pager_) return;
  if (i < width_ && j < height_ && valid()) heights[size_t(j) * width_ + i] = h;
}

float Heightfield::height_at(float x, float z) const {
  if (!valid()) return 0.f;
  x = std::clamp(x, 0.f, extent_x());
  z = std::clamp(z, 0.f, extent_z());
  const float gx = x / cell_, gz = z / cell_;
  const uint32_t i = std::min(uint32_t(gx), width_ - 2), j = std::min(uint32_t(gz), height_ - 2);
  const float fx = gx - float(i), fz = gz - float(j);
  const float h00 = at(i, j), h10 = at(i + 1, j), h01 = at(i, j + 1), h11 = at(i + 1, j + 1);
  if (fz >= fx) return h00 + fx * (h11 - h01) + fz * (h01 - h00);  // triangle (i,j) (i,j+1) (i+1,j+1)
  return h00 + fx * (h10 - h00) + fz * (h11 - h10);                 // triangle (i,j) (i+1,j+1) (i+1,j)
}

void Heightfield::normal_at(float x, float z, float out[3]) const {
  out[0] = 0; out[1] = 1; out[2] = 0;
  if (!valid()) return;
  x = std::clamp(x, 0.f, extent_x());
  z = std::clamp(z, 0.f, extent_z());
  const float gx = x / cell_, gz = z / cell_;
  const uint32_t i = std::min(uint32_t(gx), width_ - 2), j = std::min(uint32_t(gz), height_ - 2);
  const float fx = gx - float(i), fz = gz - float(j);
  const float h00 = at(i, j), h10 = at(i + 1, j), h01 = at(i, j + 1), h11 = at(i + 1, j + 1);
  // The surface is h = h00 + sx * x + sz * z on each triangle (slopes per metre); its normal is (-sx, 1, -sz).
  float sx, sz;
  if (fz >= fx) { sx = (h11 - h01) / cell_; sz = (h01 - h00) / cell_; }
  else { sx = (h10 - h00) / cell_; sz = (h11 - h10) / cell_; }
  out[0] = -sx; out[1] = 1.f; out[2] = -sz;
  normalize3(out);
}

void Heightfield::vertex_normal(uint32_t i, uint32_t j, float out[3]) const {
  out[0] = 0; out[1] = 1; out[2] = 0;
  if (!valid()) return;
  i = std::min(i, width_ - 1);
  j = std::min(j, height_ - 1);
  const uint32_t i0 = i > 0 ? i - 1 : 0, i1 = std::min(i + 1, width_ - 1);
  const uint32_t j0 = j > 0 ? j - 1 : 0, j1 = std::min(j + 1, height_ - 1);
  const float sx = (at(i1, j) - at(i0, j)) / (float(i1 - i0) * cell_);
  const float sz = (at(i, j1) - at(i, j0)) / (float(j1 - j0) * cell_);
  out[0] = -sx; out[1] = 1.f; out[2] = -sz;
  normalize3(out);
}

void Heightfield::range(uint32_t i0, uint32_t j0, uint32_t i1, uint32_t j1, float* lo, float* hi) const {
  float mn = kInf, mx = -kInf;
  if (valid()) {
    i1 = std::min(i1, width_ - 1);
    j1 = std::min(j1, height_ - 1);
    for (uint32_t j = j0; j <= j1; ++j)
      for (uint32_t i = i0; i <= i1; ++i) {
        const float h = at(i, j);
        mn = std::min(mn, h);
        mx = std::max(mx, h);
      }
  }
  if (mn > mx) mn = mx = 0.f;
  if (lo) *lo = mn;
  if (hi) *hi = mx;
}

bool Heightfield::raycast(const float o[3], const float dir[3], float max_distance, HeightHit* hit) const {
  if (!valid() || !(max_distance > 0.f)) return false;
  float d[3] = {dir[0], dir[1], dir[2]};
  const float len = std::sqrt(dot3(d, d));
  if (len < 1e-20f) return false;
  d[0] /= len; d[1] /= len; d[2] /= len;

  // Clip the ray to the grid's footprint.
  float t0 = 0.f, t1 = max_distance;
  const float ext[2] = {extent_x(), extent_z()};
  const float oo[2] = {o[0], o[2]}, dd[2] = {d[0], d[2]};
  for (int a = 0; a < 2; ++a) {
    if (std::fabs(dd[a]) < 1e-12f) {
      if (oo[a] < 0.f || oo[a] > ext[a]) return false;
    } else {
      float ta = (0.f - oo[a]) / dd[a], tb = (ext[a] - oo[a]) / dd[a];
      if (ta > tb) std::swap(ta, tb);
      t0 = std::max(t0, ta);
      t1 = std::min(t1, tb);
    }
  }
  if (t0 > t1) return false;

  const float px = o[0] + d[0] * t0, pz = o[2] + d[2] * t0;
  int ix = std::clamp(int(std::floor(px / cell_)), 0, int(width_) - 2);
  int iz = std::clamp(int(std::floor(pz / cell_)), 0, int(height_) - 2);
  const int stepx = d[0] > 0 ? 1 : -1, stepz = d[2] > 0 ? 1 : -1;
  float tnx = kInf, tnz = kInf, dtx = kInf, dtz = kInf;
  if (std::fabs(d[0]) > 1e-12f) {
    tnx = ((d[0] > 0 ? float(ix + 1) : float(ix)) * cell_ - o[0]) / d[0];
    dtx = cell_ / std::fabs(d[0]);
  }
  if (std::fabs(d[2]) > 1e-12f) {
    tnz = ((d[2] > 0 ? float(iz + 1) : float(iz)) * cell_ - o[2]) / d[2];
    dtz = cell_ / std::fabs(d[2]);
  }

  float tin = t0;
  const float eps = 1e-4f;
  while (true) {
    const float tout = std::min({tnx, tnz, t1});
    const float h00 = at(ix, iz), h10 = at(ix + 1, iz), h01 = at(ix, iz + 1), h11 = at(ix + 1, iz + 1);
    const float cmin = std::min({h00, h10, h01, h11}), cmax = std::max({h00, h10, h01, h11});
    const float ya = o[1] + d[1] * tin, yb = o[1] + d[1] * tout;
    if (!(std::max(ya, yb) < cmin - eps || std::min(ya, yb) > cmax + eps)) {
      const float x0 = float(ix) * cell_, x1 = x0 + cell_, z0 = float(iz) * cell_, z1 = z0 + cell_;
      const float p00[3] = {x0, h00, z0}, p10[3] = {x1, h10, z0}, p01[3] = {x0, h01, z1}, p11[3] = {x1, h11, z1};
      float best = kInf;
      const float* tri[2][3] = {{p00, p01, p11}, {p00, p11, p10}};
      int best_tri = -1;
      for (int k = 0; k < 2; ++k) {
        float t;
        if (ray_triangle(o, d, tri[k][0], tri[k][1], tri[k][2], &t) && t >= 0.f && t <= max_distance && t < best) { best = t; best_tri = k; }
      }
      if (best_tri >= 0 && best <= tout + eps) {
        if (hit) {
          hit->t = best;
          for (int a = 0; a < 3; ++a) hit->point[a] = o[a] + d[a] * best;
          float e1[3], e2[3];
          for (int a = 0; a < 3; ++a) { e1[a] = tri[best_tri][1][a] - tri[best_tri][0][a]; e2[a] = tri[best_tri][2][a] - tri[best_tri][0][a]; }
          cross3(e1, e2, hit->normal);
          if (hit->normal[1] < 0) { hit->normal[0] = -hit->normal[0]; hit->normal[1] = -hit->normal[1]; hit->normal[2] = -hit->normal[2]; }
          normalize3(hit->normal);
          hit->cell_x = uint32_t(ix);
          hit->cell_z = uint32_t(iz);
        }
        return true;
      }
    }
    if (tout >= t1) break;
    if (tnx < tnz) { ix += stepx; tnx += dtx; }
    else { iz += stepz; tnz += dtz; }
    if (ix < 0 || iz < 0 || ix > int(width_) - 2 || iz > int(height_) - 2) break;
    tin = tout;
  }
  return false;
}

// ---- noise ------------------------------------------------------------------------------------------------------------------
namespace {
uint32_t hash32(uint32_t x) {  // lowbias32
  x ^= x >> 16; x *= 0x7feb352dU;
  x ^= x >> 15; x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}
float fade(float t) { return t * t * t * (t * (t * 6.f - 15.f) + 10.f); }
float grad(int ix, int iz, uint32_t seed, float dx, float dz) {
  static const float kDir[8][2] = {{1, 0}, {0.70710678f, 0.70710678f}, {0, 1}, {-0.70710678f, 0.70710678f},
                                   {-1, 0}, {-0.70710678f, -0.70710678f}, {0, -1}, {0.70710678f, -0.70710678f}};
  const uint32_t h = hash32(uint32_t(ix) * 0x9E3779B1u ^ hash32(uint32_t(iz) + 0x85EBCA77u) ^ seed * 0xC2B2AE3Du);
  const float* g = kDir[h & 7u];
  return g[0] * dx + g[1] * dz;
}
}  // namespace

float gradient_noise(float x, float z, uint32_t seed) {
  const float fx = std::floor(x), fz = std::floor(z);
  const int ix = int(fx), iz = int(fz);
  const float dx = x - fx, dz = z - fz;
  const float u = fade(dx), v = fade(dz);
  const float n00 = grad(ix, iz, seed, dx, dz), n10 = grad(ix + 1, iz, seed, dx - 1.f, dz);
  const float n01 = grad(ix, iz + 1, seed, dx, dz - 1.f), n11 = grad(ix + 1, iz + 1, seed, dx - 1.f, dz - 1.f);
  const float a = n00 + u * (n10 - n00), b = n01 + u * (n11 - n01);
  return (a + v * (b - a)) * 1.41421356f;  // unit gradients give about +-0.707
}

float fbm(float x, float z, const NoiseParams& p) {
  const uint32_t octaves = std::clamp<uint32_t>(p.octaves, 1, 12);
  float sum = 0.f, norm = 0.f, amp = 1.f, freq = p.frequency;
  for (uint32_t o = 0; o < octaves; ++o) {
    float n = gradient_noise(x * freq, z * freq, p.seed + o * 1013u);
    if (p.ridged) { const float r = 1.f - std::fabs(n); n = 2.f * r * r - 1.f; }
    sum += n * amp;
    norm += amp;
    amp *= p.gain;
    freq *= p.lacunarity;
  }
  return norm > 0.f ? std::clamp(sum / norm, -1.f, 1.f) : 0.f;
}

Heightfield make_noise_heightfield(uint32_t width, uint32_t height, float cell, const NoiseParams& p) {
  Heightfield hf(width, height, cell);
  for (uint32_t j = 0; j < height; ++j)
    for (uint32_t i = 0; i < width; ++i) hf.heights[size_t(j) * width + i] = p.offset + p.amplitude * fbm(float(i) * cell, float(j) * cell, p);
  return hf;
}

// ---- import / export --------------------------------------------------------------------------------------------------------
Heightfield from_u16(const uint16_t* s, uint32_t width, uint32_t height, float cell, float scale, float base) {
  Heightfield hf(width, height, cell);
  for (size_t k = 0; k < hf.heights.size(); ++k) hf.heights[k] = base + scale * (float(s[k]) / 65535.f);
  return hf;
}

Heightfield from_u8(const uint8_t* s, uint32_t width, uint32_t height, float cell, float scale, float base) {
  Heightfield hf(width, height, cell);
  for (size_t k = 0; k < hf.heights.size(); ++k) hf.heights[k] = base + scale * (float(s[k]) / 255.f);
  return hf;
}

std::vector<uint16_t> to_u16(const Heightfield& hf, float* lo, float* hi) {
  float a = 0, b = 0;
  if (lo && hi && *lo < *hi) { a = *lo; b = *hi; }
  else if (!hf.heights.empty()) {
    a = *std::min_element(hf.heights.begin(), hf.heights.end());
    b = *std::max_element(hf.heights.begin(), hf.heights.end());
  }
  if (!(b > a)) b = a + 1.f;
  std::vector<uint16_t> out(hf.heights.size());
  for (size_t k = 0; k < out.size(); ++k) out[k] = uint16_t(std::lround(std::clamp((hf.heights[k] - a) / (b - a), 0.f, 1.f) * 65535.f));
  if (lo) *lo = a;
  if (hi) *hi = b;
  return out;
}

Heightfield from_r16_bytes(const uint8_t* bytes, size_t size, uint32_t width, uint32_t height, float cell, float scale, float base) {
  if (width < 2 || height < 2 || size != size_t(width) * height * 2) return Heightfield();
  std::vector<uint16_t> v(size_t(width) * height);
  for (size_t k = 0; k < v.size(); ++k) v[k] = uint16_t(bytes[2 * k] | (bytes[2 * k + 1] << 8));
  return from_u16(v.data(), width, height, cell, scale, base);
}

std::vector<uint8_t> to_r16_bytes(const Heightfield& hf, float* lo, float* hi) {
  const std::vector<uint16_t> v = to_u16(hf, lo, hi);
  std::vector<uint8_t> out(v.size() * 2);
  for (size_t k = 0; k < v.size(); ++k) { out[2 * k] = uint8_t(v[k] & 0xFF); out[2 * k + 1] = uint8_t(v[k] >> 8); }
  return out;
}

}  // namespace ignis::terrain
