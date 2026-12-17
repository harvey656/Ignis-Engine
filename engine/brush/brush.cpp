#include "brush/brush.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace ignis::brush {

namespace {

constexpr double kBig = 1e6;       // half size of the starting quad of a face polygon
constexpr double kOnPlane = 1e-6;  // clipping tolerance
constexpr double kSide = 1e-3;     // metres in front of / behind a face where the CSG looks for solid space

Vec3d operator+(Vec3d a, Vec3d b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3d operator-(Vec3d a, Vec3d b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3d operator*(Vec3d a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3d a, Vec3d b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3d cross(Vec3d a, Vec3d b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(Vec3d a) { return std::sqrt(dot(a, a)); }

struct Plane { Vec3d n; double d; };

Plane plane_of(const Brush& b, uint32_t f) { const float* p = b.planes + f * 4; return {{p[0], p[1], p[2]}, p[3]}; }

// Keeps the part of a convex polygon with dot(n, p) - d <= 0 (`back`); the rest goes to `front` when given.
void split(const std::vector<Vec3d>& poly, const Plane& pl, std::vector<Vec3d>* back, std::vector<Vec3d>* front) {
  if (back) back->clear();
  if (front) front->clear();
  const size_t n = poly.size();
  bool any_front = false, any_back = false;
  for (const Vec3d& v : poly) {
    const double d = dot(pl.n, v) - pl.d;
    any_front |= d > kOnPlane;
    any_back |= d < -kOnPlane;
  }
  if (!any_front) { if (back) *back = poly; return; }   // wholly behind or on the plane: one piece, never two copies
  if (!any_back) { if (front) *front = poly; return; }
  for (size_t i = 0; i < n; ++i) {
    const Vec3d a = poly[i], b = poly[(i + 1) % n];
    const double da = dot(pl.n, a) - pl.d, db = dot(pl.n, b) - pl.d;
    if (da <= kOnPlane && back) back->push_back(a);
    if (da >= -kOnPlane && front) front->push_back(a);
    if ((da < -kOnPlane && db > kOnPlane) || (da > kOnPlane && db < -kOnPlane)) {
      const Vec3d x = a + (b - a) * (da / (da - db));
      if (back) back->push_back(x);
      if (front) front->push_back(x);
    }
  }
  if (back && back->size() < 3) back->clear();
  if (front && front->size() < 3) front->clear();
}

// Newell normal (not normalised) of a polygon: its length is twice the area.
Vec3d newell(const std::vector<Vec3d>& p) {
  Vec3d n{};
  for (size_t i = 0; i < p.size(); ++i) {
    const Vec3d a = p[i], b = p[(i + 1) % p.size()];
    n.x += (a.y - b.y) * (a.z + b.z);
    n.y += (a.z - b.z) * (a.x + b.x);
    n.z += (a.x - b.x) * (a.y + b.y);
  }
  return n;
}

Vec3d centroid(const std::vector<Vec3d>& p) {
  Vec3d c{};
  for (const Vec3d& v : p) c = c + v;
  return c * (1.0 / double(p.size()));
}

Vec3d xform(const Mat4& m, Vec3d p) {
  return {m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12], m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13],
          m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14]};
}

Brush make_aabb(const float mn[3], const float mx[3], uint32_t material) {
  Brush b;
  for (int a = 0; a < 3; ++a) {
    float n[3] = {0, 0, 0};
    n[a] = 1.f;
    add_face(b, n, mx[a], material);
    n[a] = -1.f;
    add_face(b, n, -mn[a], material);
  }
  return b;
}

}  // namespace

bool add_face(Brush& b, const float n[3], float d, uint32_t material, const FaceUV& uv) {
  if (b.face_count >= kMaxBrushFaces) return false;
  const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
  if (!(l > 1e-12f) || !std::isfinite(d)) return false;
  float* p = b.planes + b.face_count * 4;
  p[0] = n[0] / l; p[1] = n[1] / l; p[2] = n[2] / l; p[3] = d / l;
  b.materials[b.face_count] = material;
  set_face_uv(b, b.face_count, uv);
  ++b.face_count;
  return true;
}

Brush make_box(const float half[3], uint32_t material) {
  const float mn[3] = {-half[0], -half[1], -half[2]};
  return make_aabb(mn, half, material);
}

Brush make_wedge(const float half[3], uint32_t material) {
  Brush b;
  const float hx = half[0], hy = half[1], hz = half[2];
  const float down[3] = {0, -1, 0}, back[3] = {-1, 0, 0}, pz[3] = {0, 0, 1}, nz[3] = {0, 0, -1}, slope[3] = {hy, hx, 0};
  add_face(b, down, hy, material);
  add_face(b, back, hx, material);
  add_face(b, pz, hz, material);
  add_face(b, nz, hz, material);
  add_face(b, slope, 0.f, material);  // through (hx, -hy) and (-hx, hy)
  return b;
}

Brush make_cylinder(float radius, float half_height, uint32_t sides, uint32_t material) {
  Brush b;
  sides = std::clamp(sides, 3u, kMaxBrushFaces - 2);
  const float up[3] = {0, 1, 0}, down[3] = {0, -1, 0};
  add_face(b, up, half_height, material);
  add_face(b, down, half_height, material);
  const double pi = 3.14159265358979323846, apothem = double(radius) * std::cos(pi / sides);
  for (uint32_t k = 0; k < sides; ++k) {
    const double a = (k + 0.5) * 2.0 * pi / sides;
    const float n[3] = {float(std::cos(a)), 0.f, float(std::sin(a))};
    add_face(b, n, float(apothem), material);
  }
  return b;
}

Brush make_cone(float radius, float half_height, uint32_t sides, uint32_t material) {
  Brush b;
  sides = std::clamp(sides, 3u, kMaxBrushFaces - 1);
  const float down[3] = {0, -1, 0};
  add_face(b, down, half_height, material);
  const double pi = 3.14159265358979323846, a0 = double(radius) * std::cos(pi / sides), h = half_height;
  for (uint32_t k = 0; k < sides; ++k) {
    const double t = (k + 0.5) * 2.0 * pi / sides;
    // the plane through the base edge (a0 along the face direction, -h) and the apex (0, +h)
    const Vec3d n{2.0 * h * std::cos(t), a0, 2.0 * h * std::sin(t)};
    const double l = length(n);
    const float nf[3] = {float(n.x / l), float(n.y / l), float(n.z / l)};
    add_face(b, nf, float(a0 * h / l), material);
  }
  return b;
}

std::vector<Brush> make_stairs(float length, float height, float width, uint32_t steps, uint32_t material) {
  std::vector<Brush> out;
  steps = std::clamp(steps, 1u, 256u);
  const float run = length / float(steps), rise = height / float(steps);
  for (uint32_t k = 0; k < steps; ++k) {
    const float mn[3] = {run * float(k), 0.f, -width * 0.5f}, mx[3] = {run * float(k + 1), rise * float(k + 1), width * 0.5f};
    out.push_back(make_aabb(mn, mx, material));
  }
  return out;
}

namespace {
// The brush stretched by s (per local axis, all > 0) about the origin: n.p = d becomes (n / s).p' = d, normalised.
void scale_brush(Brush& b, const float s[3]) {
  for (uint32_t f = 0; f < b.face_count; ++f) {
    float* p = b.planes + f * 4;
    const double n[3] = {p[0] / double(s[0]), p[1] / double(s[1]), p[2] / double(s[2])};
    const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(l > 0)) continue;
    p[0] = float(n[0] / l); p[1] = float(n[1] / l); p[2] = float(n[2] / l); p[3] = float(p[3] / l);
  }
}
}  // namespace

