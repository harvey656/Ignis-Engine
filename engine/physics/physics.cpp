#include "physics/physics.h"
#include "terrain/heightfield.h"

#include "physics/hull.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace ignis {

// A triangle mesh with a bounding-volume hierarchy (median split on the longest axis, leaves of up to 4 triangles).
struct PhysicsMeshData {
  struct Node { float lo[3], hi[3]; int32_t left = -1, right = -1; uint32_t first = 0, count = 0; };
  std::vector<float> v;         // xyz
  std::vector<uint32_t> idx;    // 3 per triangle, ordered so every leaf covers a contiguous range of triangles
  std::vector<Node> nodes;
  float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
  std::shared_ptr<const terrain::Heightfield> hf;  // a heightfield instead of vertices / BVH: triangle t is cell t / 2, half t % 2 (see mesh_query)
};

struct CompoundData {
  std::vector<std::shared_ptr<const HullGeom>> parts;
  std::vector<float> weights;
};

namespace {

constexpr float kMargin = 0.01f;  // contacts are generated this far before surfaces touch (speculative)
thread_local float g_mg = kMargin;             // the margin in force for the pair being collided (larger for bodies with continuous collision detection)

struct V3 {
  float x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline V3& operator+=(V3& a, V3 b) { a = a + b; return a; }
inline V3& operator-=(V3& a, V3 b) { a = a - b; return a; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) { float l = len(a); return l > 1e-12f ? a * (1.f / l) : V3{0, 1, 0}; }
inline V3 v3(const float* p) { return {p[0], p[1], p[2]}; }
inline void put(float* p, V3 v) { p[0] = v.x; p[1] = v.y; p[2] = v.z; }
inline float at(V3 v, int i) { return i == 0 ? v.x : i == 1 ? v.y : v.z; }

struct Quat {
  float x = 0, y = 0, z = 0, w = 1;
};
inline Quat qnorm(Quat q) {
  float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  if (l < 1e-12f) return {};
  l = 1.f / l;
  return {q.x * l, q.y * l, q.z * l, q.w * l};
}
inline Quat qmul(Quat a, Quat b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

struct M3 {  // columns
  V3 c[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
};
inline V3 mul(const M3& m, V3 v) { return m.c[0] * v.x + m.c[1] * v.y + m.c[2] * v.z; }
inline V3 mul_t(const M3& m, V3 v) { return {dot(m.c[0], v), dot(m.c[1], v), dot(m.c[2], v)}; }
M3 to_matrix(Quat q) {
  const float x = q.x, y = q.y, z = q.z, w = q.w;
  M3 m;
  m.c[0] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)};
  m.c[1] = {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)};
  m.c[2] = {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)};
  return m;
}

struct alignas(64) Body {
  // what the solver touches every iteration comes first: velocity, inverse mass and world inverse inertia fill exactly one cache line
  V3 v, w;
  float inv_m = 0;
  M3 inv_I;         // world
  Entity e;
  bool has_rb = false;
  BodyType type = BodyType::Static;
  ColliderShape shape = ColliderShape::Box;
  V3 pos;           // centre of the collider (= centre of mass)
  Quat q;
  M3 R;
  V3 half;          // box half extents (world scale applied)
  float radius = 0;
  V3 local_offset;  // scaled, in the entity's frame (pos = entity position + R * local_offset)
  V3 inv_I_local;
  float restitution = 0, friction = 0.5f, lin_damp = 0, ang_damp = 0;
  V3 lo, hi;
  float real_inv_m = 0;      // inv_m while awake (inv_m is 0 while asleep)
  bool asleep = false, keep_awake = false, moved = false, moving = false;
  uint32_t island = 0;
  float sleep_t = 0;
  float half_len = 0;                  // capsule / sphere: half length of the segment (0 for a sphere)
  V3 scale{1, 1, 1};
  const PhysicsMeshData* mesh = nullptr;
  V3 mesh_center;                      // local centre of the mesh bounds
  std::shared_ptr<const HullGeom> hull;  // shape Hull: geometry with the Transform scale applied, relative to the centre of mass
  M3 P;  // principal axes of the inertia tensor in the body frame (identity except for hulls)
  bool ccd = false;
  float rolling = 0;
  uint32_t layer = 1, mask = 0xFFFFFFFFu;
  bool trigger = false;
  struct CompoundInst {  // a compound shape with the Transform scale applied
    std::vector<std::shared_ptr<const HullGeom>> hulls;
    std::vector<V3> off;   // each part's centre of mass relative to the compound's, in the body frame
    float vals[3] = {1, 1, 1};  // principal moments for unit mass
    float axes[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  };
  std::shared_ptr<const CompoundInst> comp;
  std::shared_ptr<std::vector<Body>> kids;  // one hull Body per part, kept in sync by update_derived
  float margin = kMargin;              // speculative contact distance for this body this step
};

void update_derived(Body& b) {
  b.R = to_matrix(b.q);
  if (b.inv_m > 0) {
    // inv_I = (R P) * diag(inv_I_local) * (R P)^T
    const V3 Rp[3] = {mul(b.R, b.P.c[0]), mul(b.R, b.P.c[1]), mul(b.R, b.P.c[2])};
    M3 r;
    for (int j = 0; j < 3; ++j) {
      V3 col;
      for (int i = 0; i < 3; ++i) {
        const float s = at(b.inv_I_local, 0) * at(Rp[0], i) * at(Rp[0], j) + at(b.inv_I_local, 1) * at(Rp[1], i) * at(Rp[1], j) +
                        at(b.inv_I_local, 2) * at(Rp[2], i) * at(Rp[2], j);
        (i == 0 ? col.x : i == 1 ? col.y : col.z) = s;
      }
      r.c[j] = col;
    }
    b.inv_I = r;
  } else {
    b.inv_I = M3{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
  }
  if (b.shape == ColliderShape::Compound) {
    V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
    for (size_t k = 0; k < b.kids->size(); ++k) {
      Body& kid = (*b.kids)[k];
      kid.q = b.q;
      kid.pos = b.pos + mul(b.R, b.comp->off[k]);
      update_derived(kid);
      lo = {std::min(lo.x, kid.lo.x), std::min(lo.y, kid.lo.y), std::min(lo.z, kid.lo.z)};
      hi = {std::max(hi.x, kid.hi.x), std::max(hi.y, kid.hi.y), std::max(hi.z, kid.hi.z)};
    }
    b.lo = lo;
    b.hi = hi;
    return;
  }
  V3 ext;
  V3 centre = b.pos;
  if (b.shape == ColliderShape::Hull) {
    const HullGeom& h = *b.hull;
    const V3 hc = {(h.lo[0] + h.hi[0]) * 0.5f, (h.lo[1] + h.hi[1]) * 0.5f, (h.lo[2] + h.hi[2]) * 0.5f};
    const V3 hh = {(h.hi[0] - h.lo[0]) * 0.5f, (h.hi[1] - h.lo[1]) * 0.5f, (h.hi[2] - h.lo[2]) * 0.5f};
    centre = b.pos + mul(b.R, hc);
    ext = {std::fabs(b.R.c[0].x) * hh.x + std::fabs(b.R.c[1].x) * hh.y + std::fabs(b.R.c[2].x) * hh.z,
           std::fabs(b.R.c[0].y) * hh.x + std::fabs(b.R.c[1].y) * hh.y + std::fabs(b.R.c[2].y) * hh.z,
           std::fabs(b.R.c[0].z) * hh.x + std::fabs(b.R.c[1].z) * hh.y + std::fabs(b.R.c[2].z) * hh.z};
  } else if (b.shape == ColliderShape::Mesh) {
    centre = b.pos + mul(b.R, V3{b.mesh_center.x * b.scale.x, b.mesh_center.y * b.scale.y, b.mesh_center.z * b.scale.z});
    ext = {std::fabs(b.R.c[0].x) * b.half.x + std::fabs(b.R.c[1].x) * b.half.y + std::fabs(b.R.c[2].x) * b.half.z,
           std::fabs(b.R.c[0].y) * b.half.x + std::fabs(b.R.c[1].y) * b.half.y + std::fabs(b.R.c[2].y) * b.half.z,
           std::fabs(b.R.c[0].z) * b.half.x + std::fabs(b.R.c[1].z) * b.half.y + std::fabs(b.R.c[2].z) * b.half.z};
  } else if (b.shape == ColliderShape::Capsule) {
    ext = {std::fabs(b.R.c[1].x) * b.half_len + b.radius, std::fabs(b.R.c[1].y) * b.half_len + b.radius, std::fabs(b.R.c[1].z) * b.half_len + b.radius};
  } else if (b.shape == ColliderShape::Box) {
    ext = {std::fabs(b.R.c[0].x) * b.half.x + std::fabs(b.R.c[1].x) * b.half.y + std::fabs(b.R.c[2].x) * b.half.z,
           std::fabs(b.R.c[0].y) * b.half.x + std::fabs(b.R.c[1].y) * b.half.y + std::fabs(b.R.c[2].y) * b.half.z,
           std::fabs(b.R.c[0].z) * b.half.x + std::fabs(b.R.c[1].z) * b.half.y + std::fabs(b.R.c[2].z) * b.half.z};
  } else {
    ext = {b.radius, b.radius, b.radius};
  }
  b.lo = centre - ext;
  b.hi = centre + ext;
}

// Fills a Body's collider geometry from an entity's Transform + Collider (no dynamics).
// Returns false for a mesh collider whose mesh id is unknown.
bool make_body(Body& b, Entity e, const Transform& t, const Collider& c, const std::vector<std::shared_ptr<const PhysicsMeshData>>& meshes,
               const std::vector<std::shared_ptr<const HullGeom>>& hulls, const std::vector<std::shared_ptr<const CompoundData>>& compounds) {
  b = Body{};
  b.e = e;
  b.shape = c.shape == uint32_t(ColliderShape::Sphere) ? ColliderShape::Sphere : c.shape == uint32_t(ColliderShape::Capsule) ? ColliderShape::Capsule
            : c.shape == uint32_t(ColliderShape::Mesh) ? ColliderShape::Mesh : c.shape == uint32_t(ColliderShape::Hull) ? ColliderShape::Hull
            : c.shape == uint32_t(ColliderShape::Compound) ? ColliderShape::Compound : ColliderShape::Box;
  b.q = qnorm({t.rotation[0], t.rotation[1], t.rotation[2], t.rotation[3]});
  b.R = to_matrix(b.q);
  const V3 sc = {std::fabs(t.scale[0]), std::fabs(t.scale[1]), std::fabs(t.scale[2])};
  b.half = {std::fabs(c.size[0]) * sc.x, std::fabs(c.size[1]) * sc.y, std::fabs(c.size[2]) * sc.z};
  b.radius = std::fabs(c.size[0]) * std::max({sc.x, sc.y, sc.z});
  b.scale = sc;
  if (b.shape == ColliderShape::Capsule) {
    b.radius = std::fabs(c.size[0]) * std::max(sc.x, sc.z);
    b.half_len = std::fabs(c.size[1]) * sc.y;
  } else if (b.shape == ColliderShape::Mesh) {
    if (c.mesh >= meshes.size() || !meshes[c.mesh]) return false;
    b.mesh = meshes[c.mesh].get();
    const PhysicsMeshData& md = *b.mesh;
    b.mesh_center = {(md.lo[0] + md.hi[0]) * 0.5f, (md.lo[1] + md.hi[1]) * 0.5f, (md.lo[2] + md.hi[2]) * 0.5f};
    b.half = {(md.hi[0] - md.lo[0]) * 0.5f * sc.x, (md.hi[1] - md.lo[1]) * 0.5f * sc.y, (md.hi[2] - md.lo[2]) * 0.5f * sc.z};
  }
  b.layer = c.layer;
  b.mask = c.mask;
  b.trigger = c.trigger != 0;
  b.local_offset = {c.offset[0] * sc.x, c.offset[1] * sc.y, c.offset[2] * sc.z};
  if (b.shape == ColliderShape::Hull) {
    if (c.mesh >= hulls.size()) return false;
    const float sv[3] = {sc.x, sc.y, sc.z};
    const bool unit = std::fabs(sc.x - 1) < 1e-6f && std::fabs(sc.y - 1) < 1e-6f && std::fabs(sc.z - 1) < 1e-6f;
    b.hull = unit ? hulls[c.mesh] : std::make_shared<const HullGeom>(scale_hull(*hulls[c.mesh], sv));
    b.local_offset += v3(b.hull->centroid);  // the hull's centre of mass is the body's reference point
    b.radius = b.hull->radius;
  }
  if (b.shape == ColliderShape::Compound) {
    if (c.mesh >= compounds.size()) return false;
    const CompoundData& cd = *compounds[c.mesh];
    const float sv[3] = {sc.x, sc.y, sc.z};
    const bool unit = std::fabs(sc.x - 1) < 1e-6f && std::fabs(sc.y - 1) < 1e-6f && std::fabs(sc.z - 1) < 1e-6f;
    auto inst = std::make_shared<Body::CompoundInst>();
    float wsum = 0;
    for (float w : cd.weights) wsum += w;
    std::vector<float> frac;
    V3 com;
    for (size_t k = 0; k < cd.parts.size(); ++k) {
      inst->hulls.push_back(unit ? cd.parts[k] : std::make_shared<const HullGeom>(scale_hull(*cd.parts[k], sv)));
      frac.push_back(cd.weights[k] / wsum);
      com += v3(inst->hulls.back()->centroid) * frac.back();
    }
    double T[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};  // inertia tensor for unit mass
    for (size_t k = 0; k < cd.parts.size(); ++k) {
      const HullGeom& h = *inst->hulls[k];
      const V3 d = v3(h.centroid) - com;
      inst->off.push_back(d);
      const float dv[3] = {d.x, d.y, d.z};
      const double scale_k = frac[k] / double(h.volume);
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
          double own = 0;
          for (int a = 0; a < 3; ++a) own += double(h.principal[a]) * double(h.axes[a * 3 + i]) * double(h.axes[a * 3 + j]);
          T[i][j] += scale_k * own + frac[k] * ((i == j ? double(dot(d, d)) : 0.0) - double(dv[i]) * double(dv[j]));
        }
    }
    float tm[9];
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) tm[i * 3 + j] = float(T[i][j]);
    principal_axes(tm, inst->vals, inst->axes);
    b.comp = inst;
    b.kids = std::make_shared<std::vector<Body>>(inst->hulls.size());
    for (size_t k = 0; k < inst->hulls.size(); ++k) {
      Body& kid = (*b.kids)[k];
      kid.e = e;
      kid.shape = ColliderShape::Hull;
      kid.hull = inst->hulls[k];
    }
    b.local_offset += com;
  }
  b.pos = v3(t.position) + mul(b.R, b.local_offset);
  update_derived(b);
  return true;
}

inline void tangents(V3 n, V3& t1, V3& t2) {
  t1 = std::fabs(n.x) >= 0.57735f ? V3{n.y, -n.x, 0} : V3{0, n.z, -n.y};
  t1 = norm(t1);
  t2 = cross(n, t1);
}


struct Contact {
  V3 p;
  float depth = 0;
  V3 rA, rB;
  float n_mass = 0, t1_mass = 0, t2_mass = 0;
  float bias = 0;
  float jn = 0, j1 = 0, j2 = 0;
  bool toi = false;  // still out of reach this step: no impulses, the body is stopped at the impact point instead
};
// Solver jacobians of one contact per direction (0 = normal, 1, 2 = tangents): r x d on each side and the same rotated by the inverse
// inertia, so a row costs a few dot products and axpys instead of cross products and 3x3 products every iteration. Kept in a side array
// (indexed by Manifold::jac + contact) so manifolds stay small while they are produced, sorted and copied.
struct ContactJac { V3 raxd[3], rbxd[3], Iraxd[3], Irbxd[3]; };
struct Manifold {
  int jac = 0;  // first ContactJac of this manifold
  int a = 0, b = 0;
  uint64_t key = 0, pair = 0;
  V3 n, t1, t2;  // n: from a to b
  float e = 0, mu = 0;
  int count = 0;
  Contact c[4];
  float roll[2] = {0, 0};  // accumulated rolling-resistance impulses
};

inline void add_contact(Manifold& m, V3 p, float depth) {
  if (m.count < 4) { m.c[m.count].p = p; m.c[m.count].depth = depth; ++m.count; }
}

// ---- narrowphase ----------------------------------------------------------------------------------------------------
bool sphere_sphere(const Body& A, const Body& B, Manifold& m) {
  V3 d = B.pos - A.pos;
  const float dist = len(d), r = A.radius + B.radius;
  if (dist >= r + g_mg) return false;
  m.n = dist > 1e-6f ? d * (1.f / dist) : V3{0, 1, 0};
  const float depth = r - dist;
  add_contact(m, A.pos + m.n * (A.radius - depth * 0.5f), depth);
  return true;
}

// A box, B sphere. Normal from the box to the sphere.
bool box_sphere(const Body& A, const Body& B, Manifold& m) {
  const V3 c = mul_t(A.R, B.pos - A.pos);
  const V3 h = A.half;
  V3 cl = {std::clamp(c.x, -h.x, h.x), std::clamp(c.y, -h.y, h.y), std::clamp(c.z, -h.z, h.z)};
  V3 diff = c - cl;
  const float d2 = dot(diff, diff);
  if (d2 > (B.radius + g_mg) * (B.radius + g_mg)) return false;
  V3 nl;
  float depth;
  if (d2 > 1e-10f) {
    const float dist = std::sqrt(d2);
    nl = diff * (1.f / dist);
    depth = B.radius - dist;
  } else {  // centre inside the box: leave through the nearest face
    float best = 1e30f;
    int axis = 0;
    for (int i = 0; i < 3; ++i) {
      const float pen = at(h, i) - std::fabs(at(c, i));
      if (pen < best) { best = pen; axis = i; }
    }
    const float s = at(c, axis) >= 0 ? 1.f : -1.f;
    nl = axis == 0 ? V3{s, 0, 0} : axis == 1 ? V3{0, s, 0} : V3{0, 0, s};
    cl = c;
    (axis == 0 ? cl.x : axis == 1 ? cl.y : cl.z) = s * at(h, axis);
    depth = B.radius + best;
  }
  m.n = mul(A.R, nl);
  add_contact(m, A.pos + mul(A.R, cl), depth);
  return true;
}

