// Heightfield: sampling on the triangulated surface, normals, ranges, exact ray casts (checked against brute force), noise determinism, import / export.
#include <cmath>
#include <cstdio>
#include <vector>

#include "check.h"
#include "terrain/heightfield.h"
using namespace ignis::terrain;

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

// Brute force: every triangle of the grid, nearest hit.
static bool brute(const Heightfield& hf, const float o[3], const float d[3], float maxd, float* t_out) {
  float best = 1e30f;
  bool any = false;
  for (uint32_t j = 0; j + 1 < hf.height(); ++j)
    for (uint32_t i = 0; i + 1 < hf.width(); ++i) {
      const float c = hf.cell();
      const float p00[3] = {i * c, hf.at(i, j), j * c}, p10[3] = {(i + 1) * c, hf.at(i + 1, j), j * c};
      const float p01[3] = {i * c, hf.at(i, j + 1), (j + 1) * c}, p11[3] = {(i + 1) * c, hf.at(i + 1, j + 1), (j + 1) * c};
      const float* tris[2][3] = {{p00, p01, p11}, {p00, p11, p10}};
      for (auto& tr : tris) {
        const float e1[3] = {tr[1][0] - tr[0][0], tr[1][1] - tr[0][1], tr[1][2] - tr[0][2]};
        const float e2[3] = {tr[2][0] - tr[0][0], tr[2][1] - tr[0][1], tr[2][2] - tr[0][2]};
        const float p[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
        const float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
        if (std::fabs(det) < 1e-12f) continue;
        const float s[3] = {o[0] - tr[0][0], o[1] - tr[0][1], o[2] - tr[0][2]};
        const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) / det;
        const float q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
        const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) / det;
        if (u < 0 || v < 0 || u + v > 1) continue;
        const float t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) / det;
        if (t >= 0 && t <= maxd && t < best) { best = t; any = true; }
      }
    }
  *t_out = best;
  return any;
}