const char* shape_name(BrushShape s) {
  static const char* kNames[] = {"Box", "Wedge", "Cylinder", "Cone", "Stairs"};
  return uint32_t(s) < uint32_t(BrushShape::Count) ? kNames[uint32_t(s)] : "?";
}

std::vector<Brush> make_shape(BrushShape s, const float mn[3], const float mx[3], uint32_t sides, uint32_t steps, uint32_t material) {
  float c[3], h[3];
  for (int a = 0; a < 3; ++a) { c[a] = 0.5f * (mn[a] + mx[a]); h[a] = std::max(0.5f * std::fabs(mx[a] - mn[a]), 1e-3f); }
  std::vector<Brush> out;
  switch (s) {
    case BrushShape::Box: out.push_back(make_aabb(mn, mx, material)); return out;
    case BrushShape::Wedge: out.push_back(make_wedge(h, material)); break;
    case BrushShape::Cylinder: out.push_back(make_cylinder(1.f, 1.f, sides, material)); scale_brush(out.back(), h); break;
    case BrushShape::Cone: out.push_back(make_cone(1.f, 1.f, sides, material)); scale_brush(out.back(), h); break;
    case BrushShape::Stairs: {
      out = make_stairs(2.f * h[0], 2.f * h[1], 2.f * h[2], steps, material);
      const float o[3] = {std::min(mn[0], mx[0]), std::min(mn[1], mx[1]), c[2]};
      for (Brush& b : out) translate_brush(b, o);
      return out;
    }
    default: return out;
  }
  translate_brush(out.back(), c);
  return out;
}

bool move_face(Brush& b, uint32_t face, float delta) {
  if (face >= b.face_count || face >= kMaxBrushFaces || !std::isfinite(delta)) return false;
  uint32_t before = 0;
  for (uint32_t f = 0; f < b.face_count; ++f) before += face_polygon(b, f).empty() ? 0u : 1u;
  Brush t = b;
  t.planes[face * 4 + 3] += delta;
  if (!brush_valid(t) || face_polygon(t, face).empty()) return false;
  uint32_t after = 0;
  for (uint32_t f = 0; f < t.face_count; ++f) after += face_polygon(t, f).empty() ? 0u : 1u;
  if (after < before) return false;   // it swallowed another face
  b = t;
  return true;
}