// Clips `poly` (n points) against the side planes of the reference face (axis `ri` of `ref`, outward normal nr), keeps the points not
// above the face (plus the margin), and adds up to 4 of them as contacts (depth = distance below the face).
bool clip_poly_face(const Body& ref, int ri, V3 nr, V3* poly_in, int n, Manifold& m) {
  std::array<V3, 16> poly, tmp;
  for (int i = 0; i < n; ++i) poly[i] = poly_in[i];
  for (int side = 1; side <= 2 && n > 0; ++side) {
    const int ax = (ri + side) % 3;
    for (int sg = -1; sg <= 1; sg += 2) {
      const V3 pn = ref.R.c[ax] * float(sg);
      const float off = at(ref.half, ax) + dot(ref.pos, pn);  // plane: dot(x, pn) = off
      float dist[16];
      for (int i = 0; i < n; ++i) dist[i] = dot(poly[i], pn) - off;
      int cnt = 0;
      for (int i = 0; i < n; ++i) {
        const int i2 = i + 1 == n ? 0 : i + 1;
        const float da = dist[i], db = dist[i2];
        if (da <= 0) tmp[cnt++] = poly[i];
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) tmp[cnt++] = poly[i] + (poly[i2] - poly[i]) * (da / (da - db));
        if (cnt >= 14) break;
      }
      n = cnt;
      for (int i = 0; i < n; ++i) poly[i] = tmp[i];
      if (n == 0) break;
    }
  }
  const V3 refc = ref.pos + nr * at(ref.half, ri);
  struct P { V3 p; float depth; };
  std::array<P, 16> pts;
  int pc = 0;
  for (int i = 0; i < n; ++i) {
    const float sep = dot(poly[i] - refc, nr);
    if (sep <= g_mg) pts[pc++] = {poly[i] - nr * (sep * 0.5f), -sep};
  }
  if (pc == 0) return false;
  // keep at most 4: deepest, farthest from it, then the two that span the largest area
  int pick[4], np = 0;
  if (pc <= 4) {
    for (int i = 0; i < pc; ++i) pick[np++] = i;
  } else {
    int a = 0;
    for (int i = 1; i < pc; ++i) if (pts[i].depth > pts[a].depth) a = i;
    int b = a;
    float bd = -1;
    for (int i = 0; i < pc; ++i) { const float d = dot(pts[i].p - pts[a].p, pts[i].p - pts[a].p); if (d > bd) { bd = d; b = i; } }
    int c = -1, d4 = -1;
    float cmax = 0, dmax = 0;
    for (int i = 0; i < pc; ++i) {
      if (i == a || i == b) continue;
      const float area = dot(cross(pts[b].p - pts[a].p, pts[i].p - pts[a].p), nr);
      if (area > cmax) { cmax = area; c = i; }
      if (-area > dmax) { dmax = -area; d4 = i; }
    }
    pick[np++] = a;
    if (b != a) pick[np++] = b;
    if (c >= 0) pick[np++] = c;
    if (d4 >= 0) pick[np++] = d4;
  }
  for (int i = 0; i < np; ++i) add_contact(m, pts[pick[i]].p, pts[pick[i]].depth);
  return true;
}

// The incident face of `inc` (the one most anti-parallel to nr) clipped against the reference face of `ref`.
void clip_face(const Body& ref, int ri, V3 nr, const Body& inc, Manifold& m, bool) {
  int ii = 0;
  float best = -1;
  for (int i = 0; i < 3; ++i) {
    const float d = std::fabs(dot(inc.R.c[i], nr));
    if (d > best) { best = d; ii = i; }
  }
  const float s = dot(inc.R.c[ii], nr) > 0 ? -1.f : 1.f;
  const int j = (ii + 1) % 3, k = (ii + 2) % 3;
  const V3 fc = inc.pos + inc.R.c[ii] * (s * at(inc.half, ii));
  const V3 uj = inc.R.c[j] * at(inc.half, j), uk = inc.R.c[k] * at(inc.half, k);
  V3 poly[4] = {fc + uj + uk, fc - uj + uk, fc - uj - uk, fc + uj - uk};
  clip_poly_face(ref, ri, nr, poly, 4, m);
}

bool box_box(const Body& A, const Body& B, Manifold& m) {
  const V3 d = B.pos - A.pos;
  float face_pen = 1e30f, edge_pen = 1e30f;
  int face_axis = -1, edge_i = -1, edge_j = -1;  // face_axis 0..2 = A's, 3..5 = B's
  V3 face_n, edge_n;
  // All 15 axes in A's frame without building any vector: C[i][j] = a_i . b_j, t_i = d . a_i (Gottschalk's OBB test), so an axis costs a
  // handful of multiplies. Penetrations are in world units, as for the normalised axes: pen = (ra + rb - |t . L|) / |L|.
  float C[3][3], AC[3][3], ti[3], tj[3];
  const float ha[3] = {A.half.x, A.half.y, A.half.z}, hb[3] = {B.half.x, B.half.y, B.half.z};
  for (int i = 0; i < 3; ++i) {
    ti[i] = dot(d, A.R.c[i]);
    tj[i] = dot(d, B.R.c[i]);
    for (int j = 0; j < 3; ++j) { C[i][j] = dot(A.R.c[i], B.R.c[j]); AC[i][j] = std::fabs(C[i][j]); }
  }
  for (int i = 0; i < 3; ++i) {  // faces of A, then of B
    const float pen = ha[i] + hb[0] * AC[i][0] + hb[1] * AC[i][1] + hb[2] * AC[i][2] - std::fabs(ti[i]);
    if (pen < -g_mg) return false;
    if (pen < face_pen) { face_pen = pen; face_axis = i; face_n = ti[i] >= 0 ? A.R.c[i] : -A.R.c[i]; }
  }
  for (int j = 0; j < 3; ++j) {
    const float pen = hb[j] + ha[0] * AC[0][j] + ha[1] * AC[1][j] + ha[2] * AC[2][j] - std::fabs(tj[j]);
    if (pen < -g_mg) return false;
    if (pen < face_pen) { face_pen = pen; face_axis = 3 + j; face_n = tj[j] >= 0 ? B.R.c[j] : -B.R.c[j]; }
  }
  for (int i = 0; i < 3; ++i) {
    const int i1 = (i + 1) % 3, i2 = (i + 2) % 3;
    for (int j = 0; j < 3; ++j) {
      const float l2 = 1.f - C[i][j] * C[i][j];
      if (l2 < 1e-8f) continue;  // (parallel edges: |a x b| < 1e-4)
      const int j1 = (j + 1) % 3, j2 = (j + 2) % 3;
      const float il = 1.f / std::sqrt(l2);
      const float proj = ti[i2] * C[i1][j] - ti[i1] * C[i2][j];  // d . (a_i x b_j)
      const float ra = ha[i1] * AC[i2][j] + ha[i2] * AC[i1][j], rb = hb[j1] * AC[i][j2] + hb[j2] * AC[i][j1];
      const float pen = (ra + rb - std::fabs(proj)) * il;
      if (pen < -g_mg) return false;
      if (pen < edge_pen) {
        edge_pen = pen; edge_i = i; edge_j = j;
        const V3 L = cross(A.R.c[i], B.R.c[j]) * il;
        edge_n = proj >= 0 ? L : -L;
      }
    }
  }
  const bool use_edge = edge_i >= 0 && edge_pen * 0.95f - 0.002f > 0 && edge_pen < face_pen * 0.95f - 0.002f;
  if (!use_edge) {
    m.n = face_n;
    if (face_axis < 3) clip_face(A, face_axis, face_n, B, m, true);
    else clip_face(B, face_axis - 3, -face_n, A, m, false);
    return m.count > 0;
  }
  m.n = edge_n;
  V3 pa = A.pos, pb = B.pos;
  for (int k = 0; k < 3; ++k) {
    if (k != edge_i) pa += A.R.c[k] * ((dot(A.R.c[k], edge_n) >= 0 ? 1.f : -1.f) * at(A.half, k));
    if (k != edge_j) pb += B.R.c[k] * ((dot(B.R.c[k], edge_n) >= 0 ? -1.f : 1.f) * at(B.half, k));
  }
  // closest points between the infinite lines pa + s*ua and pb + t*ub
  const V3 ua = A.R.c[edge_i], ub = B.R.c[edge_j], r = pa - pb;
  const float a = 1, b = dot(ua, ub), c = dot(ub, ub), e = dot(ua, r), f = dot(ub, r);
  const float den = a * c - b * b;
  const float s = den > 1e-8f ? (b * f - c * e) / den : 0.f;
  const float t = (b * s + f) / c;
  const V3 qa = pa + ua * s, qb = pb + ub * t;
  add_contact(m, (qa + qb) * 0.5f, edge_pen);
  return true;
}

// ---- capsules --------------------------------------------------------------------------------------------------------
void closest_seg_seg(V3 p1, V3 q1, V3 p2, V3 q2, float& s, float& t) {  // Ericson, Real-Time Collision Detection 5.1.9
  const V3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
  const float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r);
  const float eps = 1e-10f;
  if (a <= eps && e <= eps) { s = t = 0; return; }
  if (a <= eps) { s = 0; t = std::clamp(f / e, 0.f, 1.f); return; }
  const float c = dot(d1, r);
  if (e <= eps) { t = 0; s = std::clamp(-c / a, 0.f, 1.f); return; }
  const float b = dot(d1, d2), denom = a * e - b * b;
  s = denom > 1e-12f ? std::clamp((b * f - c * e) / denom, 0.f, 1.f) : 0.f;
  t = (b * s + f) / e;
  if (t < 0) { t = 0; s = std::clamp(-c / a, 0.f, 1.f); }
  else if (t > 1) { t = 1; s = std::clamp((b - c) / a, 0.f, 1.f); }
}

bool capsule_capsule(const Body& A, const Body& B, Manifold& m) {  // also sphere-capsule (a sphere is a capsule of zero length)
  const V3 ax = A.R.c[1], bx = B.R.c[1];
  const V3 a0 = A.pos - ax * A.half_len, a1 = A.pos + ax * A.half_len, b0 = B.pos - bx * B.half_len, b1 = B.pos + bx * B.half_len;
  float s, t;
  closest_seg_seg(a0, a1, b0, b1, s, t);
  const V3 qa = a0 + (a1 - a0) * s, qb = b0 + (b1 - b0) * t;
  const V3 d = qb - qa;
  const float dist = len(d), R = A.radius + B.radius;
  if (dist >= R + g_mg) return false;
  V3 n;
  if (dist > 1e-6f) n = d * (1.f / dist);
  else {
    const V3 c = cross(ax, bx);
    if (len(c) > 1e-4f) n = norm(c);
    else { V3 t1, t2; tangents(ax, t1, t2); n = t1; }
  }
  m.n = n;
  const float depth = R - dist;
  if (A.half_len > 1e-4f && B.half_len > 1e-4f && len(cross(ax, bx)) < 0.03f) {
    // parallel: two contacts at the ends of the overlap of the two segments
    const float sb0 = dot(b0 - A.pos, ax), sb1 = dot(b1 - A.pos, ax);
    const float olo = std::max(-A.half_len, std::min(sb0, sb1)), ohi = std::min(A.half_len, std::max(sb0, sb1));
    if (ohi - olo > 1e-4f) {
      for (const float sv : {olo, ohi}) {
        const V3 pa = A.pos + ax * sv;
        const float tb = std::clamp(dot(pa - B.pos, bx), -B.half_len, B.half_len);
        const V3 pb = B.pos + bx * tb;
        const float dd = len(pb - pa);
        if (dd < R + g_mg) add_contact(m, pa + n * (A.radius - (R - dd) * 0.5f), R - dd);
      }
      return m.count > 0;
    }
  }
  add_contact(m, qa + n * (A.radius - depth * 0.5f), depth);
  return true;
}

// Closest feature of a convex obstacle to a point: surface point `p`, outward normal `n` (from the obstacle towards the point) and the
// signed distance (negative inside).
struct Probe { V3 n, p; float dist; };

Probe probe_box(const Body& B, V3 q) {
  const V3 c = mul_t(B.R, q - B.pos), h = B.half;
  V3 cl = {std::clamp(c.x, -h.x, h.x), std::clamp(c.y, -h.y, h.y), std::clamp(c.z, -h.z, h.z)};
  const V3 diff = c - cl;
  const float d2 = dot(diff, diff);
  Probe r;
  if (d2 > 1e-10f) {
    const float d = std::sqrt(d2);
    r.n = mul(B.R, diff * (1.f / d));
    r.p = B.pos + mul(B.R, cl);
    r.dist = d;
    return r;
  }
  float best = 1e30f;
  int axis = 0;
  for (int i = 0; i < 3; ++i) {
    const float pen = at(h, i) - std::fabs(at(c, i));
    if (pen < best) { best = pen; axis = i; }
  }
  const float sg = at(c, axis) >= 0 ? 1.f : -1.f;
  V3 nl = axis == 0 ? V3{sg, 0, 0} : axis == 1 ? V3{0, sg, 0} : V3{0, 0, sg};
  cl = c;
  (axis == 0 ? cl.x : axis == 1 ? cl.y : cl.z) = sg * at(h, axis);
  r.n = mul(B.R, nl);
  r.p = B.pos + mul(B.R, cl);
  r.dist = -best;
  return r;
}

V3 closest_point_triangle(V3 p, V3 a, V3 b, V3 c) {  // Ericson 5.1.5
  const V3 ab = b - a, ac = c - a, ap = p - a;
  const float d1 = dot(ab, ap), d2 = dot(ac, ap);
  if (d1 <= 0 && d2 <= 0) return a;
  const V3 bp = p - b;
  const float d3 = dot(ab, bp), d4 = dot(ac, bp);
  if (d3 >= 0 && d4 <= d3) return b;
  const float vc = d1 * d4 - d3 * d2;
  if (vc <= 0 && d1 >= 0 && d3 <= 0) return a + ab * (d1 / (d1 - d3));
  const V3 cp = p - c;
  const float d5 = dot(ab, cp), d6 = dot(ac, cp);
  if (d6 >= 0 && d5 <= d6) return c;
  const float vb = d5 * d2 - d1 * d6;
  if (vb <= 0 && d2 >= 0 && d6 <= 0) return a + ac * (d2 / (d2 - d6));
  const float va = d3 * d6 - d5 * d4;
  if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
  const float denom = 1.f / (va + vb + vc);
  return a + ab * (vb * denom) + ac * (vc * denom);
}

Probe probe_tri(V3 a, V3 b, V3 c, V3 N, V3 q) {
  Probe r;
  r.p = closest_point_triangle(q, a, b, c);
  const V3 d = q - r.p;
  r.dist = len(d);
  r.n = r.dist > 1e-6f ? d * (1.f / r.dist) : N;
  return r;
}

// Capsule (or sphere) against a convex obstacle described by `probe`: the signed distance along the capsule's segment is convex, so a
// ternary search finds the closest point; the segment ends add contacts when the capsule lies along a flat face. m.n points from the
// obstacle towards the capsule.
template <class P>
bool capsule_probe(const Body& C, P&& probe, Manifold& m) {
  const V3 ax = C.R.c[1];
  const V3 p0 = C.pos - ax * C.half_len, p1 = C.pos + ax * C.half_len;
  auto at_t = [&](float t) { return p0 + (p1 - p0) * t; };
  float ts = 0.5f;
  if (C.half_len > 1e-6f) {
    float lo = 0, hi = 1;
    for (int i = 0; i < 24; ++i) {
      const float m1 = lo + (hi - lo) / 3.f, m2 = hi - (hi - lo) / 3.f;
      if (probe(at_t(m1)).dist < probe(at_t(m2)).dist) hi = m2; else lo = m1;
    }
    ts = 0.5f * (lo + hi);
  }
  const Probe best = probe(at_t(ts));
  if (best.dist >= C.radius + g_mg) return false;
  m.n = best.n;
  add_contact(m, best.p, C.radius - best.dist);
  if (C.half_len > 1e-6f) {
    for (const float t : {0.f, 1.f}) {
      if (std::fabs(t - ts) < 0.02f) continue;
      const Probe pr = probe(at_t(t));
      if (pr.dist < C.radius + g_mg && dot(pr.n, best.n) > 0.9f) add_contact(m, pr.p, C.radius - pr.dist);
    }
  }
  return true;
}


// ---- convex hulls ----------------------------------------------------------------------------------------------------------
// A hull (or a box treated as one) in world space.
struct WHull {
  const HullGeom* g = nullptr;
  std::vector<V3> v, n;
  std::vector<float> d;
  V3 centre;
  void set(const HullGeom& geom, V3 pos, const M3& R, V3 vscale = {1, 1, 1}) {
    g = &geom;
    centre = pos;
    const size_t nv = geom.vertex_count(), nf = geom.face_count();
    v.resize(nv);
    n.resize(nf);
    d.resize(nf);
    for (size_t i = 0; i < nv; ++i) v[i] = pos + mul(R, V3{geom.v[i * 3] * vscale.x, geom.v[i * 3 + 1] * vscale.y, geom.v[i * 3 + 2] * vscale.z});
    for (size_t f = 0; f < nf; ++f) {
      n[f] = mul(R, V3{geom.fn[f * 3], geom.fn[f * 3 + 1], geom.fn[f * 3 + 2]});
      d[f] = dot(n[f], v[geom.fidx[geom.fstart[f]]]);
    }
  }
  int face_verts(int f) const { return int(g->fstart[f + 1] - g->fstart[f]); }
  V3 fv(int f, int i) const { return v[g->fidx[g->fstart[f] + uint32_t(i)]]; }
};

void set_whull(WHull& w, const Body& b) {
  if (b.shape == ColliderShape::Hull) w.set(*b.hull, b.pos, b.R);
  else w.set(unit_box_hull(), b.pos, b.R, b.half);
}

struct CP { V3 p; float depth; };

// Keeps at most 4 contact points: the deepest, the one farthest from it, then the two that span the largest area on either side.
void add_reduced(std::vector<CP>& pts, V3 n, Manifold& m) {
  const int pc = int(pts.size());
  if (pc <= 4) { for (const CP& c : pts) add_contact(m, c.p, c.depth); return; }
  int a = 0;
  for (int i = 1; i < pc; ++i) if (pts[i].depth > pts[a].depth) a = i;
  int b = a;
  float bd = -1;
  for (int i = 0; i < pc; ++i) { const float dd = dot(pts[i].p - pts[a].p, pts[i].p - pts[a].p); if (dd > bd) { bd = dd; b = i; } }
  int c = -1, d4 = -1;
  float cmax = 0, dmax = 0;
  for (int i = 0; i < pc; ++i) {
    if (i == a || i == b) continue;
    const float area = dot(cross(pts[b].p - pts[a].p, pts[i].p - pts[a].p), n);
    if (area > cmax) { cmax = area; c = i; }
    if (-area > dmax) { dmax = -area; d4 = i; }
  }
  add_contact(m, pts[a].p, pts[a].depth);
  if (b != a) add_contact(m, pts[b].p, pts[b].depth);
  if (c >= 0) add_contact(m, pts[c].p, pts[c].depth);
  if (d4 >= 0) add_contact(m, pts[d4].p, pts[d4].depth);
}

// Clips `poly` against the side planes of face f of `ref` and adds the points that are not above the face (plus the margin) as contacts
// (depth = distance below the face plane). Returns false when nothing is left.
bool clip_to_hull_face(const WHull& ref, int f, std::vector<V3> poly, Manifold& m) {
  const V3 nr = ref.n[f];
  const int nvert = ref.face_verts(f);
  std::vector<V3> tmp;
  for (int i = 0; i < nvert && !poly.empty(); ++i) {
    const V3 p0 = ref.fv(f, i), p1 = ref.fv(f, (i + 1) % nvert);
    const V3 out = norm(cross(p1 - p0, nr));
    tmp.clear();
    const size_t np = poly.size();
    for (size_t k = 0; k < np; ++k) {
      const V3 a = poly[k], b = poly[(k + 1) % np];
      const float da = dot(a - p0, out), db = dot(b - p0, out);
      if (da <= 0) tmp.push_back(a);
      if ((da < 0 && db > 0) || (da > 0 && db < 0)) tmp.push_back(a + (b - a) * (da / (da - db)));
    }
    poly.swap(tmp);
  }
  std::vector<CP> pts;
  for (const V3& p : poly) {
    const float sep = dot(nr, p) - ref.d[f];
    if (sep <= g_mg) pts.push_back({p - nr * (sep * 0.5f), -sep});
  }
  if (pts.empty()) return false;
  add_reduced(pts, nr, m);
  return true;
}

