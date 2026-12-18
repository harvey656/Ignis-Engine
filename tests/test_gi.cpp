// Lumina GI core (engine/gi/gi.h): the ray tracer, octahedral maps, probe updates, sampling with visibility, multiple bounces.
#include <cmath>
#include <cstdio>
#include <vector>

#include "check.h"
#include "core/jobs.h"
#include "gi/gi.h"

using namespace ignis;
using namespace ignis::gi;

namespace {
bool near(float a, float b, float tol) { return std::abs(a - b) <= tol; }

// A quad with its front towards `facing`.
void quad(TraceScene& s, V3 a, V3 b, V3 c, V3 d, V3 facing, uint32_t mat) {
  if (dot(cross(b - a, c - a), facing) < 0) std::swap(b, d);
  s.add_triangle(a, b, c, mat);
  s.add_triangle(a, c, d, mat);
}
// An axis-aligned box, faces pointing out (or in, for a room); `skip` leaves out faces (bit per face: -x +x -y +y -z +z).
void box(TraceScene& s, V3 lo, V3 hi, uint32_t mat, bool inward, uint32_t skip = 0, const uint32_t* face_mats = nullptr) {
  const float in = inward ? -1.f : 1.f;
  auto m = [&](int f) { return face_mats ? face_mats[f] : mat; };
  if (!(skip & 1)) quad(s, {lo.x, lo.y, lo.z}, {lo.x, hi.y, lo.z}, {lo.x, hi.y, hi.z}, {lo.x, lo.y, hi.z}, V3{-1, 0, 0} * in, m(0));
  if (!(skip & 2)) quad(s, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {hi.x, lo.y, hi.z}, V3{1, 0, 0} * in, m(1));
  if (!(skip & 4)) quad(s, {lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z}, V3{0, -1, 0} * in, m(2));
  if (!(skip & 8)) quad(s, {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}, V3{0, 1, 0} * in, m(3));
  if (!(skip & 16)) quad(s, {lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, hi.y, lo.z}, {lo.x, hi.y, lo.z}, V3{0, 0, -1} * in, m(4));
  if (!(skip & 32)) quad(s, {lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}, V3{0, 0, 1} * in, m(5));
}
float lum(V3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }
}  // namespace