void translate_brush(Brush& b, const float o[3]) {
  for (uint32_t f = 0; f < b.face_count && f < kMaxBrushFaces; ++f) {
    float* p = b.planes + f * 4;
    p[3] += p[0] * o[0] + p[1] * o[1] + p[2] * o[2];
  }
}

FaceUV fit_face_uv(const Brush& b, uint32_t face) {
  FaceUV cur = face_uv(b, face), raw;
  raw.rotation = cur.rotation;
  const std::vector<Vec3d> poly = face_polygon(b, face);
  if (poly.empty()) return cur;
  const float* n = b.planes + face * 4;
  float lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
  for (const Vec3d& v : poly) {
    const float p[3] = {float(v.x), float(v.y), float(v.z)};
    float uv[2];
    face_texcoord(n, raw, p, uv);
    for (int k = 0; k < 2; ++k) { lo[k] = std::min(lo[k], uv[k]); hi[k] = std::max(hi[k], uv[k]); }
  }
  FaceUV out = raw;
  for (int k = 0; k < 2; ++k) {
    const float w = hi[k] - lo[k];
    out.scale[k] = w > 1e-4f ? w : 1.f;
    out.shift[k] = -lo[k] / out.scale[k];
  }
  return out;
}

bool ray_brush(const Brush& b, const Mat4& world, const float o[3], const float d[3], BrushRayHit* hit) {
  if (b.face_count < 4 || b.face_count > kMaxBrushFaces) return false;
  Mat4 inv;
  if (!invert(world, &inv)) return false;
  double lo[3], ld[3];
  for (int r = 0; r < 3; ++r) {
    lo[r] = double(inv.m[r]) * o[0] + double(inv.m[4 + r]) * o[1] + double(inv.m[8 + r]) * o[2] + inv.m[12 + r];
    ld[r] = double(inv.m[r]) * d[0] + double(inv.m[4 + r]) * d[1] + double(inv.m[8 + r]) * d[2];
  }
  double t0 = -1e300, t1 = 1e300;
  uint32_t f0 = ~0u, f1 = ~0u;
  for (uint32_t f = 0; f < b.face_count; ++f) {
    const float* p = b.planes + f * 4;
    const double denom = p[0] * ld[0] + p[1] * ld[1] + p[2] * ld[2];
    const double dist = p[0] * lo[0] + p[1] * lo[1] + p[2] * lo[2] - p[3];
    if (std::fabs(denom) < 1e-12) {
      if (dist > 0) return false;   // parallel and outside
      continue;
    }
    const double t = -dist / denom;
    if (denom < 0) { if (t > t0) { t0 = t; f0 = f; } }
    else if (t < t1) { t1 = t; f1 = f; }
  }
  if (t0 > t1 || t1 < 0 || t1 > 1e299) return false;
  if (t0 < 0) { t0 = 0; f0 = ~0u; }
  if (hit) { hit->t_enter = float(t0); hit->t_exit = float(t1); hit->face_enter = f0; hit->face_exit = f1; }
  return true;
}

FaceUV face_uv(const Brush& b, uint32_t f) {
  FaceUV u;
  if (f >= kMaxBrushFaces) return u;
  const float* p = b.uv + f * 5;
  u.shift[0] = p[0]; u.shift[1] = p[1];
  u.scale[0] = p[2] != 0.f ? p[2] : 1.f;
  u.scale[1] = p[3] != 0.f ? p[3] : 1.f;
  u.rotation = p[4];
  return u;
}

void set_face_uv(Brush& b, uint32_t f, const FaceUV& u) {
  if (f >= kMaxBrushFaces) return;
  float* p = b.uv + f * 5;
  p[0] = u.shift[0]; p[1] = u.shift[1]; p[2] = u.scale[0]; p[3] = u.scale[1]; p[4] = u.rotation;
}