// Arc intersection test on the Gauss map: do edge (a1,a2) of the first hull and edge (b1,b2) of the second form a face of their Minkowski
// difference (i.e. can their cross product be a separating axis)?
bool minkowski_face(V3 a1, V3 a2, V3 b1, V3 b2) {
  const V3 c = -b1, dd = -b2;
  const V3 b_x_a = cross(a2, a1), d_x_c = cross(dd, c);
  const float cba = dot(c, b_x_a), dba = dot(dd, b_x_a), adc = dot(a1, d_x_c), bdc = dot(a2, d_x_c);
  return cba * dba < 0 && adc * bdc < 0 && cba * bdc > 0;
}

// SAT between two convex polyhedra with face clipping. The normal points from A to B.
bool hull_hull(const WHull& A, const WHull& B, Manifold& m) {
  auto face_query = [](const WHull& P, const WHull& Q, float& best, int& bf) {
    best = -1e30f;
    bf = -1;
    for (size_t f = 0; f < P.n.size(); ++f) {
      float lo = 1e30f;
      for (const V3& q : Q.v) lo = std::min(lo, dot(P.n[f], q) - P.d[f]);
      if (lo > best) { best = lo; bf = int(f); }
      if (best > g_mg) return;
    }
  };
  float sa, sb;
  int fa, fb;
  face_query(A, B, sa, fa);
  if (sa > g_mg) return false;
  face_query(B, A, sb, fb);
  if (sb > g_mg) return false;
  // edges
  float se = -1e30f;
  int ea = -1, eb = -1;
  V3 eaxis;
  const V3 dc = B.centre - A.centre;
  for (size_t i = 0; i < A.g->edges.size(); ++i) {
    const HullGeom::Edge& x = A.g->edges[i];
    if (x.f1 < 0) continue;
    const V3 a0 = A.v[x.a], da = A.v[x.b] - a0;
    for (size_t j = 0; j < B.g->edges.size(); ++j) {
      const HullGeom::Edge& y = B.g->edges[j];
      if (y.f1 < 0) continue;
      if (!minkowski_face(A.n[x.f0], A.n[x.f1], B.n[y.f0], B.n[y.f1])) continue;
      const V3 b0 = B.v[y.a], db = B.v[y.b] - b0;
      V3 ax = cross(da, db);
      const float l = len(ax);
      if (l < 1e-5f * len(da) * len(db)) continue;
      ax = ax * (1.f / l);
      if (dot(ax, dc) < 0) ax = -ax;
      float amax = -1e30f, bmin = 1e30f;  // the true separation along the axis (the pruning above is only a filter)
      for (const V3& q : A.v) amax = std::max(amax, dot(ax, q));
      for (const V3& q : B.v) bmin = std::min(bmin, dot(ax, q));
      const float sep = bmin - amax;
      if (sep > g_mg) return false;
      if (sep > se) { se = sep; ea = int(i); eb = int(j); eaxis = ax; }
    }
  }
  const float tol = 0.002f;
  const bool use_b = sb > sa + tol;
  const float face_sep = use_b ? sb : sa;
  if (ea >= 0 && se > face_sep + tol) {
    const HullGeom::Edge &x = A.g->edges[size_t(ea)], &y = B.g->edges[size_t(eb)];
    float s, t;
    closest_seg_seg(A.v[x.a], A.v[x.b], B.v[y.a], B.v[y.b], s, t);
    const V3 qa = A.v[x.a] + (A.v[x.b] - A.v[x.a]) * s, qb = B.v[y.a] + (B.v[y.b] - B.v[y.a]) * t;
    m.n = eaxis;
    add_contact(m, (qa + qb) * 0.5f, -se);
    return true;
  }
  const WHull& R = use_b ? B : A;
  const WHull& I = use_b ? A : B;
  const int rf = use_b ? fb : fa;
  const V3 nr = R.n[rf];
  int ig = 0;
  float bdot = 1e30f;
  for (size_t g = 0; g < I.n.size(); ++g) { const float dd = dot(I.n[g], nr); if (dd < bdot) { bdot = dd; ig = int(g); } }
  std::vector<V3> poly;
  for (int i = 0; i < I.face_verts(ig); ++i) poly.push_back(I.fv(ig, i));
  m.n = use_b ? -nr : nr;
  if (clip_to_hull_face(R, rf, poly, m)) return true;
  // clipping left nothing (grazing): the incident vertex deepest below the reference face
  V3 bp = I.v[0];
  float bs = 1e30f;
  for (const V3& q : I.v) { const float sp = dot(nr, q) - R.d[rf]; if (sp < bs) { bs = sp; bp = q; } }
  add_contact(m, bp, -bs);
  return true;
}

// Closest point of a convex polyhedron to q (signed distance: negative inside).
Probe probe_hull(const WHull& H, V3 q) {
  Probe r;
  float maxs = -1e30f;
  int bf = 0;
  for (size_t f = 0; f < H.n.size(); ++f) {
    const float s = dot(H.n[f], q) - H.d[f];
    if (s > maxs) { maxs = s; bf = int(f); }
  }
  if (maxs <= 0) {
    r.n = H.n[bf];
    r.p = q - H.n[bf] * maxs;
    r.dist = maxs;
    return r;
  }
  float best = 1e30f;
  V3 bp = q;
  for (size_t f = 0; f < H.n.size(); ++f) {
    if (dot(H.n[f], q) - H.d[f] <= 0) continue;
    const int nv = H.face_verts(int(f));
    const V3 p0 = H.fv(int(f), 0);
    for (int i = 1; i + 1 < nv; ++i) {
      const V3 cp = closest_point_triangle(q, p0, H.fv(int(f), i), H.fv(int(f), i + 1));
      const float dd = dot(q - cp, q - cp);
      if (dd < best) { best = dd; bp = cp; }
    }
  }
  r.p = bp;
  r.dist = std::sqrt(best);
  r.n = r.dist > 1e-6f ? (q - bp) * (1.f / r.dist) : H.n[bf];
  return r;
}

bool collide_hull(const Body& A, const Body& B, Manifold& m) {
  thread_local WHull wa, wb;
  const bool a_poly = A.shape == ColliderShape::Hull || A.shape == ColliderShape::Box;
  const bool b_poly = B.shape == ColliderShape::Hull || B.shape == ColliderShape::Box;
  if (a_poly && b_poly) {
    set_whull(wa, A);
    set_whull(wb, B);
    return hull_hull(wa, wb, m);
  }
  const Body& poly = a_poly ? A : B;
  const Body& round = a_poly ? B : A;
  set_whull(wa, poly);
  const bool hit = capsule_probe(round, [&](V3 q) { return probe_hull(wa, q); }, m);
  if (!hit) return false;
  if (!a_poly) m.n = -m.n;
  return true;
}

bool box_triangle(const Body& X, V3 a, V3 b, V3 c, Manifold& m);  // defined below

bool collide(const Body& A, const Body& B, Manifold& m) {
  if (A.shape == ColliderShape::Hull || B.shape == ColliderShape::Hull) return collide_hull(A, B, m);
  const bool a_box = A.shape == ColliderShape::Box, b_box = B.shape == ColliderShape::Box;
  const bool a_sph = A.shape == ColliderShape::Sphere, b_sph = B.shape == ColliderShape::Sphere;
  if (a_box && b_box) return box_box(A, B, m);
  if (a_sph && b_sph) return sphere_sphere(A, B, m);
  if (!a_box && !b_box) return capsule_capsule(A, B, m);
  // box against a round shape (sphere or capsule): the normal is wanted from the box to the round shape
  const Body& box = a_box ? A : B;
  const Body& round = a_box ? B : A;
  bool hit;
  if (round.shape == ColliderShape::Sphere) hit = a_box ? box_sphere(A, B, m) : box_sphere(B, A, m);
  else hit = capsule_probe(round, [&](V3 q) { return probe_box(box, q); }, m);
  if (!hit) return false;
  if (!a_box) m.n = -m.n;
  return true;
}

// ---- triangle meshes ---------------------------------------------------------------------------------------------------
inline V3 mesh_vertex(const PhysicsMeshData& md, uint32_t i) { return {md.v[i * 3], md.v[i * 3 + 1], md.v[i * 3 + 2]}; }

// The (local-space) corners of triangle `tri`. A heightfield's triangles are the two halves of each cell, split along the diagonal (i,j)-(i+1,j+1):
// half 0 = (i,j) (i,j+1) (i+1,j+1), half 1 = (i,j) (i+1,j+1) (i+1,j); both counter-clockwise seen from +Y.
inline void mesh_tri(const PhysicsMeshData& md, uint32_t tri, V3& a, V3& b, V3& c) {
  if (md.hf) {
    const terrain::Heightfield& hf = *md.hf;
    const uint32_t cell = tri >> 1, cw = hf.width() - 1, i = cell % cw, j = cell / cw;
    const float x0 = float(i) * hf.cell(), x1 = x0 + hf.cell(), z0 = float(j) * hf.cell(), z1 = z0 + hf.cell();
    const V3 p00{x0, hf.at(i, j), z0}, p10{x1, hf.at(i + 1, j), z0}, p01{x0, hf.at(i, j + 1), z1}, p11{x1, hf.at(i + 1, j + 1), z1};
    if (tri & 1) { a = p00; b = p11; c = p10; } else { a = p00; b = p01; c = p11; }
    return;
  }
  a = mesh_vertex(md, md.idx[tri * 3]);
  b = mesh_vertex(md, md.idx[tri * 3 + 1]);
  c = mesh_vertex(md, md.idx[tri * 3 + 2]);
}

template <class F>
void mesh_query(const PhysicsMeshData& md, V3 lo, V3 hi, F&& fn) {
  if (md.hf) {  // the cells under the box whose height range overlaps it
    const terrain::Heightfield& hf = *md.hf;
    if (!hf.valid() || hi.x < 0.f || hi.z < 0.f || lo.x > hf.extent_x() || lo.z > hf.extent_z()) return;
    const float inv = 1.f / hf.cell();
    const uint32_t i0 = uint32_t(std::clamp(std::floor(lo.x * inv), 0.f, float(hf.width() - 2))), i1 = uint32_t(std::clamp(std::floor(hi.x * inv), 0.f, float(hf.width() - 2)));
    const uint32_t j0 = uint32_t(std::clamp(std::floor(lo.z * inv), 0.f, float(hf.height() - 2))), j1 = uint32_t(std::clamp(std::floor(hi.z * inv), 0.f, float(hf.height() - 2)));
    for (uint32_t j = j0; j <= j1; ++j)
      for (uint32_t i = i0; i <= i1; ++i) {
        const float h00 = hf.at(i, j), h10 = hf.at(i + 1, j), h01 = hf.at(i, j + 1), h11 = hf.at(i + 1, j + 1);
        if (std::max({h00, h10, h01, h11}) < lo.y || std::min({h00, h10, h01, h11}) > hi.y) continue;
        const uint32_t cell = j * (hf.width() - 1) + i;
        fn(cell * 2);
        fn(cell * 2 + 1);
      }
    return;
  }
  if (md.nodes.empty()) return;
  int stack[96];
  int sp = 0;
  stack[sp++] = 0;
  while (sp > 0) {
    const PhysicsMeshData::Node& n = md.nodes[size_t(stack[--sp])];
    if (n.lo[0] > hi.x || n.hi[0] < lo.x || n.lo[1] > hi.y || n.hi[1] < lo.y || n.lo[2] > hi.z || n.hi[2] < lo.z) continue;
    if (n.left < 0) {
      for (uint32_t t = n.first; t < n.first + n.count; ++t) fn(t);
    } else if (sp < 94) {
      stack[sp++] = n.right;
      stack[sp++] = n.left;
    }
  }
}

// Box against one (world-space) triangle by SAT; m.n points from the triangle towards the box.
bool box_triangle(const Body& X, V3 a, V3 b, V3 c, Manifold& m) {
  const V3 N0 = norm(cross(b - a, c - a));
  const V3 edges[3] = {b - a, c - b, a - c};
  float best_face = 1e30f, best_edge = 1e30f;
  int face_axis = -1, edge_i = -1, edge_j = -1;
  V3 face_n, edge_n;
  auto test = [&](V3 L, float& pen, V3& out) {
    float boxc = dot(X.pos, L);
    const float boxr = at(X.half, 0) * std::fabs(dot(X.R.c[0], L)) + at(X.half, 1) * std::fabs(dot(X.R.c[1], L)) + at(X.half, 2) * std::fabs(dot(X.R.c[2], L));
    float mn = std::min({dot(a, L), dot(b, L), dot(c, L)}), mx = std::max({dot(a, L), dot(b, L), dot(c, L)});
    if (boxc < 0.5f * (mn + mx)) { L = -L; boxc = -boxc; const float t = mn; mn = -mx; mx = -t; }
    pen = mx - (boxc - boxr);
    out = L;
    return pen >= -g_mg;
  };
  float pen;
  V3 L;
  if (!test(N0, pen, L)) return false;
  best_face = pen; face_axis = 0; face_n = L;
  const V3 plane_n = L;  // the triangle's normal pointing at the box
  const float pen_n = pen;
  for (int k = 0; k < 3; ++k) {
    if (!test(X.R.c[k], pen, L)) return false;
    if (pen < best_face - 1e-4f) { best_face = pen; face_axis = 1 + k; face_n = L; }  // (ties go to the triangle normal)
  }
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      V3 E = cross(edges[i], X.R.c[j]);
      const float l = len(E);
      if (l < 1e-4f * len(edges[i])) continue;
      E = E * (1.f / l);
      if (!test(E, pen, L)) return false;
      if (pen < best_edge) { best_edge = pen; edge_i = i; edge_j = j; edge_n = L; }
    }
  // An edge-edge normal is only trusted when it leans out of the triangle's plane: near-horizontal edge normals appear when the box merely
  // grazes the border of a triangle and would deflect a body sliding over the seams of a flat mesh ("ghost" contacts).
  // A triangle is a thin sheet, not a solid: a box resting on (or sliding over) it only ever feels the plane normal, however little of the
  // box overlaps the triangle sideways. So when the penetration along that normal is shallow, the triangle's normal wins outright.
  const float min_half = std::min({X.half.x, X.half.y, X.half.z});
  if (pen_n < 0.5f * min_half) { face_axis = 0; face_n = plane_n; best_face = pen_n; }
  const bool use_edge = pen_n >= 0.5f * min_half && edge_i >= 0 && best_edge < best_face * 0.9f - 0.002f && dot(edge_n, plane_n) > 0.25f;
  if (use_edge) {
    m.n = edge_n;
    V3 pb = X.pos;
    for (int k = 0; k < 3; ++k)
      if (k != edge_j) pb += X.R.c[k] * ((dot(X.R.c[k], edge_n) >= 0 ? -1.f : 1.f) * at(X.half, k));
    const V3 tv[3] = {a, b, c};
    const V3 e0 = tv[edge_i], e1 = tv[(edge_i + 1) % 3];
    const V3 d0 = X.R.c[edge_j] * at(X.half, edge_j);
    float s, t;
    closest_seg_seg(e0, e1, pb - d0, pb + d0, s, t);
    const V3 qa = e0 + (e1 - e0) * s, qb = (pb - d0) + d0 * (2.f * t);
    add_contact(m, (qa + qb) * 0.5f, std::max(best_edge, 0.f));
    return true;
  }
  m.n = face_n;
  // contacts from the box corners that are below the triangle plane and over the triangle
  auto corner_contacts = [&]() {
    const float da = dot(a, face_n);
    struct C { V3 p; float depth; };
    C found[8];
    int nf = 0;
    for (int sx = -1; sx <= 1; sx += 2)
      for (int sy = -1; sy <= 1; sy += 2)
        for (int sz = -1; sz <= 1; sz += 2) {
          const V3 v = X.pos + X.R.c[0] * (sx * X.half.x) + X.R.c[1] * (sy * X.half.y) + X.R.c[2] * (sz * X.half.z);
          const float d = dot(v, face_n) - da;
          if (d > g_mg) continue;
          const V3 pp = v - face_n * d;
          const float tol = -0.01f;
          if (dot(cross(b - a, pp - a), N0) * (dot(face_n, N0) >= 0 ? 1.f : -1.f) < tol * len(b - a) ||
              dot(cross(c - b, pp - b), N0) * (dot(face_n, N0) >= 0 ? 1.f : -1.f) < tol * len(c - b) ||
              dot(cross(a - c, pp - c), N0) * (dot(face_n, N0) >= 0 ? 1.f : -1.f) < tol * len(a - c)) continue;
          found[nf++] = {v - face_n * (d * 0.5f), -d};
        }
    for (int i = 0; i < nf && m.count < 4; ++i) {  // at most 4: the deepest first
      int bi = i;
      for (int k = i + 1; k < nf; ++k) if (found[k].depth > found[bi].depth) bi = k;
      std::swap(found[i], found[bi]);
      add_contact(m, found[i].p, found[i].depth);
    }
    return nf > 0;
  };
  V3 poly[3] = {a, b, c};
  if (face_axis == 0) {
    if (corner_contacts()) return true;
    // no corner is over the triangle (it pokes into a face or an edge of the box): clip the triangle against the most aligned box face
    int k = 0;
    float bd = -1;
    for (int i = 0; i < 3; ++i) { const float d = std::fabs(dot(X.R.c[i], face_n)); if (d > bd) { bd = d; k = i; } }
    const V3 nr = X.R.c[k] * (dot(X.R.c[k], face_n) > 0 ? -1.f : 1.f);
    return clip_poly_face(X, k, nr, poly, 3, m);
  }
  if (clip_poly_face(X, face_axis - 1, -face_n, poly, 3, m)) return true;
  if (corner_contacts()) return true;  // (the triangle covers the whole box face, so clipping left nothing)
  // fallback: the triangle vertex deepest below the box face
  const V3 tv[3] = {a, b, c};
  int bi = 0;
  float bdp = -1e30f;
  for (int i = 0; i < 3; ++i) { const float depth = dot(X.pos - tv[i], face_n); if (depth > bdp) { bdp = depth; bi = i; } }
  add_contact(m, tv[bi], std::max(best_face, 0.f));
  return true;
}