int main() {
  // ---- octahedral maps ----
  {
    uint64_t s = 5;
    for (int i = 0; i < 2000; ++i) {
      s = s * 6364136223846793005ull + 1442695040888963407ull;
      const float a = float(s >> 40) / float(1u << 24) * 6.2831853f, z = float((s >> 16) & 0xFFFFFF) / float(1u << 24) * 2.f - 1.f;
      const float r = std::sqrt(1.f - z * z);
      const V3 d{r * std::cos(a), z, r * std::sin(a)};
      float u, v;
      oct_encode(d, &u, &v);
      CHECK(u >= -1.f && u <= 1.f && v >= -1.f && v <= 1.f);
      const V3 e = oct_decode(u, v);
      CHECK(dot(d, e) > 0.9999f);
    }
  }

  // ---- the tracer: a unit cube, front and back hits, and the BVH against brute force ----
  {
    TraceScene s;
    const uint32_t m = s.add_material({});
    box(s, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, m, false);
    s.build();
    Hit h;
    CHECK(s.trace({0, 0, 5}, {0, 0, -1}, 100, &h) && near(h.t, 4.5f, 1e-4f) && h.front && near(h.normal.z, 1.f, 1e-4f));
    CHECK(s.trace({0, 0, 0}, {1, 0, 0}, 100, &h) && near(h.t, 0.5f, 1e-4f) && !h.front && near(h.normal.x, -1.f, 1e-4f));
    CHECK(!s.trace({0, 0, 5}, {0, 0, 1}, 100, &h));
    CHECK(!s.trace({0, 0, 5}, {0, 0, -1}, 4.f, &h));   // tmax before the cube
    CHECK(s.occluded({0, 0, 5}, {0, 0, -1}, 100) && !s.occluded({0, 2, 5}, {0, 0, -1}, 100));

    // a mirrored mesh keeps its front faces in front
    TraceScene t;
    const float pos[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const uint32_t idx[] = {0, 1, 2};
    Mat4 mirror;
    mirror.m[0] = -1;
    t.add_mesh(pos, 3, 3, idx, 3, mirror, t.add_material({}));
    t.build();
    CHECK(t.trace({-0.2f, 0.2f, 3}, {0, 0, -1}, 10, &h) && h.front);

    TraceScene r;
    const uint32_t rm = r.add_material({});
    std::vector<V3> tri;
    uint64_t q = 11;
    auto rnd = [&] { q = q * 6364136223846793005ull + 1442695040888963407ull; return float(q >> 40) / float(1u << 24); };
    for (int i = 0; i < 3000; ++i) {
      const V3 c{rnd() * 20 - 10, rnd() * 20 - 10, rnd() * 20 - 10};
      const V3 a = c + V3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f}, b = c + V3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f},
               d = c + V3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f};
      r.add_triangle(a, b, d, rm);
      tri.insert(tri.end(), {a, b, d});
    }
    r.build();
    int hits = 0;
    for (int k = 0; k < 400; ++k) {
      const V3 o{rnd() * 24 - 12, rnd() * 24 - 12, rnd() * 24 - 12};
      const V3 dir = normalize(V3{rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f});
      float best = 1e30f;
      for (size_t i = 0; i < tri.size(); i += 3) {   // brute force Moller-Trumbore
        const V3 e1 = tri[i + 1] - tri[i], e2 = tri[i + 2] - tri[i], p = cross(dir, e2);
        const float det = dot(e1, p);
        if (std::abs(det) < 1e-12f) continue;
        const V3 sv = o - tri[i];
        const float u = dot(sv, p) / det;
        if (u < 0 || u > 1) continue;
        const V3 qv = cross(sv, e1);
        const float v = dot(dir, qv) / det;
        if (v < 0 || u + v > 1) continue;
        const float t2 = dot(e2, qv) / det;
        if (t2 > 1e-5f && t2 < best) best = t2;
      }
      const bool got = r.trace(o, dir, 1e30f, &h);
      CHECK(got == (best < 1e30f));
      if (got) { CHECK(near(h.t, best, 1e-3f)); ++hits; }
      CHECK(r.occluded(o, dir, 1e30f) == got);
    }
    CHECK(hits > 20);
  }

  // ---- only sky: the probes give the sky's average radiance, brighter towards the bright half ----
  {
    TraceScene s;
    s.build();
    Lights l;
    l.sky = [](V3) { return V3{0.5f, 0.6f, 0.7f}; };
    VolumeDesc d;
    d.counts[0] = d.counts[1] = d.counts[2] = 2;
    ProbeVolume v(d);
    const UpdateStats st = v.update(s, l);
    CHECK(st.probes == 8 && st.rays == 8ull * d.rays && st.inactive == 0);
    float cov = 0;
    const V3 e = v.irradiance({1, 1, 1}, {0, 1, 0}, {}, &cov);
    CHECK(near(e.x, 0.5f, 1e-3f) && near(e.y, 0.6f, 1e-3f) && near(e.z, 0.7f, 1e-3f) && cov == 1.f);
    v.irradiance({1, 1, 30}, {0, 1, 0}, {}, &cov);
    CHECK(cov == 0.f);   // far outside

    l.sky = [](V3 dir) { return dir.y > 0 ? V3{1, 1, 1} : V3{}; };
    v.reset();
    v.update(s, l);
    const V3 up = v.irradiance({1, 1, 1}, {0, 1, 0}), down = v.irradiance({1, 1, 1}, {0, -1, 0}), side = v.irradiance({1, 1, 1}, {1, 0, 0});
    std::printf("hemisphere sky: up %.3f down %.3f side %.3f\n", up.x, down.x, side.x);
    CHECK(up.x > 0.85f && down.x < 0.15f && near(side.x, 0.5f, 0.1f));   // (6 x 6 texels a probe: blurred a little)
    // the atlas border repeats the octahedral edge
    const std::vector<float>& a = v.irradiance_atlas();
    const uint32_t w = v.irradiance_width();
    CHECK(w == 4 * 8 && v.irradiance_height() == 2 * 8 && v.distance_width() == 4 * 16);
    CHECK(a[(0 * w + 1) * 4] == a[(1 * w + 6) * 4] && a[(0 * w + 0) * 4] == a[(6 * w + 6) * 4] && a[3] == 2.f);
  }

  // ---- colour bleeding: a red wall tints the white floor next to it ----
  {
    TraceScene s;
    const uint32_t white = s.add_material({{0.8f, 0.8f, 0.8f}, {}}), red = s.add_material({{0.8f, 0.05f, 0.05f}, {}});
    quad(s, {-6, 0, -6}, {6, 0, -6}, {6, 0, 6}, {-6, 0, 6}, {0, 1, 0}, white);       // floor
    quad(s, {-2, 0, -6}, {-2, 4, -6}, {-2, 4, 6}, {-2, 0, 6}, {1, 0, 0}, red);        // a red wall facing +x
    s.build();
    Lights l;
    l.directional.push_back({normalize({-0.5f, -1, 0.2f}), {3, 3, 3}, true});   // lights the floor and the wall
    VolumeDesc d;
    d.origin = {-1.5f, 0.5f, -2};
    d.spacing = {1, 1, 1};
    d.counts[0] = 6;
    d.counts[1] = 3;
    d.counts[2] = 5;
    ProbeVolume v(d);
    for (int k = 0; k < 3; ++k) v.update(s, l);
    const V3 near_wall = v.irradiance({-1.5f, 0, 0}, {0, 1, 0}, {0, -1, 0});
    const V3 far_wall = v.irradiance({3.5f, 0, 0}, {0, 1, 0}, {0, -1, 0});
    std::printf("bleeding: near the wall (%.3f %.3f %.3f), far (%.3f %.3f %.3f)\n", near_wall.x, near_wall.y, near_wall.z, far_wall.x, far_wall.y, far_wall.z);
    CHECK(near_wall.x > near_wall.y * 1.2f);   // red light from the wall
    CHECK(near_wall.x / std::max(near_wall.y, 1e-6f) > far_wall.x / std::max(far_wall.y, 1e-6f));
    const V3 wall = v.irradiance({-2, 1, 0}, {1, 0, 0}, {-1, 0, 0});   // the wall sees the lit floor
    CHECK(lum(wall) > 0.05f);
  }

  // ---- two closed rooms with a wall between them: the light in one does not leak into the other; bounces add up ----
  {
    TraceScene s;
    const uint32_t white = s.add_material({{0.7f, 0.7f, 0.7f}, {}});
    box(s, {-4, 0, -2}, {4, 3, 2}, white, true);                // the outer shell, faces in
    box(s, {-0.1f, 0, -2}, {0.1f, 3, 2}, white, false);         // the dividing wall
    s.build();
    Lights l;
    Lights::Point p;
    p.position = {-2, 1.5f, 0};
    p.color = {20, 20, 20};
    p.range = 0;
    l.points.push_back(p);
    VolumeDesc d;
    d.origin = {-3.5f, 0.5f, -1.5f};
    d.spacing = {1, 1, 1};
    d.counts[0] = 8;
    d.counts[1] = 3;
    d.counts[2] = 4;
    d.hysteresis = 0;
    ProbeVolume v(d);
    v.update(s, l);
    const float one = lum(v.irradiance({-0.2f, 1.5f, 0}, {1, 0, 0}, {1, 0, 0}));   // the lit side of the wall... facing it
    const float lit = lum(v.irradiance({-3.9f, 1.5f, 0}, {1, 0, 0}, {-1, 0, 0}));
    const float dark = lum(v.irradiance({0.2f, 1.5f, 0}, {1, 0, 0}, {-1, 0, 0}));
    std::printf("rooms: lit side %.4f, dark side %.4f\n", lit, dark);
    CHECK(lit > 0.05f && dark < lit * 0.05f);
    (void)one;
    for (int k = 0; k < 4; ++k) v.update(s, l);
    const float lit2 = lum(v.irradiance({-3.9f, 1.5f, 0}, {1, 0, 0}, {-1, 0, 0}));
    std::printf("rooms after bounces: %.4f\n", lit2);
    CHECK(lit2 > lit * 1.1f);   // more bounces: more light
    CHECK(lum(v.irradiance({0.2f, 1.5f, 0}, {1, 0, 0}, {-1, 0, 0})) < lit2 * 0.05f);
  }

  // ---- a probe inside a solid box is not used; parallel updates equal serial ones; round robin ----
  {
    TraceScene s;
    const uint32_t m = s.add_material({});
    box(s, {0.6f, -0.4f, -0.4f}, {1.4f, 0.4f, 0.4f}, m, false);   // around the probe at (1, 0, 0)
    quad(s, {-5, -1, -5}, {5, -1, -5}, {5, -1, 5}, {-5, -1, 5}, {0, 1, 0}, m);
    s.build();
    Lights l;
    l.sky = [](V3) { return V3{1, 1, 1}; };
    VolumeDesc d;
    d.spacing = {1, 1, 1};
    d.counts[0] = 3;
    d.counts[1] = 1;
    d.counts[2] = 2;
    ProbeVolume a(d), b(d);
    const UpdateStats st = a.update(s, l);
    CHECK(st.inactive == 1 && !a.probe_active(1) && a.probe_active(0));
    CHECK(a.irradiance_atlas()[(1 * a.irradiance_width() + 9) * 4 + 3] == 0.f);   // (alpha 0 in its tile)
    JobSystem jobs(4);
    b.update(s, l, 0, &jobs);
    CHECK(a.irradiance_atlas() == b.irradiance_atlas() && a.distance_atlas() == b.distance_atlas());
    ProbeVolume c(d);
    c.update(s, l, 4);
    CHECK(c.probe_updates(3) == 1 && c.probe_updates(4) == 0);
    c.update(s, l, 4);
    CHECK(c.probe_updates(4) == 1 && c.probe_updates(0) == 2 && c.probe_updates(2) == 1);
  }


  // ---- scrolling keeps the probes that stay in range; new ones are traced first ----
  {
    TraceScene s;
    s.build();
    Lights l;
    l.sky = [](V3 d) { return V3{d.x * 0.5f + 0.5f, 0.3f, 0.2f}; };
    VolumeDesc d;
    d.spacing = {1, 1, 1};
    d.counts[0] = 4;
    d.counts[1] = 2;
    d.counts[2] = 3;
    ProbeVolume v(d);
    v.update(s, l);
    const V3 before = v.probe_irradiance(1 + 4 * 1 + 8 * 2, {1, 0, 0});   // probe (1, 1, 2)
    v.scroll(1, 0, 0);
    CHECK(near(v.desc().origin.x, 1.f, 1e-6f) && v.fresh_probes() == 2 * 3);
    const V3 after = v.probe_irradiance(0 + 4 * 1 + 8 * 2, {1, 0, 0});    // the same probe is now (0, 1, 2)
    CHECK(near(before.x, after.x, 1e-6f) && near(before.y, after.y, 1e-6f) && v.probe_updates(0 + 4 + 16) == 1);
    CHECK(v.probe_updates(3) == 0 && v.irradiance_atlas()[(0 * v.irradiance_width() + 3 * 8 + 2) * 4 + 3] == 0.f);   // a new probe is not used yet
    v.update(s, l, 6);
    CHECK(v.fresh_probes() == 0 && v.probe_updates(0) == 1);
    v.scroll(0, 0, -10);   // all out of range
    CHECK(v.fresh_probes() == v.probe_count());
  }

  // ---- relocation: a probe inside a small solid box moves out of it and is used ----
  {
    TraceScene s;
    const uint32_t m = s.add_material({});
    box(s, {0.75f, -0.25f, -0.25f}, {1.25f, 0.25f, 0.25f}, m, false);   // around the probe at (1, 0, 0)
    quad(s, {-5, -1, -5}, {5, -1, -5}, {5, -1, 5}, {-5, -1, 5}, {0, 1, 0}, m);
    s.build();
    Lights l;
    l.sky = [](V3) { return V3{1, 1, 1}; };
    VolumeDesc d;
    d.spacing = {1, 1, 1};
    d.counts[0] = 3;
    d.counts[1] = 1;
    d.counts[2] = 2;
    d.relocate = true;
    ProbeVolume v(d);
    uint32_t moved = 0;
    for (int i = 0; i < 4; ++i) moved += v.update(s, l).relocated;
    const V3 p = v.probe_position(1), o = v.probe_offset(1);
    const bool out = std::abs(p.x - 1.f) > 0.25f || std::abs(p.y) > 0.25f || std::abs(p.z) > 0.25f;
    std::printf("relocation: probe 1 moved by (%.2f %.2f %.2f), %u moves\n", o.x, o.y, o.z, moved);
    CHECK(moved >= 1 && out && v.probe_active(1) && v.probe_updates(1) > 0);
    CHECK(std::abs(o.x) <= 0.45f + 1e-5f && std::abs(o.y) <= 0.45f + 1e-5f && std::abs(o.z) <= 0.45f + 1e-5f);
    CHECK(length(v.probe_offset(0)) < 1e-6f);   // probes in the open stay put
    const float a = v.irradiance_atlas()[(1 * v.irradiance_width() + 8 + 1) * 4 + 3];
    CHECK(near(a, 2.f + o.y, 1e-5f));   // the offset reaches the renderers
  }

  // ---- cascades: snapped levels of doubling spacing that follow a point ----
  {
    TraceScene s;
    s.build();
    Lights l;
    l.sky = [](V3) { return V3{0.4f, 0.5f, 0.6f}; };
    VolumeDesc d;
    d.spacing = {1, 1, 1};
    d.counts[0] = 4;
    d.counts[1] = 4;
    d.counts[2] = 4;
    ProbeCascades c;
    c.configure(d, 2);
    CHECK(c.levels() == 2 && c.probe_count() == 128);
    c.follow({10.3f, 1.2f, -3.7f});
    CHECK(near(c.level(0).desc().origin.x, 8.5f, 1e-5f) && near(c.level(0).desc().origin.z, -5.5f, 1e-5f) && near(c.level(1).desc().spacing.x, 2.f, 1e-6f));
    CHECK(near(c.level(1).desc().origin.x, 7.f, 1e-5f));   // (floor(10.3 / 2) - 2 + 0.5) * 2
    c.update(s, l);
    float cov = 0;
    V3 e = c.irradiance({10.f, 1.f, -4.f}, {0, 1, 0}, {}, &cov);
    CHECK(cov == 1.f && near(e.x, 0.4f, 1e-3f) && near(e.z, 0.6f, 1e-3f));
    e = c.irradiance({12.5f, 1.f, -4.f}, {0, 1, 0}, {}, &cov);   // outside level 0, inside level 1
    CHECK(cov == 1.f && near(e.y, 0.5f, 1e-3f));
    c.irradiance({40.f, 1.f, -4.f}, {0, 1, 0}, {}, &cov);
    CHECK(cov == 0.f);
    const uint32_t fresh = c.follow({11.4f, 1.2f, -3.7f});   // one cell along x for level 0, none for level 1
    CHECK(fresh == 16 && c.level(0).fresh_probes() == 16 && c.level(1).fresh_probes() == 0);
    const UpdateStats st = c.update(s, l, 16);
    CHECK(st.probes == 16 && c.level(0).fresh_probes() == 0);
    std::vector<float> atlas;
    uint32_t w = 0, h = 0;
    c.irradiance_atlas(&atlas, &w, &h);
    CHECK(w == 128 && h == 64 && atlas.size() == size_t(w) * h * 4);
    c.distance_atlas(&atlas, &w, &h);
    CHECK(w == 256 && h == 128 && atlas.size() == size_t(w) * h * 4);
    c.place({0, 0, 0});   // a fixed volume: centred as it is
    CHECK(near(c.level(0).desc().origin.x, -1.5f, 1e-6f) && near(c.level(1).desc().origin.x, -3.f, 1e-6f));
  }

  // ---- sampling in another direction (reflections): the maps are read along it, the weights still follow the normal ----
  {
    TraceScene s;
    s.build();
    Lights l;
    l.sky = [](V3 d) { return d.x > 0 ? V3{1, 0, 0} : V3{0, 0, 1}; };   // red to +x, blue to -x
    VolumeDesc d;
    d.spacing = {1, 1, 1};
    d.counts[0] = d.counts[1] = d.counts[2] = 2;
    ProbeVolume v(d);
    v.update(s, l);
    const V3 P{0.5f, 0.5f, 0.5f}, up{0, 1, 0};
    const V3 east = v.sample(P, up, {1, 0, 0}), west = v.sample(P, up, {-1, 0, 0}), plain = v.irradiance(P, up), same = v.sample(P, up, up);
    std::printf("reflection lookup: +x (%.2f %.2f) -x (%.2f %.2f)\n", east.x, east.z, west.x, west.z);
    CHECK(east.x > 0.8f && east.z < 0.2f && west.z > 0.8f && west.x < 0.2f);
    CHECK(near(plain.x, same.x, 1e-6f) && near(plain.z, same.z, 1e-6f));
    ProbeCascades c;
    c.configure(d, 2);
    c.place({0.5f, 0.5f, 0.5f});
    c.update(s, l);
    float cov = 0;
    const V3 ce = c.sample(P, up, {1, 0, 0}, {}, &cov);
    CHECK(cov == 1.f && ce.x > 0.8f && ce.z < 0.2f);
  }

  std::printf("gi: ok\n");
  return 0;
}