std::vector<Vec3d> face_polygon(const Brush& b, uint32_t f) {
  std::vector<Vec3d> poly;
  if (f >= b.face_count || f >= kMaxBrushFaces) return poly;
  const Plane pl = plane_of(b, f);
  if (!(std::fabs(length(pl.n) - 1.0) < 1e-3) || !std::isfinite(pl.d)) return poly;
  // a basis (u, v) on the plane with u x v = n: the quad u, v order is counter-clockwise seen from outside
  const Vec3d helper = std::fabs(pl.n.y) < 0.9 ? Vec3d{0, 1, 0} : Vec3d{1, 0, 0};
  Vec3d u = cross(helper, pl.n);
  u = u * (1.0 / length(u));
  const Vec3d v = cross(pl.n, u);
  const Vec3d c = pl.n * pl.d;
  poly = {c - u * kBig - v * kBig, c + u * kBig - v * kBig, c + u * kBig + v * kBig, c - u * kBig + v * kBig};
  std::vector<Vec3d> tmp;
  for (uint32_t g = 0; g < b.face_count && !poly.empty(); ++g) {
    if (g == f) continue;
    const Plane o = plane_of(b, g);
    if (dot(o.n, pl.n) > 1.0 - 1e-9 && std::fabs(o.d - pl.d) < 1e-9 && g > f) continue;  // a duplicate plane: the first one keeps the face
    split(poly, o, &tmp, nullptr);
    poly.swap(tmp);
  }
  if (poly.size() >= 3 && length(newell(poly)) < 1e-12) poly.clear();
  return poly;
}

bool brush_bounds(const Brush& b, float mn[3], float mx[3]) {
  if (b.face_count < 4 || b.face_count > kMaxBrushFaces) return false;
  double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
  uint32_t faces = 0;
  for (uint32_t f = 0; f < b.face_count; ++f) {
    const std::vector<Vec3d> p = face_polygon(b, f);
    if (p.empty()) continue;
    ++faces;
    for (const Vec3d& v : p) {
      const double c[3] = {v.x, v.y, v.z};
      for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], c[a]); hi[a] = std::max(hi[a], c[a]); }
    }
  }
  if (faces < 4) return false;
  for (int a = 0; a < 3; ++a) {
    if (hi[a] - lo[a] < 1e-6 || hi[a] > kBig * 0.5 || lo[a] < -kBig * 0.5) return false;  // flat, or open (the starting quad survived)
    mn[a] = float(lo[a]);
    mx[a] = float(hi[a]);
  }
  return true;
}

bool brush_valid(const Brush& b) {
  if (b.face_count < 4 || b.face_count > kMaxBrushFaces) return false;
  for (uint32_t i = 0; i < b.face_count * 4; ++i)
    if (!std::isfinite(b.planes[i])) return false;
  float mn[3], mx[3];
  return brush_bounds(b, mn, mx);
}

bool point_inside(const Brush& b, const float p[3], float eps) {
  if (b.face_count == 0) return false;
  for (uint32_t f = 0; f < b.face_count && f < kMaxBrushFaces; ++f) {
    const float* pl = b.planes + f * 4;
    if (pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] >= pl[3] - eps) return false;
  }
  return true;
}

void face_texcoord(const float n[3], const FaceUV& uv, const float p[3], float out[2]) {
  const float ax = std::fabs(n[0]), ay = std::fabs(n[1]), az = std::fabs(n[2]);
  float u, v;
  if (ay >= ax && ay >= az) { u = p[0]; v = n[1] >= 0.f ? -p[2] : p[2]; }      // floors and ceilings: x across, z along
  else if (ax >= az) { u = n[0] >= 0.f ? -p[2] : p[2]; v = -p[1]; }            // walls facing x: right is -z on +x
  else { u = n[2] >= 0.f ? p[0] : -p[0]; v = -p[1]; }                          // walls facing z
  const float r = uv.rotation * 0.017453292519943295f, c = std::cos(r), s = std::sin(r);
  const float ru = c * u - s * v, rv = s * u + c * v;
  const float su = uv.scale[0] != 0.f ? uv.scale[0] : 1.f, sv = uv.scale[1] != 0.f ? uv.scale[1] : 1.f;
  out[0] = ru / su + uv.shift[0];
  out[1] = rv / sv + uv.shift[1];
}

// ---------------------------------------------------------------- vertex editing

namespace {

constexpr double kVertexMerge = 1e-4;   // corners closer than this are one corner (metres)

uint32_t find_or_add(std::vector<Vec3d>& verts, Vec3d p) {
  for (uint32_t i = 0; i < verts.size(); ++i)
    if (length(verts[i] - p) < kVertexMerge) return i;
  verts.push_back(p);
  return uint32_t(verts.size() - 1);
}

int find_vertex(const std::vector<Vec3d>& verts, Vec3d p) {
  for (uint32_t i = 0; i < verts.size(); ++i)
    if (length(verts[i] - p) < kVertexMerge) return int(i);
  return -1;
}

// The face of `like` (with a polygon) facing most nearly along n; ~0u when it has none.
uint32_t nearest_face(const Brush& like, Vec3d n) {
  uint32_t best = ~0u;
  double best_dot = -2.0;
  for (uint32_t f = 0; f < like.face_count && f < kMaxBrushFaces; ++f) {
    const Plane pl = plane_of(like, f);
    const double d = dot(pl.n, n);
    if (d > best_dot && !face_polygon(like, f).empty()) { best_dot = d; best = f; }
  }
  return best;
}

void copy_face_look(const Brush& from, uint32_t f, Brush& to, uint32_t g) {
  if (f >= kMaxBrushFaces || g >= kMaxBrushFaces) return;
  to.materials[g] = from.materials[f];
  std::copy(from.uv + f * 5, from.uv + f * 5 + 5, to.uv + g * 5);
}

}  // namespace