// Convex hull against one (world-space) triangle by SAT (same rules as box_triangle); m.n points from the triangle towards the hull.
bool hull_triangle(const Body& X, V3 a, V3 b, V3 c, Manifold& m) {
  thread_local WHull H;
  H.set(*X.hull, X.pos, X.R);
  const V3 N0 = norm(cross(b - a, c - a));
  const V3 tv[3] = {a, b, c};
  const V3 edges[3] = {b - a, c - b, a - c};
  auto test = [&](V3 L, float& pen, V3& out) {
    float hmn = 1e30f, hmx = -1e30f;
    for (const V3& v : H.v) { const float d = dot(L, v); hmn = std::min(hmn, d); hmx = std::max(hmx, d); }
    float mn = std::min({dot(a, L), dot(b, L), dot(c, L)}), mx = std::max({dot(a, L), dot(b, L), dot(c, L)});
    if (dot(H.centre, L) < 0.5f * (mn + mx)) { L = -L; const float t = hmn; hmn = -hmx; hmx = -t; const float u = mn; mn = -mx; mx = -u; }
    pen = mx - hmn;
    out = L;
    return pen >= -g_mg;
  };
  float pen;
  V3 L;
  if (!test(N0, pen, L)) return false;
  float best_face = pen;
  int face_axis = 0;
  V3 face_n = L;
  const V3 plane_n = L;
  const float pen_n = pen;
  for (size_t f = 0; f < H.n.size(); ++f) {
    if (!test(H.n[f], pen, L)) return false;
    if (pen < best_face - 1e-4f) { best_face = pen; face_axis = 1 + int(f); face_n = L; }
  }
  float best_edge = 1e30f;
  int edge_i = -1, edge_j = -1;
  V3 edge_n;
  for (size_t j = 0; j < X.hull->edges.size(); ++j) {
    const HullGeom::Edge& he = X.hull->edges[j];
    const V3 hd = H.v[he.b] - H.v[he.a];
    for (int i = 0; i < 3; ++i) {
      V3 E = cross(edges[i], hd);
      const float l = len(E);
      if (l < 1e-4f * len(edges[i]) * len(hd)) continue;
      E = E * (1.f / l);
      if (!test(E, pen, L)) return false;
      if (pen < best_edge) { best_edge = pen; edge_i = i; edge_j = int(j); edge_n = L; }
    }
  }
  const float inr = X.hull->inradius;
  if (pen_n < 0.5f * inr) { face_axis = 0; face_n = plane_n; best_face = pen_n; }  // thin sheet: a shallow hit on the plane means the plane normal
  const bool use_edge = pen_n >= 0.5f * inr && edge_i >= 0 && best_edge < best_face * 0.9f - 0.002f && dot(edge_n, plane_n) > 0.25f;
  if (use_edge) {
    const HullGeom::Edge& he = X.hull->edges[size_t(edge_j)];
    float s, t;
    closest_seg_seg(tv[edge_i], tv[(edge_i + 1) % 3], H.v[he.a], H.v[he.b], s, t);
    const V3 qa = tv[edge_i] + edges[edge_i] * s, qb = H.v[he.a] + (H.v[he.b] - H.v[he.a]) * t;
    m.n = edge_n;
    add_contact(m, (qa + qb) * 0.5f, std::max(best_edge, 0.f));
    return true;
  }
  m.n = face_n;
  const float sgn = dot(face_n, N0) >= 0 ? 1.f : -1.f;
  auto corner_contacts = [&]() {
    const float da = dot(a, face_n);
    std::vector<CP> found;
    for (const V3& v : H.v) {
      const float d = dot(v, face_n) - da;
      if (d > g_mg) continue;
      const V3 pp = v - face_n * d;
      const float tol = -0.01f;
      if (dot(cross(b - a, pp - a), N0) * sgn < tol * len(b - a) || dot(cross(c - b, pp - b), N0) * sgn < tol * len(c - b) ||
          dot(cross(a - c, pp - c), N0) * sgn < tol * len(a - c)) continue;
      found.push_back({v - face_n * (d * 0.5f), -d});
    }
    if (found.empty()) return false;
    add_reduced(found, face_n, m);
    return true;
  };
  const std::vector<V3> poly = {a, b, c};
  if (face_axis == 0) {
    if (corner_contacts()) return true;
    int k = 0;  // no vertex is over the triangle: clip it against the hull face that faces it most
    float bd = 1e30f;
    for (size_t f = 0; f < H.n.size(); ++f) { const float d = dot(H.n[f], face_n); if (d < bd) { bd = d; k = int(f); } }
    return clip_to_hull_face(H, k, poly, m);
  }
  if (clip_to_hull_face(H, face_axis - 1, poly, m)) return true;
  if (corner_contacts()) return true;
  int bi = 0;
  float bdp = -1e30f;
  for (int i = 0; i < 3; ++i) { const float depth = dot(H.centre - tv[i], face_n); if (depth > bdp) { bdp = depth; bi = i; } }
  add_contact(m, tv[bi], std::max(best_face, 0.f));
  return true;
}

// Collides a (non-mesh) body X with every triangle of mesh body M near it. For each touched triangle one manifold is appended to `out`
// together with the triangle index; the normal points from the triangle towards X.
void collide_mesh(const Body& M, const Body& X, std::vector<std::pair<uint32_t, Manifold>>& out) {
  const PhysicsMeshData& md = *M.mesh;
  // X's AABB in the mesh's local frame
  V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
  const V3 inv_s = {M.scale.x > 1e-9f ? 1.f / M.scale.x : 0.f, M.scale.y > 1e-9f ? 1.f / M.scale.y : 0.f, M.scale.z > 1e-9f ? 1.f / M.scale.z : 0.f};
  for (int i = 0; i < 8; ++i) {
    const V3 corner = {(i & 1) ? X.hi.x : X.lo.x, (i & 2) ? X.hi.y : X.lo.y, (i & 4) ? X.hi.z : X.lo.z};
    const V3 l = mul_t(M.R, corner - M.pos);
    const V3 ls = {l.x * inv_s.x, l.y * inv_s.y, l.z * inv_s.z};
    lo = {std::min(lo.x, ls.x), std::min(lo.y, ls.y), std::min(lo.z, ls.z)};
    hi = {std::max(hi.x, ls.x), std::max(hi.y, ls.y), std::max(hi.z, ls.z)};
  }
  const float slack = g_mg * 2;
  lo = lo - V3{slack, slack, slack};
  hi = hi + V3{slack, slack, slack};
  auto world = [&](V3 v) { return M.pos + mul(M.R, V3{v.x * M.scale.x, v.y * M.scale.y, v.z * M.scale.z}); };
  mesh_query(md, lo, hi, [&](uint32_t tri) {
    V3 la, lb, lc;
    mesh_tri(md, tri, la, lb, lc);
    const V3 a = world(la), b = world(lb), c = world(lc);
    const V3 N = cross(b - a, c - a);
    if (dot(N, N) < 1e-16f) return;
    const V3 Nn = norm(N);
    Manifold m;
    bool hit;
    if (X.shape == ColliderShape::Box) hit = box_triangle(X, a, b, c, m);
    else if (X.shape == ColliderShape::Hull) hit = hull_triangle(X, a, b, c, m);
    else hit = capsule_probe(X, [&](V3 q) { return probe_tri(a, b, c, Nn, q); }, m);
    if (hit && m.count > 0) out.push_back({tri, m});
  });
}

}  // namespace

// ---- simulation -------------------------------------------------------------------------------------------------------
void PhysicsWorld::update(World& world, float dt) {
  accumulator_ += std::max(dt, 0.f);
  int steps = int(accumulator_ / settings.fixed_dt);
  if (steps > settings.max_steps) {
    steps = settings.max_steps;
    accumulator_ = 0;
  } else {
    accumulator_ -= float(steps) * settings.fixed_dt;
  }
  if (steps > 0) run(world, settings.fixed_dt, steps);
  else trig_events_.clear();   // a frame without a step reports nothing new (not the previous step's events again)
}

void PhysicsWorld::step(World& world, float dt) { run(world, dt, 1); }

namespace {

// Bounding-volume hierarchy over the world-space boxes of bodies (median split on the longest axis of the centres, leaves of up to 4).
struct AabbTree {
  struct Node { V3 lo, hi; int left = -1, right = -1, first = 0, count = 0; };
  struct Item { int id; V3 lo, hi; };
  std::vector<Node> nodes;
  std::vector<Item> items;
  std::vector<Item> sig;  // the items as built, in order: lets a tree be reused while its bodies have not moved
  bool matches(const std::vector<Body>& bodies, const std::vector<int>& ids) const {
    if (sig.size() != ids.size()) return false;
    for (size_t k = 0; k < ids.size(); ++k) {
      const Body& b = bodies[size_t(ids[k])];
      const Item& it = sig[k];
      if (it.id != ids[k] || it.lo.x != b.lo.x || it.lo.y != b.lo.y || it.lo.z != b.lo.z || it.hi.x != b.hi.x || it.hi.y != b.hi.y || it.hi.z != b.hi.z) return false;
    }
    return true;
  }
  void build(const std::vector<Body>& bodies, const std::vector<int>& ids) {
    nodes.clear();
    items.clear();
    for (int i : ids) items.push_back({i, bodies[size_t(i)].lo, bodies[size_t(i)].hi});
    sig = items;
    if (!items.empty()) build_range(0, int(items.size()));
  }
  int build_range(int first, int count) {
    const int ni = int(nodes.size());
    nodes.emplace_back();
    V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f}, clo = lo, chi = hi;
    for (int k = first; k < first + count; ++k) {
      const Item& b = items[size_t(k)];
      lo = {std::min(lo.x, b.lo.x), std::min(lo.y, b.lo.y), std::min(lo.z, b.lo.z)};
      hi = {std::max(hi.x, b.hi.x), std::max(hi.y, b.hi.y), std::max(hi.z, b.hi.z)};
      const V3 c = (b.lo + b.hi) * 0.5f;
      clo = {std::min(clo.x, c.x), std::min(clo.y, c.y), std::min(clo.z, c.z)};
      chi = {std::max(chi.x, c.x), std::max(chi.y, c.y), std::max(chi.z, c.z)};
    }
    nodes[size_t(ni)].lo = lo;
    nodes[size_t(ni)].hi = hi;
    if (count <= 4) { nodes[size_t(ni)].first = first; nodes[size_t(ni)].count = count; return ni; }
    const V3 ext = chi - clo;
    const int axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : ext.y >= ext.z ? 1 : 2;
    const int mid = count / 2;
    std::nth_element(items.begin() + first, items.begin() + first + mid, items.begin() + first + count,
                     [&](const Item& x, const Item& y) { return at(x.lo + x.hi, axis) < at(y.lo + y.hi, axis); });
    const int l = build_range(first, mid), r = build_range(first + mid, count - mid);
    nodes[size_t(ni)].left = l;
    nodes[size_t(ni)].right = r;
    return ni;
  }
  // Calls fn(id_a, id_b) once for every pair of items whose boxes overlap (dual-tree descent: far cheaper than one query per item).
  template <class F>
  void self_pairs(F&& fn) const {
    if (nodes.empty()) return;
    auto overlap = [](V3 alo, V3 ahi, V3 blo, V3 bhi) {
      return !(alo.x > bhi.x || ahi.x < blo.x || alo.y > bhi.y || ahi.y < blo.y || alo.z > bhi.z || ahi.z < blo.z);
    };
    auto volume = [](const Node& n) { const V3 e = n.hi - n.lo; return e.x * e.y * e.z; };
    std::vector<std::pair<int, int>> st;
    st.reserve(256);
    st.push_back({0, 0});
    while (!st.empty()) {
      const auto [ia, ib] = st.back();
      st.pop_back();
      const Node& A = nodes[size_t(ia)];
      if (ia == ib) {
        if (A.left < 0) {
          for (int k = A.first; k < A.first + A.count; ++k)
            for (int l = k + 1; l < A.first + A.count; ++l) {
              const Item &x = items[size_t(k)], &y = items[size_t(l)];
              if (overlap(x.lo, x.hi, y.lo, y.hi)) fn(x.id, y.id);
            }
        } else {
          st.push_back({A.left, A.left});
          st.push_back({A.right, A.right});
          st.push_back({A.left, A.right});
        }
        continue;
      }
      const Node& B = nodes[size_t(ib)];
      if (!overlap(A.lo, A.hi, B.lo, B.hi)) continue;
      if (A.left < 0 && B.left < 0) {
        for (int k = A.first; k < A.first + A.count; ++k) {
          const Item& x = items[size_t(k)];
          for (int l = B.first; l < B.first + B.count; ++l) {
            const Item& y = items[size_t(l)];
            if (overlap(x.lo, x.hi, y.lo, y.hi)) fn(x.id, y.id);
          }
        }
      } else if (A.left < 0 || (B.left >= 0 && volume(B) > volume(A))) {
        st.push_back({ia, B.left});
        st.push_back({ia, B.right});
      } else {
        st.push_back({A.left, ib});
        st.push_back({A.right, ib});
      }
    }
  }
  // Calls fn(body index) for every item whose box overlaps [lo, hi].
  template <class F>
  void query(V3 lo, V3 hi, F&& fn) const {
    if (nodes.empty()) return;
    int stack[128];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
      const Node& n = nodes[size_t(stack[--sp])];
      if (n.lo.x > hi.x || n.hi.x < lo.x || n.lo.y > hi.y || n.hi.y < lo.y || n.lo.z > hi.z || n.hi.z < lo.z) continue;
      if (n.left < 0) {
        for (int k = n.first; k < n.first + n.count; ++k) {
          const Item& it = items[size_t(k)];
          if (it.lo.x > hi.x || it.hi.x < lo.x || it.lo.y > hi.y || it.hi.y < lo.y || it.lo.z > hi.z || it.hi.z < lo.z) continue;
          fn(it.id);
        }
      } else if (sp < 126) {
        stack[sp++] = n.left;
        stack[sp++] = n.right;
      }
    }
  }
};

// Collides two bodies (either may be a compound; one may be a triangle mesh) and calls emit(manifold, sub) for every touching part pair; the
// normal points from A to B and `sub` identifies the part pair (0 when neither side is split up).
template <class F>
void collide_pair(const Body& A, const Body& B, F&& emit) {
  const bool a_mesh = A.shape == ColliderShape::Mesh, b_mesh = B.shape == ColliderShape::Mesh;
  if (a_mesh && b_mesh) return;
  auto parts = [](const Body& b, const Body*& first, size_t& n, bool& split) {
    split = b.shape == ColliderShape::Compound;
    first = split ? b.kids->data() : &b;
    n = split ? b.kids->size() : 1;
  };
  const Body *pa, *pb;
  size_t na, nb;
  bool sa, sb;
  parts(A, pa, na, sa);
  parts(B, pb, nb, sb);
  if (a_mesh || b_mesh) {
    const Body& M = a_mesh ? A : B;
    const Body* px = a_mesh ? pb : pa;
    const size_t nx = a_mesh ? nb : na;
    const bool split = a_mesh ? sb : sa;
    thread_local std::vector<std::pair<uint32_t, Manifold>> hits;
    for (size_t k = 0; k < nx; ++k) {
      hits.clear();
      collide_mesh(M, px[k], hits);
      for (auto& [tri, mm] : hits) {
        if (!a_mesh) mm.n = -mm.n;
        emit(mm, (uint64_t(tri) + 1) * 64 + (split ? k + 1 : 0));
      }
    }
    return;
  }
  for (size_t i = 0; i < na; ++i)
    for (size_t j = 0; j < nb; ++j) {
      const Body &x = pa[i], &y = pb[j];
      if (sa || sb) {
        if (x.lo.x > y.hi.x + g_mg || y.lo.x > x.hi.x + g_mg || x.lo.y > y.hi.y + g_mg || y.lo.y > x.hi.y + g_mg || x.lo.z > y.hi.z + g_mg || y.lo.z > x.hi.z + g_mg) continue;
      }
      Manifold m;
      if (!collide(x, y, m)) continue;
      emit(m, sa || sb ? (i + 1) * 1000 + (j + 1) : 0);
    }
}

inline bool is_active(const Body& b) {  // can push other bodies: awake dynamic or moving kinematic
  if (b.type == BodyType::Dynamic) return !b.asleep;
  if (b.type == BodyType::Kinematic) return b.moving;
  return false;
}

M3 mat_add(const M3& a, const M3& b) {
  M3 r;
  for (int i = 0; i < 3; ++i) r.c[i] = a.c[i] + b.c[i];
  return r;
}
bool invert3(const M3& m, M3* out) {
  const V3 c0 = m.c[0], c1 = m.c[1], c2 = m.c[2];
  const V3 r0 = cross(c1, c2), r1 = cross(c2, c0), r2 = cross(c0, c1);
  const float det = dot(c0, r0);
  if (std::fabs(det) < 1e-12f) return false;
  const float id = 1.f / det;
  // inverse rows are r0, r1, r2 (scaled); columns of the inverse:
  out->c[0] = {r0.x * id, r1.x * id, r2.x * id};
  out->c[1] = {r0.y * id, r1.y * id, r2.y * id};
  out->c[2] = {r0.z * id, r1.z * id, r2.z * id};
  return true;
}

struct JointRT {
  Entity je;
  Joint j;
  int a = 0, b = 0;  // body indices (the last body is the world)
  PhysicsWorld::JointImpulses acc;
  bool broken = false;
  // per-step
  V3 rA, rB, ua, ub, t1, t2, n;
  M3 Kinv;
  float err_ang[2] = {0, 0};
  V3 err_vec;      // fixed: orientation error
  V3 err_lin;
  float theta = 0, dist_c = 0, k_dist = 0, gamma = 0, bias_d = 0;
  float lim_mass = 0, ang_mass[2] = {0, 0}, lin_mass[2] = {0, 0};
  float slide = 0;  // slider: translation along the axis relative to the initial pose
  float phi = 0, twist_mass = 0;  // cone: twist angle about the axis and its effective mass
  V3 uA, uB, gA, gB;  // pulley: unit vectors from the pulley points to the anchors
  float pul_c = 0, pul_k = 0;  // pulley: rope excess (length - rest) and effective mass inverse
  M3 Kang;
  bool kang_ok = false;
  V3 gdir[6];  // six-dof: world direction, position (metres / radians) and effective mass of each linear (0-2) and angular (3-5) row
  float gc[6] = {}, gm[6] = {}, gs[6] = {}, gb[6] = {};  // + soft-spring gamma and bias per row
};

}  // namespace