int main() {
  // ---- a flat grid and a tilted plane ----
  {
    Heightfield flat(5, 4, 2.f, 3.f);
    CHECK(flat.valid() && flat.width() == 5 && flat.height() == 4);
    CHECK(near(flat.extent_x(), 8.f) && near(flat.extent_z(), 6.f));
    CHECK(near(flat.height_at(3.3f, 1.7f), 3.f) && near(flat.height_at(-5, 99), 3.f));
    float n[3];
    flat.normal_at(1, 1, n);
    CHECK(near(n[0], 0) && near(n[1], 1) && near(n[2], 0));
    Heightfield bad;
    CHECK(!bad.valid() && bad.height_at(1, 1) == 0.f);
    CHECK(!Heightfield(1, 5, 1.f).valid() && !Heightfield(5, 5, 0.f).valid());

    Heightfield ramp(9, 9, 1.f);  // h = 0.5 x + 0.25 z
    for (uint32_t j = 0; j < 9; ++j)
      for (uint32_t i = 0; i < 9; ++i) ramp.set(i, j, 0.5f * i + 0.25f * j);
    for (float x : {0.f, 0.3f, 2.5f, 7.9f})
      for (float z : {0.f, 1.1f, 4.4f, 8.f}) CHECK(near(ramp.height_at(x, z), 0.5f * x + 0.25f * z));
    ramp.normal_at(3.2f, 4.5f, n);
    const float l = std::sqrt(0.25f + 1.f + 0.0625f);
    CHECK(near(n[0], -0.5f / l) && near(n[1], 1.f / l) && near(n[2], -0.25f / l));
    ramp.vertex_normal(4, 4, n);
    CHECK(near(n[0], -0.5f / l) && near(n[1], 1.f / l) && near(n[2], -0.25f / l));
    ramp.vertex_normal(0, 0, n);  // edges use one-sided differences, still the plane's normal
    CHECK(near(n[0], -0.5f / l) && near(n[2], -0.25f / l));
    float lo, hi;
    ramp.range(2, 2, 4, 3, &lo, &hi);
    CHECK(near(lo, 1.f + 0.5f) && near(hi, 2.f + 0.75f));
  }

  // ---- height_at is the triangulated surface: it follows the (i,j)-(i+1,j+1) diagonal ----
  {
    Heightfield h(2, 2, 1.f);
    h.set(0, 0, 0); h.set(1, 0, 1); h.set(0, 1, 2); h.set(1, 1, 4);
    CHECK(near(h.height_at(0.5f, 0.5f), 2.f));        // on the diagonal: mean of the diagonal's ends
    CHECK(near(h.height_at(0.25f, 0.75f), 0.f + 0.25f * (4 - 2) + 0.75f * (2 - 0)));  // triangle (00,01,11)
    CHECK(near(h.height_at(0.75f, 0.25f), 0.75f * (1 - 0) + 0.25f * (4 - 1)));        // triangle (00,11,10)
  }

  // ---- rays on a bumpy grid agree with brute force ----
  {
    NoiseParams np;
    np.seed = 7; np.frequency = 0.08f; np.amplitude = 6.f; np.octaves = 4;
    Heightfield hf = make_noise_heightfield(33, 29, 1.5f, np);
    uint32_t state = 12345u;
    auto rnd = [&state]() { state = state * 1664525u + 1013904223u; return float(state >> 8) / float(1u << 24); };
    int hits = 0, misses = 0;
    for (int k = 0; k < 600; ++k) {
      const float o[3] = {rnd() * 60.f - 6.f, rnd() * 24.f - 8.f, rnd() * 54.f - 6.f};
      float d[3] = {rnd() * 2 - 1, rnd() * 2 - 1, rnd() * 2 - 1};
      const float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
      if (l < 0.05f) continue;
      for (float& c : d) c /= l;
      const float maxd = 10.f + rnd() * 90.f;
      float tb;
      HeightHit h;
      const bool a = hf.raycast(o, d, maxd, &h), b = brute(hf, o, d, maxd, &tb);
      if (a != b) {
        // only a grazing / edge case may disagree: the hit must then sit within a hair of the limit
        CHECK(a ? std::fabs(h.t - maxd) < 0.01f : std::fabs(tb - maxd) < 0.01f);
        continue;
      }
      if (a) {
        CHECK(near(h.t, tb, 1e-3f));
        CHECK(near(hf.height_at(h.point[0], h.point[2]), h.point[1], 2e-3f));
        CHECK(h.normal[1] > 0.f);
        ++hits;
      } else ++misses;
    }
    CHECK(hits > 100 && misses > 50);
  }

  // ---- specific rays ----
  {
    Heightfield hf(11, 11, 1.f, 2.f);
    HeightHit h;
    const float down[3] = {0, -1, 0};
    const float up[3] = {0, 1, 0};
    float o[3] = {5.5f, 10.f, 3.2f};
    CHECK(hf.raycast(o, down, 100.f, &h) && near(h.t, 8.f) && near(h.point[1], 2.f) && near(h.normal[1], 1.f));
    CHECK(!hf.raycast(o, down, 5.f, &h));            // too short
    CHECK(!hf.raycast(o, up, 100.f, &h));            // pointing away
    o[0] = -3.f;
    CHECK(!hf.raycast(o, down, 100.f, &h));          // outside the footprint
    const float o2[3] = {5.f, -4.f, 5.f};
    CHECK(hf.raycast(o2, up, 100.f, &h) && near(h.t, 6.f));  // from below: two-sided
    const float side[3] = {1, 0, 0};
    const float o3[3] = {-2.f, 2.5f, 5.f};
    CHECK(!hf.raycast(o3, side, 100.f, &h));         // skims above the plateau
    const float o4[3] = {-2.f, 1.5f, 5.f};
    CHECK(!hf.raycast(o4, side, 100.f, &h));         // runs under the plateau without crossing it
    const float o5[3] = {-0.2f, 1.5f, 5.f}, up_slant[3] = {1, 0.5f, 0};
    CHECK(hf.raycast(o5, up_slant, 100.f, &h) && near(h.point[1], 2.f) && near(h.point[0], 0.8f));  // rises through it
  }

  // ---- noise ----
  {
    NoiseParams p;
    p.seed = 3;
    CHECK(gradient_noise(1.25f, 3.5f, 3) == gradient_noise(1.25f, 3.5f, 3));
    CHECK(gradient_noise(0.f, 0.f, 3) == 0.f && gradient_noise(5.f, -2.f, 9) == 0.f);  // lattice points are zero
    CHECK(gradient_noise(0.37f, 0.61f, 1) != gradient_noise(0.37f, 0.61f, 2));
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < 4000; ++i) {
      const float v = fbm(i * 13.7f, i * 7.1f, p) ;
      lo = std::fmin(lo, v); hi = std::fmax(hi, v);
    }
    CHECK(lo >= -1.f && hi <= 1.f && hi - lo > 0.5f);
    Heightfield a = make_noise_heightfield(40, 40, 2.f, p), b = make_noise_heightfield(40, 40, 2.f, p);
    CHECK(a.heights == b.heights);
    p.seed = 4;
    CHECK(make_noise_heightfield(40, 40, 2.f, p).heights != a.heights);
    p.ridged = true;
    Heightfield r = make_noise_heightfield(40, 40, 2.f, p);
    CHECK(r.heights != a.heights);
    // heights stay within offset +- amplitude
    p.offset = 100.f; p.amplitude = 10.f; p.ridged = false;
    Heightfield o = make_noise_heightfield(40, 40, 2.f, p);
    for (float v : o.heights) CHECK(v >= 90.f && v <= 110.f);
  }

  // ---- import / export ----
  {
    const uint16_t s16[6] = {0, 65535, 32768, 16384, 49152, 65535};
    Heightfield h = from_u16(s16, 3, 2, 1.f, 100.f, -10.f);
    CHECK(near(h.at(0, 0), -10.f) && near(h.at(1, 0), 90.f) && near(h.at(2, 1), 90.f, 1e-3f) && near(h.at(0, 1), 15.f, 0.01f));
    const uint8_t s8[4] = {0, 255, 51, 102};
    Heightfield g = from_u8(s8, 2, 2, 1.f, 10.f);
    CHECK(near(g.at(1, 0), 10.f) && near(g.at(0, 1), 2.f) && near(g.at(1, 1), 4.f));

    NoiseParams p;
    Heightfield src = make_noise_heightfield(17, 13, 1.f, p);
    float lo = 0, hi = 0;
    std::vector<uint8_t> raw = to_r16_bytes(src, &lo, &hi);
    CHECK(raw.size() == 17 * 13 * 2 && lo < hi);
    Heightfield back = from_r16_bytes(raw.data(), raw.size(), 17, 13, 1.f, hi - lo, lo);
    CHECK(back.valid());
    const float step = (hi - lo) / 65535.f;
    for (size_t k = 0; k < src.heights.size(); ++k) CHECK(std::fabs(src.heights[k] - back.heights[k]) <= step);
    CHECK(!from_r16_bytes(raw.data(), raw.size() - 1, 17, 13, 1.f, 1.f).valid());   // wrong size
    CHECK(!from_r16_bytes(raw.data(), raw.size(), 1, 13 * 17 * 2 / 2, 1.f, 1.f).valid());
    // a fixed range clips
    float flo = 0, fhi = 5;
    auto q = to_u16(src, &flo, &fhi);
    CHECK(flo == 0 && fhi == 5 && q.size() == src.heights.size());
    // constant grids do not divide by zero
    Heightfield c(3, 3, 1.f, 7.f);
    float clo = 0, chi = 0;
    auto cq = to_u16(c, &clo, &chi);
    CHECK(chi > clo && cq[0] == 0);
  }

  std::printf("terrain: ok\n");
  return 0;
}