std::vector<Vec3d> brush_vertices(const Brush& b) {
  std::vector<Vec3d> verts;
  if (!brush_valid(b)) return verts;
  for (uint32_t f = 0; f < b.face_count; ++f)
    for (const Vec3d& v : face_polygon(b, f)) find_or_add(verts, v);
  return verts;
}

std::vector<uint32_t> face_vertices(const Brush& b, uint32_t face, const std::vector<Vec3d>& verts) {
  std::vector<uint32_t> out;
  for (const Vec3d& v : face_polygon(b, face)) {
    const int i = find_vertex(verts, v);
    if (i < 0) continue;
    if (!out.empty() && out.back() == uint32_t(i)) continue;   // a sliver edge shorter than the merge distance
    out.push_back(uint32_t(i));
  }
  while (out.size() > 1 && out.front() == out.back()) out.pop_back();
  return out;
}

std::vector<BrushEdge> brush_edges(const Brush& b, const std::vector<Vec3d>& verts) {
  std::vector<BrushEdge> out;
  for (uint32_t f = 0; f < b.face_count; ++f) {
    const std::vector<uint32_t> fv = face_vertices(b, f, verts);
    for (size_t i = 0; i < fv.size() && fv.size() >= 2; ++i) {
      BrushEdge e{std::min(fv[i], fv[(i + 1) % fv.size()]), std::max(fv[i], fv[(i + 1) % fv.size()])};
      if (e.a == e.b) continue;
      bool seen = false;
      for (const BrushEdge& o : out) seen |= o.a == e.a && o.b == e.b;
      if (!seen) out.push_back(e);
    }
  }
  return out;
}

bool brush_from_points(const std::vector<Vec3d>& in, const Brush& like, Brush* out) {
  std::vector<Vec3d> pts;
  for (const Vec3d& p : in) {
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
    find_or_add(pts, p);
  }
  if (pts.size() < 4 || pts.size() > 256) return false;
  Vec3d mn = pts[0], mx = pts[0];
  for (const Vec3d& p : pts) {
    mn = {std::min(mn.x, p.x), std::min(mn.y, p.y), std::min(mn.z, p.z)};
    mx = {std::max(mx.x, p.x), std::max(mx.y, p.y), std::max(mx.z, p.z)};
  }
  const double ext = std::max(length(mx - mn), 1e-9), eps = 1e-6 * std::max(ext, 1.0);
  // every plane through three of the points with all points on one side is a hull face (brute force: brushes have few corners)
  std::vector<Plane> planes;
  const size_t n = pts.size();
  for (size_t i = 0; i < n; ++i)
    for (size_t j = i + 1; j < n; ++j)
      for (size_t k = j + 1; k < n; ++k) {
        Vec3d nn = cross(pts[j] - pts[i], pts[k] - pts[i]);
        const double l = length(nn);
        if (l < 1e-9 * ext * ext) continue;
        nn = nn * (1.0 / l);
        double d = dot(nn, pts[i]);
        bool pos = false, neg = false;
        for (const Vec3d& p : pts) {
          const double s = dot(nn, p) - d;
          pos |= s > eps;
          neg |= s < -eps;
          if (pos && neg) break;
        }
        if (pos == neg) continue;   // points on both sides, or all on the plane
        if (pos) { nn = nn * -1.0; d = -d; }
        bool dup = false;
        for (const Plane& q : planes) dup |= dot(q.n, nn) > 1.0 - 1e-7 && std::fabs(q.d - d) < eps * 10.0;
        if (!dup) planes.push_back({nn, d});
      }
  if (planes.size() < 4 || planes.size() > kMaxBrushFaces) return false;
  // planes lying on a face of `like` first, in its order, then the new ones
  std::vector<std::pair<uint32_t, uint32_t>> order;   // (sort key, plane index)
  for (uint32_t i = 0; i < planes.size(); ++i) {
    uint32_t key = 1000 + i;
    for (uint32_t f = 0; f < like.face_count && f < kMaxBrushFaces; ++f) {
      const Plane lp = plane_of(like, f);
      if (dot(lp.n, planes[i].n) > 1.0 - 1e-6 && std::fabs(lp.d - planes[i].d) < 1e-4) { key = f; break; }
    }
    order.push_back({key, i});
  }
  std::sort(order.begin(), order.end());
  Brush b;
  b.op = like.op;
  b.order = like.order;
  b.collide = like.collide;
  for (const auto& [key, i] : order) {
    const Plane& pl = planes[i];
    const float nf[3] = {float(pl.n.x), float(pl.n.y), float(pl.n.z)};
    const uint32_t g = b.face_count;
    if (!add_face(b, nf, float(pl.d))) return false;
    const uint32_t src = key < kMaxBrushFaces ? key : nearest_face(like, pl.n);
    if (src != ~0u) copy_face_look(like, src, b, g);
  }
  if (!brush_valid(b)) return false;
  *out = b;
  return true;
}