void PhysicsWorld::run(World& world, float dt, int steps) {
  if (wake_all_) {  // the ground moved (update_heightfield): every sleeping body may be resting on something that is no longer there
    wake_all_ = false;
    world.each<RigidBody>([](Entity, RigidBody& rb) { rb.sleeping = 0; rb.sleep_time = 0; });
    sleepers_.clear();
  }
  // ---- gather (collect entities first: component access is not allowed while iterating) ----
  std::vector<Entity> ents;
  world.each<Transform, Collider>([&](Entity e, Transform&, Collider&) { ents.push_back(e); });
  std::vector<Body> bodies;
  bodies.reserve(ents.size() + 1);
  struct BodyMap {  // entity index -> body index (-1: none)
    std::vector<int> v;
    void set(uint32_t i, int b) { if (i >= v.size()) v.resize(size_t(i) * 2 + 16, -1); v[i] = b; }
    int get(uint32_t i) const { return i < v.size() ? v[i] : -1; }
  } body_of;
  const ComponentId rb_id = world.component<RigidBody>(), tr_id = world.component<Transform>(), col_id = world.component<Collider>();
  for (Entity e : ents) {
    const Transform& tr = *static_cast<const Transform*>(world.get_raw(e, tr_id));
    Body b;
    if (!make_body(b, e, tr, *static_cast<const Collider*>(world.get_raw(e, col_id)), meshes_, hulls_, compounds_)) continue;  // mesh collider with an unknown mesh id
    if (e.index < poses_.size() && poses_[e.index].valid) {
      const Pose& po = poses_[e.index];
      const float dq = std::fabs(po.q[0] * tr.rotation[0] + po.q[1] * tr.rotation[1] + po.q[2] * tr.rotation[2] + po.q[3] * tr.rotation[3]);
      b.moved = std::fabs(po.p[0] - tr.position[0]) + std::fabs(po.p[1] - tr.position[1]) + std::fabs(po.p[2] - tr.position[2]) > 1e-5f || dq < 0.9999999f;
    }
    if (world.has_raw(e, rb_id)) {
      RigidBody& rb = *static_cast<RigidBody*>(world.get_raw(e, rb_id));
      b.has_rb = true;
      b.type = rb.type == uint32_t(BodyType::Dynamic) ? BodyType::Dynamic : rb.type == uint32_t(BodyType::Kinematic) ? BodyType::Kinematic : BodyType::Static;
      b.restitution = rb.restitution;
      b.friction = rb.friction;
      b.lin_damp = rb.linear_damping;
      b.ang_damp = rb.angular_damping;
      b.keep_awake = rb.keep_awake != 0;
      b.ccd = rb.ccd != 0;
      b.rolling = std::max(rb.rolling_resistance, 0.f);
      b.sleep_t = rb.sleep_time;
      if (b.type != BodyType::Static) { b.v = v3(rb.linear_velocity); b.w = v3(rb.angular_velocity); }
      if (b.type == BodyType::Dynamic && rb.mass > 1e-6f) {
        const float m = rb.mass;
        b.inv_m = 1.f / m;
        if (b.shape == ColliderShape::Sphere) {
          const float i = 0.4f * m * b.radius * b.radius;
          b.inv_I_local = {1.f / i, 1.f / i, 1.f / i};
        } else if (b.shape == ColliderShape::Hull) {
          const HullGeom& h = *b.hull;  // unit-density principal moments scale by mass / volume
          const float k = m / h.volume;
          b.inv_I_local = {1.f / (h.principal[0] * k), 1.f / (h.principal[1] * k), 1.f / (h.principal[2] * k)};
          for (int i = 0; i < 3; ++i) b.P.c[i] = {h.axes[i * 3], h.axes[i * 3 + 1], h.axes[i * 3 + 2]};
        } else if (b.shape == ColliderShape::Compound) {
          const auto& ci = *b.comp;
          b.inv_I_local = {1.f / (ci.vals[0] * m), 1.f / (ci.vals[1] * m), 1.f / (ci.vals[2] * m)};
          for (int i = 0; i < 3; ++i) b.P.c[i] = {ci.axes[i * 3], ci.axes[i * 3 + 1], ci.axes[i * 3 + 2]};
        } else if (b.shape == ColliderShape::Capsule) {
          // cylinder + two hemispheres, mass split by volume
          const float r = b.radius, h = b.half_len, L = 2 * h;
          const float vc = 3.14159265f * r * r * L, vh = 2.f / 3.f * 3.14159265f * r * r * r;
          const float mc = m * vc / (vc + 2 * vh), mh = m * 2 * vh / (vc + 2 * vh);
          const float iy = mc * r * r * 0.5f + mh * 0.4f * r * r;
          const float d = h + 3.f * r / 8.f;
          const float ix = mc * (r * r * 0.25f + L * L / 12.f) + mh * (83.f / 320.f * r * r + d * d);
          b.inv_I_local = {1.f / ix, 1.f / iy, 1.f / ix};
        } else {
          const V3 f = b.half * 2.f;
          b.inv_I_local = {12.f / (m * (f.y * f.y + f.z * f.z)), 12.f / (m * (f.x * f.x + f.z * f.z)), 12.f / (m * (f.x * f.x + f.y * f.y))};
        }
      } else if (b.type == BodyType::Dynamic) {
        b.type = BodyType::Static;  // zero mass: immovable
      }
      if (b.type == BodyType::Dynamic && b.shape == ColliderShape::Mesh) { b.type = BodyType::Static; b.inv_m = 0; }  // meshes cannot be dynamic
      b.real_inv_m = b.inv_m;
      if (b.type == BodyType::Dynamic && rb.sleeping) {
        const auto it = sleepers_.find(e.index);
        if (it != sleepers_.end()) { b.asleep = true; b.island = it->second.island; b.inv_m = 0; }
      }
      if (b.type == BodyType::Kinematic) b.moving = b.moved || dot(b.v, b.v) > 1e-12f || dot(b.w, b.w) > 1e-12f;
      update_derived(b);
    }
    body_of.set(e.index, int(bodies.size()));
    bodies.push_back(b);
  }
  const int nreal = int(bodies.size());
  {  // the world as a static body for joints
    Body wb;
    wb.type = BodyType::Static;
    bodies.push_back(wb);
  }
  auto wake_island = [&](uint32_t island) {
    for (Body& b : bodies) {
      if (b.asleep && b.island == island) {
        b.asleep = false;
        b.inv_m = b.real_inv_m;
        b.sleep_t = 0;
        update_derived(b);
        sleepers_.erase(b.e.index);
      }
    }
  };
  // sleepers that were disturbed since the last update: moved or pushed by the user, or a partner moved / disappeared
  std::vector<uint32_t> to_wake;
  for (const Body& b : bodies) {
    if (!b.asleep) continue;
    bool wake = b.moved || dot(b.v, b.v) > 1e-12f || dot(b.w, b.w) > 1e-12f;
    if (!wake) {
      const Sleeper& sl = sleepers_[b.e.index];
      for (uint32_t mi : sl.members) if (body_of.get(mi) < 0) { wake = true; break; }  // an island mate disappeared
      for (uint32_t pi : sl.partners) {
        if (wake) break;
        const int pj = body_of.get(pi);
        if (pj < 0) { wake = true; break; }
        const Body& p = bodies[size_t(pj)];
        if (p.moved || (p.type == BodyType::Kinematic && p.moving)) { wake = true; break; }
      }
    }
    if (wake) to_wake.push_back(b.island);
  }
  for (uint32_t isl : to_wake) wake_island(isl);

  // ---- joints ----
  std::vector<JointRT> joints;
  std::vector<std::pair<uint64_t, bool>> no_collide;  // sorted pair keys of connected bodies
  {
    std::vector<Entity> jes;
    world.each<Joint>([&](Entity e, Joint&) { jes.push_back(e); });
    for (Entity je : jes) {
      JointRT jr;
      jr.je = je;
      jr.j = *world.get<Joint>(je);
      auto find_body = [&](Entity e) { const int k = body_of.get(e.index); return k >= 0 && bodies[size_t(k)].e == e ? k : -1; };
      const int ia = jr.j.a.valid() ? find_body(jr.j.a) : nreal, ib = jr.j.b.valid() ? find_body(jr.j.b) : nreal;
      if (ia < 0 || ib < 0 || ia == ib) continue;  // endpoint missing: inactive
      jr.a = ia;
      jr.b = ib;
      Joint& j = jr.j;
      const Body &A = bodies[ia], &B = bodies[ib];
      if (!j.ready) {
        const V3 axa = norm(v3(j.axis_a));
        V3 ra, rbv;
        tangents(axa, ra, rbv);
        put(j.ref_b, mul_t(B.R, mul(A.R, ra)));
        const Quat ca = {-A.q.x, -A.q.y, -A.q.z, A.q.w};
        const Quat rel = qmul(ca, B.q);
        j.ref_rot[0] = rel.x; j.ref_rot[1] = rel.y; j.ref_rot[2] = rel.z; j.ref_rot[3] = rel.w;
        if (JointType(j.type) == JointType::Slider) {
          const V3 pa = A.pos + mul(A.R, v3(j.anchor_a) - A.local_offset), pb = B.pos + mul(B.R, v3(j.anchor_b) - B.local_offset);
          j.ref_b[0] = dot(pb - pa, mul(A.R, norm(v3(j.axis_a))));
        }
        if (j.rest_length <= 0 && JointType(j.type) == JointType::Pulley) {
          const V3 pa = A.pos + mul(A.R, v3(j.anchor_a) - A.local_offset), pb = B.pos + mul(B.R, v3(j.anchor_b) - B.local_offset);
          const float ratio = j.limit_max > 0 ? j.limit_max : 1.f;
          j.rest_length = len(pa - v3(j.axis_a)) + ratio * len(pb - v3(j.axis_b));
        } else if (j.rest_length <= 0) {
          const V3 pa = A.pos + mul(A.R, v3(j.anchor_a) - A.local_offset), pb = B.pos + mul(B.R, v3(j.anchor_b) - B.local_offset);
          j.rest_length = len(pb - pa);
        }
        j.ready = 1;
        *world.get<Joint>(je) = j;
      }
      if (const auto it = jprev_.find(je.index); it != jprev_.end()) jr.acc = it->second;
      joints.push_back(jr);
      if (!j.collide_connected && ia != nreal && ib != nreal) {
        const uint32_t x = std::min(bodies[ia].e.index, bodies[ib].e.index), y = std::max(bodies[ia].e.index, bodies[ib].e.index);
        no_collide.push_back({(uint64_t(x) << 32) | y, true});
      }
    }
    std::sort(no_collide.begin(), no_collide.end());
    // a sleeping body joined to an active one wakes together
    for (const JointRT& jr : joints) {
      const Body &A = bodies[jr.a], &B = bodies[jr.b];
      if (A.asleep && !B.asleep && B.type != BodyType::Static) wake_island(A.island);
      else if (B.asleep && !A.asleep && A.type != BodyType::Static) wake_island(B.island);
    }
  }
  auto connected = [&](uint32_t x, uint32_t y) {
    if (no_collide.empty()) return false;
    if (x > y) std::swap(x, y);
    return std::binary_search(no_collide.begin(), no_collide.end(), std::make_pair((uint64_t(x) << 32) | y, true));
  };

  const V3 g = v3(settings.gravity);
  std::unordered_map<uint64_t, ContactEvent> events;
  std::unordered_map<uint64_t, std::pair<Entity, Entity>> trig_seen;
  if (!bp_) bp_ = std::make_shared<AabbTree>();
  AabbTree& ptree = *static_cast<AabbTree*>(bp_.get());  // passive bodies (static, sleeping, resting kinematic); reused from update to update while they stay put
  std::vector<std::pair<int, int>> cand;
  PairCache next;
  for (int step = 0; step < steps; ++step) {
    for (int i = 0; i < nreal; ++i) {
      Body& b = bodies[i];
      if (b.type == BodyType::Dynamic && !b.asleep) {
        b.v += g * dt;
        b.v = b.v * std::max(0.f, 1.f - b.lin_damp * dt);
        b.w = b.w * std::max(0.f, 1.f - b.ang_damp * dt);
      }
    }
    // continuous collision detection: bodies flagged `ccd` look for contacts as far ahead as they move this step (speculative contacts; the
    // ones that are still out of reach are handled by stopping the body at the impact point, see `frac` below)
    for (int i = 0; i < nreal; ++i) {
      Body& b = bodies[i];
      b.margin = kMargin;
      if (b.ccd && b.type == BodyType::Dynamic && !b.asleep) {
        const float reach = (len(b.v) + len(b.w) * 0.5f * len(b.hi - b.lo)) * dt;
        if (reach > kMargin) {
          b.margin = kMargin + reach;
          b.lo = b.lo - V3{reach, reach, reach};
          b.hi = b.hi + V3{reach, reach, reach};
        }
      }
    }
    // broadphase: sweep along x; a pair needs at least one active body
    // two bounding-volume trees: bodies that can push others (awake dynamic, moving kinematic) and everything else; the passive one only
    // changes when something falls asleep or wakes up. Triggers are kept out of both and query them instead.
    std::vector<char> act(size_t(nreal), 0);
    std::vector<int> act_items, pass_items, trig_items;
    for (int i = 0; i < nreal; ++i) {
      if (bodies[i].trigger) { trig_items.push_back(i); continue; }
      act[size_t(i)] = is_active(bodies[i]) ? 1 : 0;
      (act[size_t(i)] ? act_items : pass_items).push_back(i);
    }
    if (!ptree.matches(bodies, pass_items)) ptree.build(bodies, pass_items);
    AabbTree atree;
    atree.build(bodies, act_items);
    std::vector<Manifold> ms;
    cand.clear();
    atree.self_pairs([&](int i, int j) { cand.push_back({i, j}); });
    if (!pass_items.empty())
      for (int i : act_items) ptree.query(bodies[i].lo, bodies[i].hi, [&](int j) { cand.push_back({i, j}); });
    for (auto& pr : cand) if (bodies[pr.first].e.index > bodies[pr.second].e.index) std::swap(pr.first, pr.second);
    std::sort(cand.begin(), cand.end());
    // sensors: report real overlaps with everything that passes the layer filter
    for (int t : trig_items) {
      const Body& Tr = bodies[t];
      if (Tr.shape == ColliderShape::Mesh) continue;
      auto check = [&](int o) {
        const Body& Ot = bodies[o];
        if (!((Tr.layer & Ot.mask) && (Ot.layer & Tr.mask))) return;
        g_mg = kMargin;
        bool hit = false;
        collide_pair(Tr, Ot, [&](Manifold& mm, uint64_t) { for (int k = 0; k < mm.count; ++k) if (mm.c[k].depth > 0) hit = true; });
        if (hit) trig_seen[(uint64_t(Tr.e.index) << 32) | Ot.e.index] = {Tr.e, Ot.e};
      };
      atree.query(Tr.lo, Tr.hi, check);
      ptree.query(Tr.lo, Tr.hi, check);
    }
    // narrowphase
    auto narrow = [&](size_t from, size_t to, std::vector<Manifold>& out) {
      for (size_t k = from; k < to; ++k) {
        const int ia = cand[k].first, ib = cand[k].second;
        const Body &A = bodies[size_t(ia)], &B = bodies[size_t(ib)];
        if (!((A.layer & B.mask) && (B.layer & A.mask))) continue;  // collision filtering
        if (!is_active(A) && !is_active(B)) continue;
        if (A.type != BodyType::Dynamic && B.type != BodyType::Dynamic) continue;
        if (connected(A.e.index, B.e.index)) continue;
        const uint64_t pair = (uint64_t(A.e.index) << 32) | B.e.index;
        g_mg = std::max(A.margin, B.margin);
        const float e_mix = std::max(A.restitution, B.restitution), mu_mix = std::sqrt(std::max(A.friction, 0.f) * std::max(B.friction, 0.f));
        collide_pair(A, B, [&](Manifold& mm, uint64_t sub) {
          mm.a = ia;
          mm.b = ib;
          mm.pair = pair;
          mm.key = sub == 0 ? pair : (pair * 0x9E3779B97F4A7C15ull) ^ (sub * 0xC2B2AE3D27D4EB4Full);
          mm.e = e_mix;
          mm.mu = mu_mix;
          tangents(mm.n, mm.t1, mm.t2);
          out.push_back(mm);
        });
      }
    };
    ms.reserve(cand.size());
    narrow(0, cand.size(), ms);
    // an active body touching a sleeper wakes its whole island
    for (int pass = 0; pass < 2; ++pass) {
      bool any = false;
      for (const Manifold& m : ms) {
        const Body &A = bodies[m.a], &B = bodies[m.b];
        if (A.asleep && is_active(B)) { wake_island(A.island); any = true; }
        else if (B.asleep && is_active(A)) { wake_island(B.island); any = true; }
      }
      if (!any) break;
    }
    // pre-step: effective masses, bias, warm start
    const float beta = 0.2f / dt, slop = 0.005f;
    std::vector<ContactJac> jac;
    {
      int n = 0;
      for (Manifold& m : ms) { m.jac = n; n += m.count; }
      jac.resize(size_t(n));
    }
    for (Manifold& m : ms) {
      Body &A = bodies[m.a], &B = bodies[m.b];
      if (A.inv_m == 0 && B.inv_m == 0) { m.count = 0; continue; }
      const PairImpulses* pit = prev_.find(m.key);
      for (int i = 0; i < m.count; ++i) {
        Contact& c = m.c[i];
        ContactJac& J = jac[size_t(m.jac + i)];
        c.rA = c.p - A.pos;
        c.rB = c.p - B.pos;
        const V3 dirs[3] = {m.n, m.t1, m.t2};
        float kinv[3];
        for (int d = 0; d < 3; ++d) {
          J.raxd[d] = cross(c.rA, dirs[d]);
          J.rbxd[d] = cross(c.rB, dirs[d]);
          J.Iraxd[d] = mul(A.inv_I, J.raxd[d]);
          J.Irbxd[d] = mul(B.inv_I, J.rbxd[d]);
          const float k = A.inv_m + B.inv_m + dot(J.raxd[d], J.Iraxd[d]) + dot(J.rbxd[d], J.Irbxd[d]);
          kinv[d] = k > 0 ? 1.f / k : 0.f;
        }
        c.n_mass = kinv[0];
        c.t1_mass = kinv[1];
        c.t2_mass = kinv[2];
        c.toi = c.depth < -kMargin * 1.0001f;
        if (c.toi) { c.n_mass = c.t1_mass = c.t2_mass = 0; c.bias = 0; continue; }
        const V3 dv = B.v + cross(B.w, c.rB) - A.v - cross(A.w, c.rA);
        const float vn = dot(dv, m.n);
        c.bias = c.depth < 0 ? c.depth / dt : std::min(beta * std::max(c.depth - slop, 0.f), 3.f);  // gap: may still close it
        if (vn < -1.f && (c.depth >= 0 || -vn * dt > -c.depth)) c.bias = std::max(c.bias, -m.e * vn);  // (a gap only bounces if it closes this step)
        if (pit) {
          for (int k = 0; k < pit->count; ++k) {
            if (len(v3(pit->pos[k]) - c.p) < 0.05f) {
              c.jn = pit->p[k][0];
              c.j1 = pit->p[k][1];
              c.j2 = pit->p[k][2];
              break;
            }
          }
        }
        const float lam[3] = {c.jn, c.j1, c.j2};
        for (int d = 0; d < 3; ++d) {
          A.v -= dirs[d] * (lam[d] * A.inv_m); A.w -= J.Iraxd[d] * lam[d];
          B.v += dirs[d] * (lam[d] * B.inv_m); B.w += J.Irbxd[d] * lam[d];
        }
      }
    }

    // joint pre-step
    auto apply_lin = [&](Body& A, Body& B, V3 rA, V3 rB, V3 P) {
      A.v -= P * A.inv_m; A.w -= mul(A.inv_I, cross(rA, P));
      B.v += P * B.inv_m; B.w += mul(B.inv_I, cross(rB, P));
    };
    auto apply_ang = [&](Body& A, Body& B, V3 L) { A.w -= mul(A.inv_I, L); B.w += mul(B.inv_I, L); };
    const float jbeta = 0.2f / dt;
    for (JointRT& jr : joints) {
      if (jr.broken) continue;
      Body &A = bodies[jr.a], &B = bodies[jr.b];
      const Joint& j = jr.j;
      jr.rA = mul(A.R, v3(j.anchor_a) - A.local_offset);
      jr.rB = mul(B.R, v3(j.anchor_b) - B.local_offset);
      const V3 pa = A.pos + jr.rA, pb = B.pos + jr.rB;
      jr.err_lin = pb - pa;
      const JointType type = JointType(j.type);
      jr.kang_ok = false;
      jr.ua = mul(A.R, norm(v3(j.axis_a)));
      jr.ub = mul(B.R, norm(v3(j.axis_b)));
      if (type == JointType::Ball || type == JointType::Hinge || type == JointType::Fixed || type == JointType::Cone) {
        M3 K;
        for (int i = 0; i < 3; ++i) {
          const V3 e = i == 0 ? V3{1, 0, 0} : i == 1 ? V3{0, 1, 0} : V3{0, 0, 1};
          K.c[i] = e * (A.inv_m + B.inv_m) + cross(mul(A.inv_I, cross(jr.rA, e)), jr.rA) + cross(mul(B.inv_I, cross(jr.rB, e)), jr.rB);
        }
        if (!invert3(K, &jr.Kinv)) jr.Kinv = M3{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
      }
      if (type == JointType::Hinge) {
        tangents(jr.ua, jr.t1, jr.t2);
        const V3 e = cross(jr.ua, jr.ub);
        jr.err_ang[0] = dot(e, jr.t1);
        jr.err_ang[1] = dot(e, jr.t2);
        auto amass = [&](V3 d) { const float k = dot(d, mul(A.inv_I, d)) + dot(d, mul(B.inv_I, d)); return k > 0 ? 1.f / k : 0.f; };
        jr.ang_mass[0] = amass(jr.t1);
        jr.ang_mass[1] = amass(jr.t2);
        jr.lim_mass = amass(jr.ua);
        V3 ra, rbv;
        tangents(norm(v3(j.axis_a)), ra, rbv);
        const V3 wa = mul(A.R, ra), wb = mul(B.R, v3(j.ref_b));
        jr.theta = std::atan2(dot(cross(wa, wb), jr.ua), dot(wa, wb));
      } else if (type == JointType::Cone) {
        const V3 w = cross(jr.ub, jr.ua);  // rotating b about this closes the swing angle
        const float sn = len(w);
        const float cs = std::clamp(dot(jr.ua, jr.ub), -1.f, 1.f);
        jr.theta = std::atan2(sn, cs);  // current swing angle
        jr.n = sn > 1e-5f ? w * (1.f / sn) : V3{0, 0, 0};
        const float k = dot(jr.n, mul(A.inv_I, jr.n)) + dot(jr.n, mul(B.inv_I, jr.n));
        jr.lim_mass = k > 0 ? 1.f / k : 0.f;
        if (j.limit_min > 0) {  // twist: B's rotation since the initial pose, in A's frame, split into swing * twist about the axis
          const Quat ca = {-A.q.x, -A.q.y, -A.q.z, A.q.w};
          const Quat r0c = {-j.ref_rot[0], -j.ref_rot[1], -j.ref_rot[2], j.ref_rot[3]};
          Quat R = qmul(qmul(ca, B.q), r0c);
          if (R.w < 0) R = {-R.x, -R.y, -R.z, -R.w};
          jr.phi = 2.f * std::atan2(dot(V3{R.x, R.y, R.z}, norm(v3(j.axis_a))), R.w);
          const float kt = dot(jr.ua, mul(A.inv_I, jr.ua)) + dot(jr.ua, mul(B.inv_I, jr.ua));
          jr.twist_mass = kt > 0 ? 1.f / kt : 0.f;
        }
      } else if (type == JointType::SixDof) {
        Quat R = qmul(qmul(Quat{-A.q.x, -A.q.y, -A.q.z, A.q.w}, B.q), Quat{-j.ref_rot[0], -j.ref_rot[1], -j.ref_rot[2], j.ref_rot[3]});
        if (R.w < 0) R = {-R.x, -R.y, -R.z, -R.w};
        const float th[3] = {2.f * R.x, 2.f * R.y, 2.f * R.z};
        const V3 d = pb - pa;
        for (int i = 0; i < 3; ++i) {
          const V3 e = i == 0 ? V3{1, 0, 0} : i == 1 ? V3{0, 1, 0} : V3{0, 0, 1};
          const V3 ax = mul(A.R, e);
          jr.gdir[i] = ax;
          jr.gc[i] = dot(ax, d);
          const V3 ra = cross(jr.rA, ax), rb = cross(jr.rB, ax);
          const float kl = A.inv_m + B.inv_m + dot(ra, mul(A.inv_I, ra)) + dot(rb, mul(B.inv_I, rb));
          jr.gm[i] = kl > 0 ? 1.f / kl : 0.f;
          jr.gdir[3 + i] = ax;
          jr.gc[3 + i] = th[i];
          const float ka = dot(ax, mul(A.inv_I, ax)) + dot(ax, mul(B.inv_I, ax));
          jr.gm[3 + i] = ka > 0 ? 1.f / ka : 0.f;
        }
        for (int r = 0; r < 6; ++r) {  // centering spring on every unlocked axis
          jr.gs[r] = jr.gb[r] = 0;
          const float range = r < 3 ? j.axis_a[r] : j.axis_b[r - 3];
          if (j.frequency <= 0 || range == 0 || jr.gm[r] <= 0) continue;
          const float omega = 6.2831853f * j.frequency, m = jr.gm[r];
          const float d = 2.f * m * j.damping_ratio * omega, kk = m * omega * omega;
          const float gamma = dt * (d + dt * kk);
          jr.gs[r] = gamma > 0 ? 1.f / gamma : 0.f;
          jr.gb[r] = jr.gc[r] * dt * kk * jr.gs[r];
        }
      } else if (type == JointType::Gear) {
        const float ratio = j.limit_max > 0 ? j.limit_max : 1.f;
        {  // angle error = what A turned about its axis + ratio * what B turned, measured from the orientations (so integration error and teleports count)
          float* pa = jr.acc.gear_qa; float* pb = jr.acc.gear_qb;
          if (pa[3] != 0.f || pa[0] != 0.f || pa[1] != 0.f || pa[2] != 0.f) {
            auto twist = [](const Quat& now, const float* prev, V3 axis) {
              const Quat d = qmul(now, Quat{-prev[0], -prev[1], -prev[2], prev[3]});
              const float s = dot(V3{d.x, d.y, d.z}, axis);
              return 2.f * std::atan2(s, std::fabs(d.w)) * (d.w < 0 ? -1.f : 1.f);
            };
            jr.acc.gear_c += twist(A.q, pa, jr.ua) + ratio * twist(B.q, pb, jr.ub);
          }
          pa[0] = A.q.x; pa[1] = A.q.y; pa[2] = A.q.z; pa[3] = A.q.w;
          pb[0] = B.q.x; pb[1] = B.q.y; pb[2] = B.q.z; pb[3] = B.q.w;
        }
        const float k = dot(jr.ua, mul(A.inv_I, jr.ua)) + ratio * ratio * dot(jr.ub, mul(B.inv_I, jr.ub));
        jr.twist_mass = k > 0 ? 1.f / k : 0.f;
      } else if (type == JointType::Pulley) {
        const V3 gA = v3(j.axis_a), gB = v3(j.axis_b), qa = pa - gA, qb = pb - gB;
        const float la = len(qa), lb = len(qb), ratio = j.limit_max > 0 ? j.limit_max : 1.f;
        jr.uA = la > 1e-6f ? qa * (1.f / la) : V3{0, 1, 0};
        jr.uB = lb > 1e-6f ? qb * (1.f / lb) : V3{0, 1, 0};
        jr.pul_c = la + ratio * lb - j.rest_length;
        const V3 ra = cross(jr.rA, jr.uA), rb = cross(jr.rB, jr.uB);
        const float k = A.inv_m + dot(ra, mul(A.inv_I, ra)) + ratio * ratio * (B.inv_m + dot(rb, mul(B.inv_I, rb)));
        jr.pul_k = k > 0 ? 1.f / k : 0.f;
      } else if (type == JointType::Fixed || type == JointType::Slider) {
        const Quat ref = {j.ref_rot[0], j.ref_rot[1], j.ref_rot[2], j.ref_rot[3]};
        const Quat target = qmul(A.q, ref);
        const Quat tc = {-target.x, -target.y, -target.z, target.w};
        Quat qe = qmul(B.q, tc);
        if (qe.w < 0) qe = {-qe.x, -qe.y, -qe.z, -qe.w};
        jr.err_vec = V3{qe.x, qe.y, qe.z} * 2.f;
        jr.Kang = mat_add(A.inv_I, B.inv_I);
        M3 kinv;
        jr.kang_ok = invert3(jr.Kang, &kinv);
        jr.Kang = kinv;
        if (type == JointType::Slider) {
          tangents(jr.ua, jr.t1, jr.t2);
          auto lmass = [&](V3 d) {
            const V3 ra = cross(jr.rA, d), rb = cross(jr.rB, d);
            const float k = A.inv_m + B.inv_m + dot(ra, mul(A.inv_I, ra)) + dot(rb, mul(B.inv_I, rb));
            return k > 0 ? 1.f / k : 0.f;
          };
          jr.lin_mass[0] = lmass(jr.t1);
          jr.lin_mass[1] = lmass(jr.t2);
          jr.lim_mass = lmass(jr.ua);
          jr.slide = dot(jr.err_lin, jr.ua) - j.ref_b[0];
        }
      } else if (type == JointType::Distance) {
        const float l = len(jr.err_lin);
        jr.n = l > 1e-6f ? jr.err_lin * (1.f / l) : V3{0, 1, 0};
        jr.dist_c = l - j.rest_length;
        const V3 ra = cross(jr.rA, jr.n), rb = cross(jr.rB, jr.n);
        float k = A.inv_m + B.inv_m + dot(ra, mul(A.inv_I, ra)) + dot(rb, mul(B.inv_I, rb));
        if (k <= 0) k = 1e-9f;
        jr.k_dist = k;
        if (j.frequency > 0) {
          const float omega = 6.2831853f * j.frequency, m = 1.f / k;
          const float d = 2.f * m * j.damping_ratio * omega, kk = m * omega * omega;
          float gamma = dt * (d + dt * kk);
          gamma = gamma > 0 ? 1.f / gamma : 0.f;
          jr.gamma = gamma;
          jr.bias_d = jr.dist_c * dt * kk * gamma;
        } else {
          jr.gamma = 0;
          jr.bias_d = jbeta * jr.dist_c;
        }
      }
      // warm start
      const V3 Pl = v3(jr.acc.p);
      if (type == JointType::Ball || type == JointType::Hinge || type == JointType::Fixed || type == JointType::Cone) apply_lin(A, B, jr.rA, jr.rB, Pl);
      if (type == JointType::Hinge) {
        apply_ang(A, B, jr.t1 * jr.acc.ang[0] + jr.t2 * jr.acc.ang[1] + jr.ua * (jr.acc.lim_lo + jr.acc.lim_hi + jr.acc.motor));
      } else if (type == JointType::Fixed) {
        apply_ang(A, B, v3(jr.acc.ang));
      } else if (type == JointType::Cone) {
        jr.acc.lim_lo = 0;  // (the swing axis changes from step to step, so the limit impulse is not warm started)
        if (j.limit_min > 0) apply_ang(A, B, jr.ua * (jr.acc.ang[0] + jr.acc.ang[1]));  // (the twist axis is stable)
      } else if (type == JointType::Slider) {
        apply_ang(A, B, v3(jr.acc.ang));
        apply_lin(A, B, jr.rA, jr.rB, jr.t1 * jr.acc.p[0] + jr.t2 * jr.acc.p[1] + jr.ua * (jr.acc.lim_lo + jr.acc.lim_hi + jr.acc.motor));
      } else if (type == JointType::Distance) {
        apply_lin(A, B, jr.rA, jr.rB, jr.n * jr.acc.dist);
      } else if (type == JointType::SixDof) {
        for (int r = 0; r < 6; ++r) {
          const V3 P = jr.gdir[r] * (jr.acc.six[r][0] + jr.acc.six[r][1] + jr.acc.six[r][2] + (r == int(j.limit_min) ? jr.acc.motor : 0.f));
          if (r < 3) apply_lin(A, B, jr.rA, jr.rB, P); else apply_ang(A, B, P);
        }
      } else if (type == JointType::Gear) {
        const float ratio = j.limit_max > 0 ? j.limit_max : 1.f;
        A.w += mul(A.inv_I, jr.ua * jr.acc.dist);
        B.w += mul(B.inv_I, jr.ub * (jr.acc.dist * ratio));
      } else if (type == JointType::Pulley) {
        const float ratio = j.limit_max > 0 ? j.limit_max : 1.f;
        const V3 PA = jr.uA * -jr.acc.dist, PB = jr.uB * (-jr.acc.dist * ratio);
        A.v += PA * A.inv_m; A.w += mul(A.inv_I, cross(jr.rA, PA));
        B.v += PB * B.inv_m; B.w += mul(B.inv_I, cross(jr.rB, PB));
      }
    }

    for (int it = 0; it < settings.iterations; ++it) {
      for (JointRT& jr : joints) {
        if (jr.broken) continue;
        Body &A = bodies[jr.a], &B = bodies[jr.b];
        const Joint& j = jr.j;
        const JointType type = JointType(j.type);
        if (type == JointType::SixDof && j.motor_torque > 0 && j.limit_min >= 0 && j.limit_min < 6) {  // motor on one axis; the rows below (limits) have the last word
          const int r = int(j.limit_min);
          const float range = r < 3 ? j.axis_a[r] : j.axis_b[r - 3];
          if (range != 0 && jr.gm[r] > 0) {
            const V3 dir = jr.gdir[r];
            const float cd = r < 3 ? dot(dir, B.v + cross(B.w, jr.rB) - A.v - cross(A.w, jr.rA)) : dot(dir, B.w - A.w);
            const float old = jr.acc.motor, maxi = j.motor_torque * dt;
            jr.acc.motor = std::clamp(old + (j.motor_speed - cd) * jr.gm[r], -maxi, maxi);
            const V3 P = dir * (jr.acc.motor - old);
            if (r < 3) apply_lin(A, B, jr.rA, jr.rB, P); else apply_ang(A, B, P);
          }
        }
        if (type == JointType::SixDof) {  // linear rows first, then angular (each is locked, limited to +-range, or free)
          for (int r = 0; r < 6; ++r) {
            const float range = r < 3 ? j.axis_a[r] : j.axis_b[r - 3];
            if (jr.gm[r] <= 0) continue;
            const V3 dir = jr.gdir[r];
            auto cdot = [&]() { return r < 3 ? dot(dir, B.v + cross(B.w, jr.rB) - A.v - cross(A.w, jr.rA)) : dot(dir, B.w - A.w); };
            auto apply = [&](float lam) { if (r < 3) apply_lin(A, B, jr.rA, jr.rB, dir * lam); else apply_ang(A, B, dir * lam); };
            float* acc = jr.acc.six[r];
            if (jr.gs[r] > 0) {  // spring: soft constraint toward the initial pose
              const float lam = -(cdot() + jr.gb[r] + jr.gs[r] * acc[2]) / (1.f / jr.gm[r] + jr.gs[r]);
              acc[2] += lam;
              apply(lam);
            }
            if (range < 0) continue;
            if (range == 0) {
              const float lam = -(cdot() + jbeta * jr.gc[r]) * jr.gm[r];
              acc[0] += lam;
              apply(lam);
            } else {
              {
                const float c = jr.gc[r] + range, k = c >= 0 ? 1.f / dt : jbeta, old = acc[0];
                acc[0] = std::max(old + (-c * k - cdot()) * jr.gm[r], 0.f);
                apply(acc[0] - old);
              }
              {
                const float c = range - jr.gc[r], k = c >= 0 ? 1.f / dt : jbeta, old = acc[1];
                acc[1] = std::min(old + (c * k - cdot()) * jr.gm[r], 0.f);
                apply(acc[1] - old);
              }
            }
          }
          continue;
        }
        if (type == JointType::Gear) {
          const float ratio = j.limit_max > 0 ? j.limit_max : 1.f;
          const float d = -(dot(jr.ua, A.w) + ratio * dot(jr.ub, B.w) + jbeta * jr.acc.gear_c) * jr.twist_mass;
          jr.acc.dist += d;
          A.w += mul(A.inv_I, jr.ua * d);
          B.w += mul(B.inv_I, jr.ub * (d * ratio));
          continue;
        }
        if (type == JointType::Pulley) {  // a rope over two pulleys: lenA + ratio * lenB <= length; the tension never pushes
          const float ratio = j.limit_max > 0 ? j.limit_max : 1.f;
          const V3 va = A.v + cross(A.w, jr.rA), vb = B.v + cross(B.w, jr.rB);
          const float cdot = dot(jr.uA, va) + ratio * dot(jr.uB, vb);
          const float bias = jr.pul_c > 0 ? jbeta * jr.pul_c : jr.pul_c / dt;
          const float old = jr.acc.dist;
          jr.acc.dist = std::max(old + (cdot + bias) * jr.pul_k, 0.f);
          const float d = jr.acc.dist - old;
          const V3 PA = jr.uA * -d, PB = jr.uB * (-d * ratio);
          A.v += PA * A.inv_m; A.w += mul(A.inv_I, cross(jr.rA, PA));
          B.v += PB * B.inv_m; B.w += mul(B.inv_I, cross(jr.rB, PB));
          continue;
        }
        if (type == JointType::Distance) {
          const V3 dv = B.v + cross(B.w, jr.rB) - A.v - cross(A.w, jr.rA);
          const float lam = -(dot(dv, jr.n) + jr.bias_d + jr.gamma * jr.acc.dist) / (jr.k_dist + jr.gamma);
          jr.acc.dist += lam;
          apply_lin(A, B, jr.rA, jr.rB, jr.n * lam);
          continue;
        }
        if (type == JointType::Hinge) {
          if (j.motor_torque > 0) {
            const float cdot = dot(B.w - A.w, jr.ua);
            const float old = jr.acc.motor, maxi = j.motor_torque * dt;
            jr.acc.motor = std::clamp(old + (j.motor_speed - cdot) * jr.lim_mass, -maxi, maxi);
            apply_ang(A, B, jr.ua * (jr.acc.motor - old));
          }
          if (j.limit_max > j.limit_min) {
            const float cdot = dot(B.w - A.w, jr.ua);
            // lower limit: theta' >= -(theta - min) / dt (looser than that when not yet at the limit)
            {
              const float c = jr.theta - j.limit_min, k = c >= 0 ? 1.f / dt : jbeta;
              const float old = jr.acc.lim_lo;
              jr.acc.lim_lo = std::max(old + (-c * k - cdot) * jr.lim_mass, 0.f);
              apply_ang(A, B, jr.ua * (jr.acc.lim_lo - old));
            }
            {
              const float cdot2 = dot(B.w - A.w, jr.ua);
              const float c = j.limit_max - jr.theta, k = c >= 0 ? 1.f / dt : jbeta;
              const float old = jr.acc.lim_hi;
              jr.acc.lim_hi = std::min(old + (c * k - cdot2) * jr.lim_mass, 0.f);
              apply_ang(A, B, jr.ua * (jr.acc.lim_hi - old));
            }
          }
          for (int r = 0; r < 2; ++r) {
            const V3 t = r == 0 ? jr.t1 : jr.t2;
            const float cdot = dot(B.w - A.w, t);
            const float lam = -(cdot + jbeta * jr.err_ang[r]) * jr.ang_mass[r];
            jr.acc.ang[r] += lam;
            apply_ang(A, B, t * lam);
          }
        } else if (type == JointType::Slider) {
          if (jr.kang_ok) {
            const V3 rhs = -(B.w - A.w) - jr.err_vec * jbeta;
            const V3 lam = mul(jr.Kang, rhs);
            jr.acc.ang[0] += lam.x; jr.acc.ang[1] += lam.y; jr.acc.ang[2] += lam.z;
            apply_ang(A, B, lam);
          }
          auto vrel = [&]() { return B.v + cross(B.w, jr.rB) - A.v - cross(A.w, jr.rA); };
          if (j.motor_torque > 0) {
            const float old = jr.acc.motor, maxi = j.motor_torque * dt;
            jr.acc.motor = std::clamp(old + (j.motor_speed - dot(vrel(), jr.ua)) * jr.lim_mass, -maxi, maxi);
            apply_lin(A, B, jr.rA, jr.rB, jr.ua * (jr.acc.motor - old));
          }
          if (j.limit_max > j.limit_min) {
            {
              const float c = jr.slide - j.limit_min, k = c >= 0 ? 1.f / dt : jbeta;
              const float old = jr.acc.lim_lo;
              jr.acc.lim_lo = std::max(old + (-c * k - dot(vrel(), jr.ua)) * jr.lim_mass, 0.f);
              apply_lin(A, B, jr.rA, jr.rB, jr.ua * (jr.acc.lim_lo - old));
            }
            {
              const float c = j.limit_max - jr.slide, k = c >= 0 ? 1.f / dt : jbeta;
              const float old = jr.acc.lim_hi;
              jr.acc.lim_hi = std::min(old + (c * k - dot(vrel(), jr.ua)) * jr.lim_mass, 0.f);
              apply_lin(A, B, jr.rA, jr.rB, jr.ua * (jr.acc.lim_hi - old));
            }
          }
          for (int r = 0; r < 2; ++r) {
            const V3 t = r == 0 ? jr.t1 : jr.t2;
            const float lam = -(dot(vrel(), t) + jbeta * dot(jr.err_lin, t)) * jr.lin_mass[r];
            jr.acc.p[r] += lam;
            apply_lin(A, B, jr.rA, jr.rB, t * lam);
          }
          continue;
        } else if (type == JointType::Fixed && jr.kang_ok) {
          const V3 rhs = -(B.w - A.w) - jr.err_vec * jbeta;
          const V3 lam = mul(jr.Kang, rhs);
          jr.acc.ang[0] += lam.x; jr.acc.ang[1] += lam.y; jr.acc.ang[2] += lam.z;
          apply_ang(A, B, lam);
        }
        // point constraint (ball / hinge / fixed)
        const V3 dv = B.v + cross(B.w, jr.rB) - A.v - cross(A.w, jr.rA);
        const V3 bias = jr.err_lin * jbeta;
        const V3 lam = mul(jr.Kinv, -(dv + bias));
        jr.acc.p[0] += lam.x; jr.acc.p[1] += lam.y; jr.acc.p[2] += lam.z;
        apply_lin(A, B, jr.rA, jr.rB, lam);

        if (type == JointType::Cone && j.limit_max > 0 && jr.lim_mass > 0) {  // (solved after the point constraint so that the limit has the last word)
          const float c = j.limit_max - jr.theta, k = c >= 0 ? 1.f / dt : jbeta;
          const float cdot2 = dot(B.w - A.w, jr.n);
          const float old = jr.acc.lim_lo;
          jr.acc.lim_lo = std::max(old + (-c * k - cdot2) * jr.lim_mass, 0.f);
          apply_ang(A, B, jr.n * (jr.acc.lim_lo - old));
        }
        if (type == JointType::Cone && j.limit_min > 0 && jr.twist_mass > 0) {  // twist: |phi| <= limit_min, like a hinge's two limits
          {
            const float cdot = dot(B.w - A.w, jr.ua), c = jr.phi + j.limit_min, k = c >= 0 ? 1.f / dt : jbeta;
            const float old = jr.acc.ang[0];
            jr.acc.ang[0] = std::max(old + (-c * k - cdot) * jr.twist_mass, 0.f);
            apply_ang(A, B, jr.ua * (jr.acc.ang[0] - old));
          }
          {
            const float cdot = dot(B.w - A.w, jr.ua), c = j.limit_min - jr.phi, k = c >= 0 ? 1.f / dt : jbeta;
            const float old = jr.acc.ang[1];
            jr.acc.ang[1] = std::min(old + (c * k - cdot) * jr.twist_mass, 0.f);
            apply_ang(A, B, jr.ua * (jr.acc.ang[1] - old));
          }
        }
      }
      for (Manifold& m : ms) {
        Body &A = bodies[m.a], &B = bodies[m.b];
        for (int i = 0; i < m.count; ++i) {
          Contact& c = m.c[i];
          const ContactJac& J = jac[size_t(m.jac + i)];
          // friction (limited by the current normal impulse), then the normal row
          for (int ti = 1; ti <= 2; ++ti) {
            const V3 t = ti == 1 ? m.t1 : m.t2;
            const float vt = dot(t, B.v - A.v) + dot(J.rbxd[ti], B.w) - dot(J.raxd[ti], A.w);
            float& acc = ti == 1 ? c.j1 : c.j2;
            const float lim = m.mu * c.jn;
            const float old = acc;
            acc = std::clamp(old - vt * (ti == 1 ? c.t1_mass : c.t2_mass), -lim, lim);
            const float dl = acc - old;
            A.v -= t * (dl * A.inv_m); A.w -= J.Iraxd[ti] * dl;
            B.v += t * (dl * B.inv_m); B.w += J.Irbxd[ti] * dl;
          }
          const float vn = dot(m.n, B.v - A.v) + dot(J.rbxd[0], B.w) - dot(J.raxd[0], A.w);
          const float old = c.jn;
          c.jn = std::max(old + (c.bias - vn) * c.n_mass, 0.f);
          const float dl = c.jn - old;
          A.v -= m.n * (dl * A.inv_m); A.w -= J.Iraxd[0] * dl;
          B.v += m.n * (dl * B.inv_m); B.w += J.Irbxd[0] * dl;
        }
        const float rr = std::max(A.rolling, B.rolling);
        if (rr > 0 && m.count > 0) {  // rolling resistance: a torque of at most rr * (normal force) opposing the relative spin across the contact
          float total = 0;
          for (int i = 0; i < m.count; ++i) total += m.c[i].jn;
          const float lim = rr * total;
          for (int ti = 0; ti < 2; ++ti) {
            const V3 t = ti == 0 ? m.t1 : m.t2;
            const float k = dot(t, mul(A.inv_I, t)) + dot(t, mul(B.inv_I, t));
            if (k <= 0) continue;
            const float old = m.roll[ti];
            m.roll[ti] = std::clamp(old - dot(B.w - A.w, t) / k, -lim, lim);
            const V3 L = t * (m.roll[ti] - old);
            A.w -= mul(A.inv_I, L);
            B.w += mul(B.inv_I, L);
          }
        }
      }
    }
    // joints: remember impulses, break the overloaded ones
    for (JointRT& jr : joints) {
      if (jr.broken) continue;
      jprev_[jr.je.index] = jr.acc;
      if (jr.j.break_force > 0) {
        float imp = len(v3(jr.acc.p)) + len(v3(jr.acc.ang)) + std::fabs(jr.acc.dist) + std::fabs(jr.acc.lim_lo) + std::fabs(jr.acc.lim_hi);
        for (const auto& r : jr.acc.six) imp += std::fabs(r[0]) + std::fabs(r[1]);
        if (imp / dt > jr.j.break_force) jr.broken = true;
      }
    }
    // store warm-start data and events
    for (const Manifold& m : ms) {
      if (m.count == 0) continue;
      PairImpulses pi;
      pi.count = m.count;
      float total = 0, deepest = -1;
      int di = 0;
      for (int i = 0; i < m.count; ++i) {
        put(pi.p[i], V3{m.c[i].jn, m.c[i].j1, m.c[i].j2});
        put(pi.pos[i], m.c[i].p);
        total += m.c[i].jn;
        if (m.c[i].depth > deepest) { deepest = m.c[i].depth; di = i; }
      }
      next.put(m.key) = pi;
      if (deepest < -kMargin) continue;  // only reachable by a fast body later this step: not a touch yet
      ContactEvent ev{};
      ev.a = bodies[m.a].e;
      ev.b = bodies[m.b].e;
      put(ev.point, m.c[di].p);
      put(ev.normal, m.n);
      ev.depth = deepest;
      ev.impulse = total;
      const auto [eit, fresh] = events.try_emplace(m.pair, ev);
      if (!fresh && ev.impulse > eit->second.impulse) eit->second = ev;
    }
    std::swap(prev_, next);
    next.clear();
    // continuous collision detection: a dynamic body that would reach a distant contact within this step only travels as far as the
    // contact (minus a hair), so the next step sees it touching and resolves the impact with its real speed
    std::vector<float> frac(nreal, 1.f);
    for (const Manifold& m : ms) {
      for (int i = 0; i < m.count; ++i) {
        const Contact& c = m.c[i];
        if (!c.toi) continue;
        const Body &A = bodies[m.a], &B = bodies[m.b];
        const float closing = -dot(B.v + cross(B.w, c.rB) - A.v - cross(A.w, c.rA), m.n);
        if (closing <= 1e-6f) continue;
        const float f = std::max(-c.depth - 0.5f * kMargin, 0.f) / (closing * dt);
        if (f >= 1.f) continue;
        for (const int bi : {m.a, m.b}) if (bi < nreal && bodies[bi].type == BodyType::Dynamic) frac[bi] = std::min(frac[bi], f);
      }
    }
    // integrate
    for (int i = 0; i < nreal; ++i) {
      Body& b = bodies[i];
      if (b.type == BodyType::Static || b.asleep) continue;
      const float h = b.type == BodyType::Dynamic ? dt * frac[i] : dt;
      b.pos += b.v * h;
      const Quat dq = qmul(Quat{b.w.x, b.w.y, b.w.z, 0}, b.q);
      b.q = qnorm(Quat{b.q.x + 0.5f * h * dq.x, b.q.y + 0.5f * h * dq.y, b.q.z + 0.5f * h * dq.z, b.q.w + 0.5f * h * dq.w});
      update_derived(b);
    }

    // ---- sleeping ----
    if (settings.allow_sleep) {
      std::vector<int> parent(nreal);
      for (int i = 0; i < nreal; ++i) parent[i] = i;
      auto find = [&](int x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
      auto unite = [&](int x, int y) { x = find(x); y = find(y); if (x != y) parent[x] = y; };
      std::vector<char> blocked(nreal, 0);
      auto link = [&](int x, int y) {
        if (x >= nreal || y >= nreal) return;
        const bool dx = bodies[x].type == BodyType::Dynamic, dy = bodies[y].type == BodyType::Dynamic;
        if (dx && dy) unite(x, y);
        else if (dx && is_active(bodies[y]) && bodies[y].type == BodyType::Kinematic) blocked[x] = 1;
        else if (dy && is_active(bodies[x]) && bodies[x].type == BodyType::Kinematic) blocked[y] = 1;
      };
      for (const Manifold& m : ms) if (m.count > 0) link(m.a, m.b);
      for (const JointRT& jr : joints) if (!jr.broken) link(jr.a, jr.b);
      const float lin2 = settings.sleep_linear * settings.sleep_linear, ang2 = settings.sleep_angular * settings.sleep_angular;
      std::vector<float> min_t(nreal, 1e30f);
      std::vector<char> any_block(nreal, 0), member(nreal, 0);
      for (int i = 0; i < nreal; ++i) {
        Body& b = bodies[i];
        if (b.type != BodyType::Dynamic || b.asleep) continue;
        if (b.keep_awake || dot(b.v, b.v) > lin2 || dot(b.w, b.w) > ang2) b.sleep_t = 0;
        else b.sleep_t += dt;
        const int r = find(i);
        member[i] = 1;
        min_t[r] = std::min(min_t[r], b.sleep_t);
        if (blocked[i]) any_block[r] = 1;
      }
      std::unordered_map<int, std::vector<uint32_t>> partners;
      std::vector<int> sleeping_roots;
      for (int i = 0; i < nreal; ++i) {
        if (!member[i] || find(i) != i) continue;
        if (min_t[i] >= settings.sleep_time && !any_block[i]) sleeping_roots.push_back(i);
      }
      if (!sleeping_roots.empty()) {
        std::unordered_map<int, uint32_t> island_of;
        for (int r : sleeping_roots) island_of[r] = next_island_++;
        auto add_partner = [&](int self, int other) {
          if (other >= nreal) return;
          const int r = find(self);
          if (!island_of.count(r)) return;
          if (bodies[other].type == BodyType::Dynamic && find(other) == r) return;
          partners[r].push_back(bodies[other].e.index);
        };
        for (const Manifold& m : ms) if (m.count > 0) { if (m.a < nreal && bodies[m.a].type == BodyType::Dynamic) add_partner(m.a, m.b); if (m.b < nreal && bodies[m.b].type == BodyType::Dynamic) add_partner(m.b, m.a); }
        for (const JointRT& jr : joints) if (!jr.broken) { if (jr.a < nreal && bodies[jr.a].type == BodyType::Dynamic) add_partner(jr.a, jr.b); if (jr.b < nreal && bodies[jr.b].type == BodyType::Dynamic) add_partner(jr.b, jr.a); }
        std::unordered_map<int, std::vector<uint32_t>> island_members;
        for (int i = 0; i < nreal; ++i) if (member[i] && island_of.count(find(i))) island_members[find(i)].push_back(bodies[i].e.index);
        for (int i = 0; i < nreal; ++i) {
          if (!member[i]) continue;
          const auto it = island_of.find(find(i));
          if (it == island_of.end()) continue;
          Body& b = bodies[i];
          b.asleep = true;
          b.island = it->second;
          b.v = {};
          b.w = {};
          b.inv_m = 0;
          update_derived(b);
          Sleeper& s = sleepers_[b.e.index];
          s.island = b.island;
          s.partners = partners[find(i)];
          s.members = island_members[find(i)];
        }
      }
    }
  }
  // ---- trigger events ----
  trig_events_.clear();
  for (const auto& [k, pr] : trig_seen) if (!trig_prev_.count(k)) trig_events_.push_back({pr.first, pr.second, true});
  for (const auto& [k, pr] : trig_prev_) if (!trig_seen.count(k)) trig_events_.push_back({pr.first, pr.second, false});
  std::sort(trig_events_.begin(), trig_events_.end(), [](const TriggerEvent& x, const TriggerEvent& y) {
    if (x.enter != y.enter) return x.enter > y.enter;
    return x.trigger.index != y.trigger.index ? x.trigger.index < y.trigger.index : x.other.index < y.other.index;
  });
  trig_prev_ = std::move(trig_seen);
  // ---- write back ----
  const ComponentId joint_id = world.component<Joint>(), wb_tr = world.component<Transform>(), wb_rb = world.component<RigidBody>();
  for (const Body& b : bodies) {
    if (b.e.index == ~0u) continue;
    Transform* t = static_cast<Transform*>(world.get_raw(b.e, wb_tr));
    if (b.type != BodyType::Static) {
      put(t->position, b.pos - mul(b.R, b.local_offset));
      t->rotation[0] = b.q.x; t->rotation[1] = b.q.y; t->rotation[2] = b.q.z; t->rotation[3] = b.q.w;
      RigidBody* rb = static_cast<RigidBody*>(world.get_raw(b.e, wb_rb));
      put(rb->linear_velocity, b.v);
      put(rb->angular_velocity, b.w);
      rb->sleeping = b.asleep ? 1 : 0;
      rb->sleep_time = b.sleep_t;
    }
    if (b.e.index >= poses_.size()) poses_.resize(size_t(b.e.index) * 2 + 16);
    Pose& po = poses_[b.e.index];
    po.valid = true;
    for (int i = 0; i < 3; ++i) po.p[i] = t->position[i];
    for (int i = 0; i < 4; ++i) po.q[i] = t->rotation[i];
  }
  for (const JointRT& jr : joints) {
    if (jr.broken) { if (world.has_raw(jr.je, joint_id)) world.remove_raw(jr.je, joint_id); jprev_.erase(jr.je.index); }
  }
  // forget bookkeeping of things that no longer exist
  for (auto it = sleepers_.begin(); it != sleepers_.end();) it = body_of.get(it->first) >= 0 ? std::next(it) : sleepers_.erase(it);
  for (size_t i = 0; i < poses_.size(); ++i) if (poses_[i].valid && body_of.get(uint32_t(i)) < 0) poses_[i].valid = false;
  events_.clear();
  for (auto& [k, ev] : events) events_.push_back(ev);
  std::sort(events_.begin(), events_.end(), [](const ContactEvent& x, const ContactEvent& y) {
    return x.a.index != y.a.index ? x.a.index < y.a.index : x.b.index < y.b.index;
  });
}

uint32_t PhysicsWorld::add_compound(const uint32_t* hull_ids, size_t count, const float* weights) {
  if (!hull_ids || count == 0) return UINT32_MAX;
  auto cd = std::make_shared<CompoundData>();
  for (size_t i = 0; i < count; ++i) {
    if (hull_ids[i] >= hulls_.size()) return UINT32_MAX;
    cd->parts.push_back(hulls_[hull_ids[i]]);
    cd->weights.push_back(weights && weights[i] > 0 ? weights[i] : hulls_[hull_ids[i]]->volume);
  }
  compounds_.push_back(std::move(cd));
  return uint32_t(compounds_.size() - 1);
}

uint32_t PhysicsWorld::add_convex_decomposition(const float* xyz, size_t nv, const uint32_t* idx, size_t nt, size_t* parts) {
  return add_convex_decomposition(xyz, nv, idx, nt, DecomposeSettings{}, parts);
}

uint32_t PhysicsWorld::add_convex_decomposition(const float* xyz, size_t nv, const uint32_t* idx, size_t nt, const DecomposeSettings& ds, size_t* parts) {
  std::vector<HullPart> hp;
  if (!decompose_mesh(xyz, nv, idx, nt, ds, hp)) return UINT32_MAX;
  auto cd = std::make_shared<CompoundData>();
  for (HullPart& p : hp) {
    cd->parts.push_back(std::make_shared<const HullGeom>(std::move(p.hull)));
    cd->weights.push_back(p.weight);
    hulls_.push_back(cd->parts.back());
  }
  if (parts) *parts = cd->parts.size();
  compounds_.push_back(std::move(cd));
  return uint32_t(compounds_.size() - 1);
}

uint32_t PhysicsWorld::add_hull(const float* xyz, size_t vertex_count) {
  auto h = std::make_shared<HullGeom>();
  if (!build_convex_hull(xyz, vertex_count, *h)) return UINT32_MAX;
  hulls_.push_back(std::move(h));
  return uint32_t(hulls_.size() - 1);
}

static std::shared_ptr<const PhysicsMeshData> make_heightfield_data(const terrain::Heightfield& hf) {
  auto md = std::make_shared<PhysicsMeshData>();
  md->hf = std::make_shared<const terrain::Heightfield>(hf);
  float lo, hi;
  hf.range(0, 0, hf.width() - 1, hf.height() - 1, &lo, &hi);
  md->lo[0] = 0.f; md->lo[1] = lo; md->lo[2] = 0.f;
  md->hi[0] = hf.extent_x(); md->hi[1] = hi; md->hi[2] = hf.extent_z();
  return md;
}

uint32_t PhysicsWorld::add_mesh(const float* xyz, size_t vertex_count, const uint32_t* indices, size_t triangle_count) {
  auto md = std::make_shared<PhysicsMeshData>();
  md->v.assign(xyz, xyz + vertex_count * 3);
  struct Tri { uint32_t i[3]; float c[3]; };
  std::vector<Tri> tris;
  tris.reserve(triangle_count);
  for (size_t t = 0; t < triangle_count; ++t) {
    Tri tr;
    bool ok = true;
    for (int k = 0; k < 3; ++k) { tr.i[k] = indices[t * 3 + k]; if (tr.i[k] >= vertex_count) ok = false; }
    if (!ok) continue;
    for (int a = 0; a < 3; ++a) tr.c[a] = (md->v[tr.i[0] * 3 + a] + md->v[tr.i[1] * 3 + a] + md->v[tr.i[2] * 3 + a]) / 3.f;
    tris.push_back(tr);
  }
  for (int a = 0; a < 3; ++a) { md->lo[a] = 1e30f; md->hi[a] = -1e30f; }
  for (const Tri& t : tris)
    for (int k = 0; k < 3; ++k)
      for (int a = 0; a < 3; ++a) { md->lo[a] = std::min(md->lo[a], md->v[t.i[k] * 3 + a]); md->hi[a] = std::max(md->hi[a], md->v[t.i[k] * 3 + a]); }
  if (tris.empty()) { for (int a = 0; a < 3; ++a) md->lo[a] = md->hi[a] = 0; }
  struct Builder {
    PhysicsMeshData& md;
    std::vector<Tri>& tris;
    int32_t build(size_t first, size_t last) {
      const int32_t id = int32_t(md.nodes.size());
      md.nodes.emplace_back();
      PhysicsMeshData::Node n;
      for (int a = 0; a < 3; ++a) { n.lo[a] = 1e30f; n.hi[a] = -1e30f; }
      float clo[3] = {1e30f, 1e30f, 1e30f}, chi[3] = {-1e30f, -1e30f, -1e30f};
      for (size_t t = first; t < last; ++t) {
        for (int k = 0; k < 3; ++k)
          for (int a = 0; a < 3; ++a) { n.lo[a] = std::min(n.lo[a], md.v[tris[t].i[k] * 3 + a]); n.hi[a] = std::max(n.hi[a], md.v[tris[t].i[k] * 3 + a]); }
        for (int a = 0; a < 3; ++a) { clo[a] = std::min(clo[a], tris[t].c[a]); chi[a] = std::max(chi[a], tris[t].c[a]); }
      }
      if (last - first <= 4) {
        n.first = uint32_t(first);
        n.count = uint32_t(last - first);
      } else {
        int axis = 0;
        for (int a = 1; a < 3; ++a) if (chi[a] - clo[a] > chi[axis] - clo[axis]) axis = a;
        const size_t mid = (first + last) / 2;
        std::nth_element(tris.begin() + long(first), tris.begin() + long(mid), tris.begin() + long(last), [axis](const Tri& x, const Tri& y) { return x.c[axis] < y.c[axis]; });
        n.left = build(first, mid);
        n.right = build(mid, last);
      }
      md.nodes[size_t(id)] = n;
      return id;
    }
  } builder{*md, tris};
  if (!tris.empty()) builder.build(0, tris.size());
  md->idx.reserve(tris.size() * 3);
  for (const Tri& t : tris) for (int k = 0; k < 3; ++k) md->idx.push_back(t.i[k]);
  return store_mesh(std::move(md));
}

uint32_t PhysicsWorld::store_mesh(std::shared_ptr<const PhysicsMeshData> md) {
  if (!free_meshes_.empty()) {
    const uint32_t id = free_meshes_.back();
    free_meshes_.pop_back();
    meshes_[id] = std::move(md);
    return id;
  }
  meshes_.push_back(std::move(md));
  return uint32_t(meshes_.size() - 1);
}

bool PhysicsWorld::remove_mesh(uint32_t id) {
  if (id >= meshes_.size() || !meshes_[id]) return false;
  meshes_[id].reset();
  free_meshes_.push_back(id);
  return true;
}

bool PhysicsWorld::mesh_triangles(uint32_t id, std::vector<float>* xyz, std::vector<uint32_t>* indices) const {
  if (id >= meshes_.size() || !meshes_[id] || meshes_[id]->hf) return false;
  *xyz = meshes_[id]->v;
  *indices = meshes_[id]->idx;
  return true;
}

uint32_t PhysicsWorld::add_heightfield(const terrain::Heightfield& hf) {
  if (!hf.valid()) return UINT32_MAX;
  return store_mesh(make_heightfield_data(hf));
}

bool PhysicsWorld::update_heightfield(uint32_t id, const terrain::Heightfield& hf) {
  if (id >= meshes_.size() || !meshes_[id] || !meshes_[id]->hf || !hf.valid()) return false;
  meshes_[id] = make_heightfield_data(hf);  // bodies read meshes_ afresh every step
  wake_all_ = true;
  return true;
}

void PhysicsWorld::wake(World& world, Entity e) {
  if (!world.alive(e) || !world.has<RigidBody>(e)) return;
  const auto it = sleepers_.find(e.index);
  if (it == sleepers_.end()) { world.get<RigidBody>(e)->sleep_time = 0; return; }
  const uint32_t island = it->second.island;
  std::vector<uint32_t> members;
  for (const auto& [idx, s] : sleepers_) if (s.island == island) members.push_back(idx);
  for (uint32_t idx : members) sleepers_.erase(idx);
  world.each<RigidBody>([&](Entity en, RigidBody& rb) {
    if (std::find(members.begin(), members.end(), en.index) != members.end()) { rb.sleeping = 0; rb.sleep_time = 0; }
  });
}

bool PhysicsWorld::is_sleeping(World& world, Entity e) const {
  return world.alive(e) && world.has<RigidBody>(e) && world.get<RigidBody>(e)->sleeping != 0 && sleepers_.count(e.index) != 0;
}

// ---- queries ---------------------------------------------------------------------------------------------------------
std::vector<Entity> PhysicsWorld::overlapping(Entity e) const {
  std::vector<Entity> r;
  for (const auto& [k, pr] : trig_prev_) if (pr.first == e) r.push_back(pr.second);
  std::sort(r.begin(), r.end(), [](Entity a, Entity b) { return a.index < b.index; });
  return r;
}

std::vector<Entity> PhysicsWorld::overlap(World& world, const Collider& probe, const Transform& pose, uint32_t mask, bool triggers) const {
  std::vector<Entity> found;
  Body pb;
  if (!make_body(pb, Entity{}, pose, probe, meshes_, hulls_, compounds_)) return found;
  std::vector<Entity> ents;
  world.each<Transform, Collider>([&](Entity e, Transform&, Collider&) { ents.push_back(e); });
  for (Entity e : ents) {
    Body b;
    if (!make_body(b, e, *world.get<Transform>(e), *world.get<Collider>(e), meshes_, hulls_, compounds_)) continue;
    if ((b.trigger && !triggers) || !(b.layer & mask)) continue;
    if (b.shape != ColliderShape::Mesh && (b.lo.x > pb.hi.x || pb.lo.x > b.hi.x || b.lo.y > pb.hi.y || pb.lo.y > b.hi.y || b.lo.z > pb.hi.z || pb.lo.z > b.hi.z)) continue;
    bool touching = false;
    collide_pair(pb, b, [&](const Manifold&, uint64_t) { touching = true; });
    if (touching) found.push_back(e);
  }
  return found;
}

void PhysicsWorld::probe_contacts(World& world, const Collider& probe, const Transform& pose, uint32_t mask, Entity ignore, std::vector<ProbeContact>* out,
                                  const std::vector<Entity>* only) const {
  Body pb;
  if (!out || !make_body(pb, Entity{}, pose, probe, meshes_, hulls_, compounds_)) return;
  std::vector<Entity> all;
  if (!only) world.each<Transform, Collider>([&](Entity e, Transform&, Collider&) { all.push_back(e); });
  for (Entity e : only ? *only : all) {
    if (e == ignore || !world.alive(e) || !world.get<Transform>(e) || !world.get<Collider>(e)) continue;
    Body b;
    if (!make_body(b, e, *world.get<Transform>(e), *world.get<Collider>(e), meshes_, hulls_, compounds_)) continue;
    if (b.trigger || !(b.layer & mask)) continue;
    if (b.shape != ColliderShape::Mesh && (b.lo.x > pb.hi.x || pb.lo.x > b.hi.x || b.lo.y > pb.hi.y || pb.lo.y > b.hi.y || b.lo.z > pb.hi.z || pb.lo.z > b.hi.z)) continue;
    collide_pair(pb, b, [&](const Manifold& m, uint64_t) {
      if (m.count <= 0) return;
      float depth = m.c[0].depth;
      for (int k = 1; k < m.count; ++k) depth = std::max(depth, m.c[k].depth);
      ProbeContact pc;
      pc.entity = e;
      pc.normal[0] = -m.n.x; pc.normal[1] = -m.n.y; pc.normal[2] = -m.n.z;
      pc.depth = depth;
      out->push_back(pc);
    });
  }
}

bool PhysicsWorld::raycast(World& world, const float origin[3], const float dir[3], float max_distance, RayHit* hit, uint32_t mask) const {
  const V3 o = v3(origin), d = norm(v3(dir));
  float best = max_distance;
  bool found = false;
  RayHit out;
  std::vector<Entity> ents;
  world.each<Transform, Collider>([&](Entity e, Transform&, Collider&) { ents.push_back(e); });
  auto sphere_hit = [&](V3 centre, float r, float& t, V3& n) {
    const V3 oc = o - centre;
    const float bq = dot(oc, d), cq = dot(oc, oc) - r * r;
    const float disc = bq * bq - cq;
    if (disc < 0) return false;
    const float sq = std::sqrt(disc);
    t = -bq - sq;
    if (t < 0) t = -bq + sq;
    if (t < 0 || t > best) return false;
    n = norm(o + d * t - centre);
    return true;
  };
  // ray against a convex hull body (t = hit distance, n = surface normal); false when it misses or is farther than `best`
  auto hull_ray = [&](const Body& hb, float& t, V3& n) {
    const HullGeom& h = *hb.hull;
    float tmin = -1e30f, tmax = 1e30f;
    V3 nmin, nmax;
    for (size_t f = 0; f < h.face_count(); ++f) {
      const V3 nw = mul(hb.R, V3{h.fn[f * 3], h.fn[f * 3 + 1], h.fn[f * 3 + 2]});
      const float denom = dot(nw, d), dist = h.fd[f] + dot(nw, hb.pos) - dot(nw, o);
      if (std::fabs(denom) < 1e-9f) { if (dist < 0) return false; continue; }
      const float tt = dist / denom;
      if (denom < 0) { if (tt > tmin) { tmin = tt; nmin = nw; } }
      else if (tt < tmax) { tmax = tt; nmax = nw; }
    }
    if (tmin > tmax || tmax < 0) return false;
    if (tmin >= 0) { t = tmin; n = nmin; } else { t = tmax; n = nmax; }
    return t <= best;
  };
  for (Entity e : ents) {
    Body b;
    if (!make_body(b, e, *world.get<Transform>(e), *world.get<Collider>(e), meshes_, hulls_, compounds_)) continue;
    if (b.trigger || !(b.layer & mask)) continue;
    float t = 0;
    V3 n;
    if (b.shape == ColliderShape::Sphere) {
      if (!sphere_hit(b.pos, b.radius, t, n)) continue;
    } else if (b.shape == ColliderShape::Capsule) {
      // local frame: axis = Y. Cylinder (|y| <= half_len) plus the two end spheres.
      const V3 lo = mul_t(b.R, o - b.pos), ld = mul_t(b.R, d);
      bool hit_any = false;
      float tb = best;
      V3 nb;
      const float qa = ld.x * ld.x + ld.z * ld.z, qb = lo.x * ld.x + lo.z * ld.z, qc = lo.x * lo.x + lo.z * lo.z - b.radius * b.radius;
      if (qa > 1e-12f) {
        const float disc = qb * qb - qa * qc;
        if (disc >= 0) {
          const float sq = std::sqrt(disc);
          for (const float tt : {(-qb - sq) / qa, (-qb + sq) / qa}) {
            if (tt < 0 || tt > tb) continue;
            const float y = lo.y + ld.y * tt;
            if (std::fabs(y) <= b.half_len) {
              tb = tt;
              nb = mul(b.R, V3{lo.x + ld.x * tt, 0, lo.z + ld.z * tt} * (1.f / b.radius));
              hit_any = true;
              break;
            }
          }
        }
      }
      for (const float sg : {-1.f, 1.f}) {
        const V3 centre = b.pos + b.R.c[1] * (sg * b.half_len);
        const V3 oc = o - centre;
        const float bq = dot(oc, d), cq = dot(oc, oc) - b.radius * b.radius, disc = bq * bq - cq;
        if (disc < 0) continue;
        const float sq = std::sqrt(disc);
        float tt = -bq - sq;
        if (tt < 0) tt = -bq + sq;
        if (tt < 0 || tt > tb) continue;
        const V3 hp = o + d * tt;
        if (dot(hp - b.pos, b.R.c[1]) * sg < 0) continue;  // only the outer hemisphere
        tb = tt;
        nb = norm(hp - centre);
        hit_any = true;
      }
      if (!hit_any || tb > best) continue;
      t = tb;
      n = nb;
    } else if (b.shape == ColliderShape::Hull) {
      if (!hull_ray(b, t, n)) continue;
    } else if (b.shape == ColliderShape::Compound) {
      bool any = false;
      float tc = best;
      V3 nc;
      for (const Body& kid : *b.kids) {
        float tk = 0;
        V3 nk;
        if (hull_ray(kid, tk, nk) && tk < tc) { tc = tk; nc = nk; any = true; }
      }
      if (!any) continue;
      t = tc;
      n = nc;
    } else if (b.shape == ColliderShape::Mesh) {
      const PhysicsMeshData& md = *b.mesh;
      const V3 inv_s = {b.scale.x > 1e-9f ? 1.f / b.scale.x : 0.f, b.scale.y > 1e-9f ? 1.f / b.scale.y : 0.f, b.scale.z > 1e-9f ? 1.f / b.scale.z : 0.f};
      const V3 l0 = mul_t(b.R, o - b.pos), ld0 = mul_t(b.R, d);
      const V3 lo = {l0.x * inv_s.x, l0.y * inv_s.y, l0.z * inv_s.z}, ld = {ld0.x * inv_s.x, ld0.y * inv_s.y, ld0.z * inv_s.z};
      // ray (local, t in world units) against the BVH
      float tb = best;
      V3 nb;
      bool hit_any = false;
      if (md.hf) {  // heightfield: walk the grid cells the ray crosses
        const float ll = std::sqrt(dot(ld, ld));
        if (ll > 1e-12f) {
          const float lo_a[3] = {lo.x, lo.y, lo.z}, ld_a[3] = {ld.x, ld.y, ld.z};
          terrain::HeightHit hh;
          if (md.hf->raycast(lo_a, ld_a, tb * ll, &hh)) {
            tb = hh.t / ll;
            hit_any = true;
            nb = norm(mul(b.R, V3{hh.normal[0] * inv_s.x, hh.normal[1] * inv_s.y, hh.normal[2] * inv_s.z}));  // inverse-transpose of the scale, then the rotation
            if (dot(nb, d) > 0) nb = -nb;  // facing the ray origin
          }
        }
      } else if (!md.nodes.empty()) {
        int stack[96];
        int sp = 0;
        stack[sp++] = 0;
        while (sp > 0) {
          const PhysicsMeshData::Node& nd = md.nodes[size_t(stack[--sp])];
          float t0 = 0, t1 = tb;
          bool miss = false;
          for (int a = 0; a < 3 && !miss; ++a) {
            const float oa = at(lo, a), da = at(ld, a);
            if (std::fabs(da) < 1e-12f) { if (oa < nd.lo[a] || oa > nd.hi[a]) miss = true; continue; }
            float ta = (nd.lo[a] - oa) / da, tc = (nd.hi[a] - oa) / da;
            if (ta > tc) std::swap(ta, tc);
            t0 = std::max(t0, ta);
            t1 = std::min(t1, tc);
            if (t0 > t1) miss = true;
          }
          if (miss) continue;
          if (nd.left >= 0) { if (sp < 94) { stack[sp++] = nd.right; stack[sp++] = nd.left; } continue; }
          for (uint32_t tri = nd.first; tri < nd.first + nd.count; ++tri) {
            V3 a, bb, c;
            mesh_tri(md, tri, a, bb, c);
            // Moller-Trumbore (two-sided)
            const V3 e1 = bb - a, e2 = c - a, pv = cross(ld, e2);
            const float det = dot(e1, pv);
            if (std::fabs(det) < 1e-12f) continue;
            const float inv = 1.f / det;
            const V3 tv = lo - a;
            const float u = dot(tv, pv) * inv;
            if (u < 0 || u > 1) continue;
            const V3 qv = cross(tv, e1);
            const float v = dot(ld, qv) * inv;
            if (v < 0 || u + v > 1) continue;
            const float tt = dot(e2, qv) * inv;
            if (tt < 0 || tt > tb) continue;
            tb = tt;
            hit_any = true;
            const V3 wa = b.pos + mul(b.R, V3{a.x * b.scale.x, a.y * b.scale.y, a.z * b.scale.z});
            const V3 wb = b.pos + mul(b.R, V3{bb.x * b.scale.x, bb.y * b.scale.y, bb.z * b.scale.z});
            const V3 wc = b.pos + mul(b.R, V3{c.x * b.scale.x, c.y * b.scale.y, c.z * b.scale.z});
            nb = norm(cross(wb - wa, wc - wa));
            if (dot(nb, d) > 0) nb = -nb;  // facing the ray origin
          }
        }
      }
      if (!hit_any) continue;
      t = tb;
      n = nb;
    } else {
      const V3 lo = mul_t(b.R, o - b.pos), ld = mul_t(b.R, d);
      float t0 = 0, t1 = best;
      int axis = -1;
      float sign = 1;
      bool miss = false;
      for (int i = 0; i < 3 && !miss; ++i) {
        const float oi = at(lo, i), di = at(ld, i), hi = at(b.half, i);
        if (std::fabs(di) < 1e-9f) {
          if (std::fabs(oi) > hi) miss = true;
          continue;
        }
        float ta = (-hi - oi) / di, tb = (hi - oi) / di, sg = -1;
        if (ta > tb) { std::swap(ta, tb); sg = 1; }
        if (ta > t0) { t0 = ta; axis = i; sign = sg; }
        t1 = std::min(t1, tb);
        if (t0 > t1) miss = true;
      }
      if (miss) continue;
      t = t0;
      if (axis < 0) n = -d;  // started inside
      else n = b.R.c[axis] * sign;
    }
    if (t <= best) {
      best = t;
      found = true;
      out.entity = e;
      out.distance = t;
      put(out.point, o + d * t);
      put(out.normal, n);
    }
  }
  if (found && hit) *hit = out;
  return found;
}

void apply_impulse(World& world, Entity e, const float impulse[3]) {
  if (!world.alive(e) || !world.has<RigidBody>(e)) return;
  RigidBody* rb = world.get<RigidBody>(e);
  if (rb->type != uint32_t(BodyType::Dynamic) || rb->mass <= 1e-6f) return;
  for (int i = 0; i < 3; ++i) rb->linear_velocity[i] += impulse[i] / rb->mass;
}

}  // namespace ignis