bool move_vertices(Brush& b, const std::vector<uint32_t>& which, const float delta[3]) {
  if (!std::isfinite(delta[0]) || !std::isfinite(delta[1]) || !std::isfinite(delta[2])) return false;
  std::vector<Vec3d> verts = brush_vertices(b);
  if (verts.empty()) return false;
  for (uint32_t i : which) {
    if (i >= verts.size()) return false;
  }
  std::vector<bool> moved(verts.size(), false);
  for (uint32_t i : which) moved[i] = true;
  for (size_t i = 0; i < verts.size(); ++i)
    if (moved[i]) verts[i] = verts[i] + Vec3d{delta[0], delta[1], delta[2]};
  Brush t;
  if (!brush_from_points(verts, b, &t)) return false;
  // every corner must still be a corner (two that met become one)
  const std::vector<Vec3d> after = brush_vertices(t);
  for (const Vec3d& v : verts)
    if (find_vertex(after, v) < 0) return false;
  b = t;
  return true;
}

bool extrude_face(const Brush& b, uint32_t face, float distance, Brush* out) {
  if (face >= b.face_count || !std::isfinite(distance) || std::fabs(distance) < 1e-3f) return false;
  const std::vector<Vec3d> poly = face_polygon(b, face);
  if (poly.size() < 3) return false;
  const Plane pl = plane_of(b, face);
  std::vector<Vec3d> pts = poly;
  for (const Vec3d& v : poly) pts.push_back(v + pl.n * double(distance));
  Brush like = b;
  like.op = uint32_t(BrushOp::Add);
  Brush t;
  if (!brush_from_points(pts, like, &t)) return false;
  t.op = b.op;
  for (uint32_t g = 0; g < t.face_count; ++g)
    if (std::fabs(std::fabs(dot(plane_of(t, g).n, pl.n)) - 1.0) < 1e-6) copy_face_look(b, face, t, g);   // the cap and the base
  *out = t;
  return true;
}

void compact_brush(Brush& b) {
  Brush t = b;
  t.face_count = 0;
  for (uint32_t f = 0; f < b.face_count && f < kMaxBrushFaces; ++f) {
    if (face_polygon(b, f).empty()) continue;
    const Plane pf = plane_of(b, f);
    bool dup = false;
    for (uint32_t g = 0; g < t.face_count; ++g) {
      const Plane pg = plane_of(t, g);
      dup |= dot(pf.n, pg.n) > 1.0 - 1e-9 && std::fabs(pf.d - pg.d) < 1e-6;
    }
    if (dup) continue;
    const uint32_t g = t.face_count++;
    std::copy(b.planes + f * 4, b.planes + f * 4 + 4, t.planes + g * 4);
    copy_face_look(b, f, t, g);
  }
  for (uint32_t g = t.face_count; g < kMaxBrushFaces; ++g) {
    std::fill(t.planes + g * 4, t.planes + g * 4 + 4, 0.f);
    t.materials[g] = 0;
    std::fill(t.uv + g * 5, t.uv + g * 5 + 5, 0.f);
  }
  b = t;
}

uint32_t clip_brush(const Brush& b, const float n[3], float d, Brush* back, Brush* front) {
  uint32_t mask = 0;
  const double l = std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]);
  if (!(l > 1e-12) || !std::isfinite(d) || !brush_valid(b)) return 0;
  const Vec3d nn{n[0] / l, n[1] / l, n[2] / l};
  for (int side = 0; side < 2; ++side) {
    Brush t = b;
    compact_brush(t);
    const float s = side == 0 ? 1.f : -1.f;
    const float pn[3] = {float(nn.x) * s, float(nn.y) * s, float(nn.z) * s};
    const uint32_t src = nearest_face(b, nn * double(s));
    const uint32_t g = t.face_count;
    if (!add_face(t, pn, float(d / l) * s)) continue;
    if (src != ~0u) copy_face_look(b, src, t, g);
    compact_brush(t);
    if (!brush_valid(t)) continue;   // nothing of the brush on this side
    if (side == 0) { if (back) *back = t; mask |= 1u; }
    else { if (front) *front = t; mask |= 2u; }
  }
  return mask;
}

// ---------------------------------------------------------------- CSG

namespace {

struct WorldBrush {
  const Brush* brush = nullptr;
  bool subtract = false, valid = false;
  std::vector<Plane> planes;                      // world, outward, faces with a polygon
  std::vector<std::vector<Vec3d>> polys;          // per brush face (empty: none), world, CCW from outside
  std::vector<Plane> face_planes;                 // per brush face (world; zero normal when it has no polygon)
  Vec3d mn{1e300, 1e300, 1e300}, mx{-1e300, -1e300, -1e300};
};

bool inside(const WorldBrush& w, Vec3d p, double eps) {  // eps > 0: by more than eps; eps < 0: up to -eps outside counts
  const double box = std::fabs(eps);
  if (p.x < w.mn.x - box || p.y < w.mn.y - box || p.z < w.mn.z - box || p.x > w.mx.x + box || p.y > w.mx.y + box || p.z > w.mx.z + box) return false;
  for (const Plane& pl : w.planes)
    if (dot(pl.n, p) - pl.d >= -eps) return false;
  return true;
}

bool overlaps(const WorldBrush& a, Vec3d mn, Vec3d mx, double eps) {
  return !(mx.x < a.mn.x - eps || mx.y < a.mn.y - eps || mx.z < a.mn.z - eps || mn.x > a.mx.x + eps || mn.y > a.mx.y + eps || mn.z > a.mx.z + eps);
}

void poly_bounds(const std::vector<Vec3d>& p, Vec3d* mn, Vec3d* mx) {
  *mn = {1e300, 1e300, 1e300};
  *mx = {-1e300, -1e300, -1e300};
  for (const Vec3d& v : p) {
    mn->x = std::min(mn->x, v.x); mn->y = std::min(mn->y, v.y); mn->z = std::min(mn->z, v.z);
    mx->x = std::max(mx->x, v.x); mx->y = std::max(mx->y, v.y); mx->z = std::max(mx->z, v.z);
  }
}

WorldBrush prepare(const CsgBrush& in) {
  WorldBrush w;
  w.brush = in.brush;
  if (!in.brush || !brush_valid(*in.brush)) return w;
  const Brush& b = *in.brush;
  w.subtract = b.op == uint32_t(BrushOp::Subtract);
  const Mat4& m = in.world;
  const double det = double(m.m[0]) * (double(m.m[5]) * m.m[10] - double(m.m[9]) * m.m[6]) - double(m.m[4]) * (double(m.m[1]) * m.m[10] - double(m.m[9]) * m.m[2]) +
                     double(m.m[8]) * (double(m.m[1]) * m.m[6] - double(m.m[5]) * m.m[2]);
  if (!(std::fabs(det) > 1e-18)) return w;
  w.polys.resize(b.face_count);
  w.face_planes.resize(b.face_count, Plane{{0, 0, 0}, 0});
  for (uint32_t f = 0; f < b.face_count; ++f) {
    std::vector<Vec3d> p = face_polygon(b, f);
    if (p.empty()) continue;
    for (Vec3d& v : p) v = xform(m, v);
    if (det < 0) std::reverse(p.begin(), p.end());  // a mirroring matrix turns the winding around
    const Vec3d nn = newell(p);
    const double l = length(nn);
    if (!(l > 1e-15)) continue;
    const Plane pl{nn * (1.0 / l), 0.0};
    const Plane full{pl.n, dot(pl.n, centroid(p))};
    w.face_planes[f] = full;
    w.planes.push_back(full);
    for (const Vec3d& v : p) {
      w.mn = {std::min(w.mn.x, v.x), std::min(w.mn.y, v.y), std::min(w.mn.z, v.z)};
      w.mx = {std::max(w.mx.x, v.x), std::max(w.mx.y, v.y), std::max(w.mx.z, v.z)};
    }
    w.polys[f] = std::move(p);
  }
  w.valid = w.planes.size() >= 4;
  return w;
}

}  // namespace

std::vector<std::vector<CsgPolygon>> csg(const std::vector<CsgBrush>& in, CsgStats* stats) {
  std::vector<std::vector<CsgPolygon>> out(in.size());
  std::vector<WorldBrush> wb;
  wb.reserve(in.size());
  for (const CsgBrush& c : in) wb.push_back(prepare(c));
  CsgStats st;
  st.brushes = uint32_t(in.size());
  auto solid = [&](Vec3d p) {
    bool s = false;
    for (const WorldBrush& w : wb)
      if (w.valid && inside(w, p, 0.0)) s = !w.subtract;
    return s;
  };
  std::vector<Vec3d> back, front;
  for (size_t i = 0; i < in.size(); ++i) {
    if (!in[i].want || !wb[i].valid) continue;
    ++st.built;
    const WorldBrush& me = wb[i];
    for (uint32_t f = 0; f < me.polys.size(); ++f) {
      if (me.polys[f].empty()) continue;
      // cut the face into pieces that are each wholly inside or outside every other brush it touches
      std::vector<std::vector<Vec3d>> pieces{me.polys[f]};
      Vec3d fmn, fmx;
      poly_bounds(me.polys[f], &fmn, &fmx);
      for (size_t j = 0; j < wb.size(); ++j) {
        if (j == i || !wb[j].valid || !overlaps(wb[j], fmn, fmx, kSide)) continue;
        std::vector<std::vector<Vec3d>> next;
        for (std::vector<Vec3d>& piece : pieces) {
          std::vector<Vec3d> rest = std::move(piece);
          for (const Plane& pl : wb[j].planes) {
            split(rest, pl, &back, &front);
            if (!front.empty()) next.push_back(front);
            rest.swap(back);
            if (rest.empty()) break;
          }
          if (!rest.empty()) next.push_back(std::move(rest));
        }
        pieces.swap(next);
      }
      const Vec3d nout = me.face_planes[f].n;
      const Vec3d nvis = me.subtract ? nout * -1.0 : nout;
      for (std::vector<Vec3d>& piece : pieces) {
        ++st.fragments;
        const Vec3d c = centroid(piece);
        if (!solid(c - nvis * kSide) || solid(c + nvis * kSide)) continue;
        // a later brush with a face on the same spot facing the same way shows it instead
        bool covered = false;
        for (size_t j = i + 1; j < wb.size() && !covered; ++j) {
          const WorldBrush& o = wb[j];
          if (!o.valid || !inside(o, c, -kSide)) continue;  // within kSide of it
          for (uint32_t g = 0; g < o.polys.size() && !covered; ++g) {
            if (o.polys[g].empty()) continue;
            const Vec3d gvis = o.subtract ? o.face_planes[g].n * -1.0 : o.face_planes[g].n;
            if (dot(gvis, nvis) > 1.0 - 1e-6 && std::fabs(dot(o.face_planes[g].n, c) - o.face_planes[g].d) < kSide) covered = true;
          }
        }
        if (covered) continue;
        CsgPolygon cp;
        cp.face = f;
        if (me.subtract) std::reverse(piece.begin(), piece.end());
        cp.world = std::move(piece);
        cp.normal[0] = float(nvis.x); cp.normal[1] = float(nvis.y); cp.normal[2] = float(nvis.z);
        out[i].push_back(std::move(cp));
        ++st.visible;
      }
    }
  }
  if (stats) *stats = st;
  return out;
}

MeshData brush_mesh(const Brush& b, const std::vector<CsgPolygon>& polys, const Mat4& world_to_local, uint32_t material_count, uint32_t default_material) {
  MeshData m;
  const bool sub = b.op == uint32_t(BrushOp::Subtract);
  std::map<uint32_t, std::vector<const CsgPolygon*>> by_material;
  for (const CsgPolygon& p : polys) {
    if (p.face >= b.face_count) continue;
    uint32_t mat = b.materials[p.face];
    if (mat == kNoAsset || mat >= material_count) mat = default_material;
    by_material[mat].push_back(&p);
  }
  for (const auto& [mat, list] : by_material) {
    SubMesh sm;
    sm.material = mat;
    sm.first_index = uint32_t(m.indices.size());
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (const CsgPolygon* p : list) {
      std::vector<Vec3d> loc;
      loc.reserve(p->world.size());
      for (const Vec3d& v : p->world) {
        const Vec3d l = xform(world_to_local, v);
        if (!loc.empty() && length(l - loc.back()) < 1e-6) continue;
        loc.push_back(l);
      }
      while (loc.size() > 2 && length(loc.front() - loc.back()) < 1e-6) loc.pop_back();
      if (loc.size() < 3) continue;
      const float* pl = b.planes + p->face * 4;
      const float nl[3] = {sub ? -pl[0] : pl[0], sub ? -pl[1] : pl[1], sub ? -pl[2] : pl[2]};
      const Vec3d nn = newell(loc);
      if (length(nn) < 1e-12) continue;
      if (dot(nn, Vec3d{nl[0], nl[1], nl[2]}) < 0) std::reverse(loc.begin(), loc.end());
      const FaceUV fu = face_uv(b, p->face);
      const uint32_t base = uint32_t(m.vertices.size());
      for (const Vec3d& l : loc) {
        Vertex v{};
        v.pos[0] = float(l.x); v.pos[1] = float(l.y); v.pos[2] = float(l.z);
        v.normal[0] = nl[0]; v.normal[1] = nl[1]; v.normal[2] = nl[2];
        face_texcoord(pl, fu, v.pos, v.uv);
        for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], v.pos[a]); mx[a] = std::max(mx[a], v.pos[a]); }
        m.vertices.push_back(v);
      }
      for (uint32_t k = 1; k + 1 < loc.size(); ++k) {
        m.indices.push_back(base);
        m.indices.push_back(base + k);
        m.indices.push_back(base + k + 1);
      }
    }
    sm.index_count = uint32_t(m.indices.size()) - sm.first_index;
    if (sm.index_count == 0) continue;
    for (int a = 0; a < 3; ++a) { sm.bmin[a] = mn[a]; sm.bmax[a] = mx[a]; }
    m.submeshes.push_back(sm);
  }
  return m;
}

}  // namespace ignis::brush
