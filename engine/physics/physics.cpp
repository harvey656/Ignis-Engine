#include "physics/physics.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace ignis {
namespace {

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

struct Body {
  Entity e;
  bool has_rb = false;
  BodyType type = BodyType::Static;
  ColliderShape shape = ColliderShape::Box;
  V3 pos;           // centre of the collider (= centre of mass)
  Quat q;
  M3 R;
  V3 v, w;
  V3 half;          // box half extents (world scale applied)
  float radius = 0;
  V3 local_offset;  // scaled, in the entity's frame (pos = entity position + R * local_offset)
  float inv_m = 0;
  V3 inv_I_local;
  M3 inv_I;         // world
  float restitution = 0, friction = 0.5f, lin_damp = 0, ang_damp = 0;
  V3 lo, hi;
};

void update_derived(Body& b) {
  b.R = to_matrix(b.q);
  if (b.inv_m > 0) {
    // inv_I = R * diag(inv_I_local) * R^T
    M3 r;
    for (int j = 0; j < 3; ++j) {
      V3 col;
      for (int i = 0; i < 3; ++i) {
        const float s = at(b.inv_I_local, 0) * at(b.R.c[0], i) * at(b.R.c[0], j) + at(b.inv_I_local, 1) * at(b.R.c[1], i) * at(b.R.c[1], j) +
                        at(b.inv_I_local, 2) * at(b.R.c[2], i) * at(b.R.c[2], j);
        (i == 0 ? col.x : i == 1 ? col.y : col.z) = s;
      }
      r.c[j] = col;
    }
    b.inv_I = r;
  } else {
    b.inv_I = M3{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}};
  }
  V3 ext;
  if (b.shape == ColliderShape::Box) {
    ext = {std::fabs(b.R.c[0].x) * b.half.x + std::fabs(b.R.c[1].x) * b.half.y + std::fabs(b.R.c[2].x) * b.half.z,
           std::fabs(b.R.c[0].y) * b.half.x + std::fabs(b.R.c[1].y) * b.half.y + std::fabs(b.R.c[2].y) * b.half.z,
           std::fabs(b.R.c[0].z) * b.half.x + std::fabs(b.R.c[1].z) * b.half.y + std::fabs(b.R.c[2].z) * b.half.z};
  } else {
    ext = {b.radius, b.radius, b.radius};
  }
  b.lo = b.pos - ext;
  b.hi = b.pos + ext;
}

// Fills a Body's collider geometry from an entity's Transform + Collider (no dynamics).
Body make_body(Entity e, const Transform& t, const Collider& c) {
  Body b;
  b.e = e;
  b.shape = c.shape == uint32_t(ColliderShape::Sphere) ? ColliderShape::Sphere : ColliderShape::Box;
  b.q = qnorm({t.rotation[0], t.rotation[1], t.rotation[2], t.rotation[3]});
  b.R = to_matrix(b.q);
  const V3 sc = {std::fabs(t.scale[0]), std::fabs(t.scale[1]), std::fabs(t.scale[2])};
  b.half = {std::fabs(c.size[0]) * sc.x, std::fabs(c.size[1]) * sc.y, std::fabs(c.size[2]) * sc.z};
  b.radius = std::fabs(c.size[0]) * std::max({sc.x, sc.y, sc.z});
  b.local_offset = {c.offset[0] * sc.x, c.offset[1] * sc.y, c.offset[2] * sc.z};
  b.pos = v3(t.position) + mul(b.R, b.local_offset);
  update_derived(b);
  return b;
}

constexpr float kMargin = 0.01f;  // contacts are generated this far before surfaces touch (speculative)

struct Contact {
  V3 p;
  float depth = 0;
  V3 rA, rB;
  float n_mass = 0, t1_mass = 0, t2_mass = 0;
  float bias = 0;
  float jn = 0, j1 = 0, j2 = 0;
};
struct Manifold {
  int a = 0, b = 0;
  uint64_t key = 0;
  V3 n, t1, t2;  // n: from a to b
  float e = 0, mu = 0;
  int count = 0;
  Contact c[4];
};

inline void add_contact(Manifold& m, V3 p, float depth) {
  if (m.count < 4) { m.c[m.count].p = p; m.c[m.count].depth = depth; ++m.count; }
}

// ---- narrowphase ----------------------------------------------------------------------------------------------------
bool sphere_sphere(const Body& A, const Body& B, Manifold& m) {
  V3 d = B.pos - A.pos;
  const float dist = len(d), r = A.radius + B.radius;
  if (dist >= r + kMargin) return false;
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
  if (d2 > (B.radius + kMargin) * (B.radius + kMargin)) return false;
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

// Clips the incident face of `inc` against the side planes of the reference face (axis `ri` of `ref`, outward normal nr).
void clip_face(const Body& ref, int ri, V3 nr, const Body& inc, Manifold& m, bool ref_is_a) {
  // incident face: the one of `inc` most anti-parallel to nr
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
  std::array<V3, 16> poly{}, tmp{};
  int n = 4;
  poly[0] = fc + uj + uk;
  poly[1] = fc - uj + uk;
  poly[2] = fc - uj - uk;
  poly[3] = fc + uj - uk;
  // side planes of the reference face
  for (int side = 1; side <= 2 && n > 0; ++side) {
    const int ax = (ri + side) % 3;
    for (int sg = -1; sg <= 1; sg += 2) {
      const V3 pn = ref.R.c[ax] * float(sg);
      const float off = at(ref.half, ax);
      const V3 origin = ref.pos;
      int cnt = 0;
      for (int i = 0; i < n; ++i) {
        const V3 a = poly[i], b = poly[(i + 1) % n];
        const float da = dot(a - origin, pn) - off, db = dot(b - origin, pn) - off;
        if (da <= 0) tmp[cnt++] = a;
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) tmp[cnt++] = a + (b - a) * (da / (da - db));
        if (cnt >= 14) break;
      }
      n = cnt;
      for (int i = 0; i < n; ++i) poly[i] = tmp[i];
      if (n == 0) break;
    }
  }
  const V3 refc = ref.pos + nr * at(ref.half, ri);
  struct P { V3 p; float depth; };
  std::array<P, 16> pts{};
  int pc = 0;
  for (int i = 0; i < n; ++i) {
    const float sep = dot(poly[i] - refc, nr);
    if (sep <= kMargin) pts[pc++] = {poly[i] - nr * (sep * 0.5f), -sep};
  }
  if (pc == 0) return;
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
  (void)ref_is_a;
  for (int i = 0; i < np; ++i) add_contact(m, pts[pick[i]].p, pts[pick[i]].depth);
}

bool box_box(const Body& A, const Body& B, Manifold& m) {
  const V3 d = B.pos - A.pos;
  float face_pen = 1e30f, edge_pen = 1e30f;
  int face_axis = -1, edge_i = -1, edge_j = -1;  // face_axis 0..2 = A's, 3..5 = B's
  V3 face_n, edge_n;
  auto support = [](const Body& b, V3 L) {
    return at(b.half, 0) * std::fabs(dot(b.R.c[0], L)) + at(b.half, 1) * std::fabs(dot(b.R.c[1], L)) + at(b.half, 2) * std::fabs(dot(b.R.c[2], L));
  };
  for (int i = 0; i < 6; ++i) {
    const V3 L = i < 3 ? A.R.c[i] : B.R.c[i - 3];
    const float pen = support(A, L) + support(B, L) - std::fabs(dot(d, L));
    if (pen < -kMargin) return false;
    if (pen < face_pen) { face_pen = pen; face_axis = i; face_n = dot(d, L) >= 0 ? L : -L; }
  }
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) {
      V3 L = cross(A.R.c[i], B.R.c[j]);
      const float l = len(L);
      if (l < 1e-4f) continue;
      L = L * (1.f / l);
      const float pen = support(A, L) + support(B, L) - std::fabs(dot(d, L));
      if (pen < -kMargin) return false;
      if (pen < edge_pen) { edge_pen = pen; edge_i = i; edge_j = j; edge_n = dot(d, L) >= 0 ? L : -L; }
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

bool collide(const Body& A, const Body& B, Manifold& m) {
  const bool as = A.shape == ColliderShape::Sphere, bs = B.shape == ColliderShape::Sphere;
  if (as && bs) return sphere_sphere(A, B, m);
  if (!as && bs) return box_sphere(A, B, m);
  if (as && !bs) {
    if (!box_sphere(B, A, m)) return false;
    m.n = -m.n;
    return true;
  }
  return box_box(A, B, m);
}

inline void tangents(V3 n, V3& t1, V3& t2) {
  t1 = std::fabs(n.x) >= 0.57735f ? V3{n.y, -n.x, 0} : V3{0, n.z, -n.y};
  t1 = norm(t1);
  t2 = cross(n, t1);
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
}

void PhysicsWorld::step(World& world, float dt) { run(world, dt, 1); }

void PhysicsWorld::run(World& world, float dt, int steps) {
  // gather (collect entities first: component access is not allowed while iterating)
  std::vector<Entity> ents;
  world.each<Transform, Collider>([&](Entity e, Transform&, Collider&) { ents.push_back(e); });
  std::vector<Body> bodies;
  bodies.reserve(ents.size());
  const ComponentId rb_id = world.component<RigidBody>();
  for (Entity e : ents) {
    Body b = make_body(e, *world.get<Transform>(e), *world.get<Collider>(e));
    if (world.has_raw(e, rb_id)) {
      const RigidBody& rb = *world.get<RigidBody>(e);
      b.has_rb = true;
      b.type = rb.type == uint32_t(BodyType::Dynamic) ? BodyType::Dynamic : rb.type == uint32_t(BodyType::Kinematic) ? BodyType::Kinematic : BodyType::Static;
      b.restitution = rb.restitution;
      b.friction = rb.friction;
      b.lin_damp = rb.linear_damping;
      b.ang_damp = rb.angular_damping;
      if (b.type != BodyType::Static) { b.v = v3(rb.linear_velocity); b.w = v3(rb.angular_velocity); }
      if (b.type == BodyType::Dynamic && rb.mass > 1e-6f) {
        const float m = rb.mass;
        b.inv_m = 1.f / m;
        if (b.shape == ColliderShape::Sphere) {
          const float i = 0.4f * m * b.radius * b.radius;
          b.inv_I_local = {1.f / i, 1.f / i, 1.f / i};
        } else {
          const V3 f = b.half * 2.f;
          b.inv_I_local = {12.f / (m * (f.y * f.y + f.z * f.z)), 12.f / (m * (f.x * f.x + f.z * f.z)), 12.f / (m * (f.x * f.x + f.y * f.y))};
        }
      } else if (b.type == BodyType::Dynamic) {
        b.type = BodyType::Static;  // zero mass: immovable
      }
      update_derived(b);
    }
    bodies.push_back(b);
  }

  const V3 g = v3(settings.gravity);
  std::unordered_map<uint64_t, ContactEvent> events;
  std::unordered_map<uint64_t, PairImpulses> next;
  for (int step = 0; step < steps; ++step) {
    for (Body& b : bodies) {
      if (b.type == BodyType::Dynamic) {
        b.v += g * dt;
        b.v = b.v * std::max(0.f, 1.f - b.lin_damp * dt);
        b.w = b.w * std::max(0.f, 1.f - b.ang_damp * dt);
      }
    }
    // broadphase: sweep along x
    std::vector<int> order(bodies.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = int(i);
    std::sort(order.begin(), order.end(), [&](int a, int c) { return bodies[a].lo.x < bodies[c].lo.x; });
    std::vector<Manifold> ms;
    for (size_t oi = 0; oi < order.size(); ++oi) {
      for (size_t oj = oi + 1; oj < order.size(); ++oj) {
        int ia = order[oi], ib = order[oj];
        if (bodies[ib].lo.x > bodies[ia].hi.x) break;
        if (bodies[ia].e.index > bodies[ib].e.index) std::swap(ia, ib);
        const Body &A = bodies[ia], &B = bodies[ib];
        if (A.inv_m == 0 && B.inv_m == 0) continue;
        if (A.lo.y > B.hi.y || B.lo.y > A.hi.y || A.lo.z > B.hi.z || B.lo.z > A.hi.z) continue;
        Manifold m;
        if (!collide(A, B, m)) continue;
        m.a = ia;
        m.b = ib;
        m.key = (uint64_t(A.e.index) << 32) | B.e.index;
        m.e = std::max(A.restitution, B.restitution);
        m.mu = std::sqrt(std::max(A.friction, 0.f) * std::max(B.friction, 0.f));
        tangents(m.n, m.t1, m.t2);
        ms.push_back(m);
      }
    }
    // pre-step: effective masses, bias, warm start
    const float beta = 0.2f / dt, slop = 0.005f;
    for (Manifold& m : ms) {
      Body &A = bodies[m.a], &B = bodies[m.b];
      const auto pit = prev_.find(m.key);
      for (int i = 0; i < m.count; ++i) {
        Contact& c = m.c[i];
        c.rA = c.p - A.pos;
        c.rB = c.p - B.pos;
        auto kmass = [&](V3 dir) {
          const V3 ra = cross(c.rA, dir), rb = cross(c.rB, dir);
          const float k = A.inv_m + B.inv_m + dot(cross(mul(A.inv_I, ra), c.rA) + cross(mul(B.inv_I, rb), c.rB), dir);
          return k > 0 ? 1.f / k : 0.f;
        };
        c.n_mass = kmass(m.n);
        c.t1_mass = kmass(m.t1);
        c.t2_mass = kmass(m.t2);
        const V3 dv = B.v + cross(B.w, c.rB) - A.v - cross(A.w, c.rA);
        const float vn = dot(dv, m.n);
        c.bias = c.depth < 0 ? c.depth / dt : std::min(beta * std::max(c.depth - slop, 0.f), 3.f);  // gap: may still close it
        if (vn < -1.f) c.bias = std::max(c.bias, -m.e * vn);
        if (pit != prev_.end()) {
          for (int k = 0; k < pit->second.count; ++k) {
            if (len(v3(pit->second.pos[k]) - c.p) < 0.05f) {
              c.jn = pit->second.p[k][0];
              c.j1 = pit->second.p[k][1];
              c.j2 = pit->second.p[k][2];
              break;
            }
          }
        }
        const V3 P = m.n * c.jn + m.t1 * c.j1 + m.t2 * c.j2;
        A.v -= P * A.inv_m;
        A.w -= mul(A.inv_I, cross(c.rA, P));
        B.v += P * B.inv_m;
        B.w += mul(B.inv_I, cross(c.rB, P));
      }
    }
    for (int it = 0; it < settings.iterations; ++it) {
      for (Manifold& m : ms) {
        Body &A = bodies[m.a], &B = bodies[m.b];
        for (int i = 0; i < m.count; ++i) {
          Contact& c = m.c[i];
          // friction (limited by the current normal impulse)
          for (int ti = 0; ti < 2; ++ti) {
            const V3 t = ti == 0 ? m.t1 : m.t2;
            const V3 dv = B.v + cross(B.w, c.rB) - A.v - cross(A.w, c.rA);
            float& acc = ti == 0 ? c.j1 : c.j2;
            const float lim = m.mu * c.jn;
            const float old = acc;
            acc = std::clamp(old - dot(dv, t) * (ti == 0 ? c.t1_mass : c.t2_mass), -lim, lim);
            const V3 P = t * (acc - old);
            A.v -= P * A.inv_m; A.w -= mul(A.inv_I, cross(c.rA, P));
            B.v += P * B.inv_m; B.w += mul(B.inv_I, cross(c.rB, P));
          }
          const V3 dv = B.v + cross(B.w, c.rB) - A.v - cross(A.w, c.rA);
          const float vn = dot(dv, m.n);
          const float old = c.jn;
          c.jn = std::max(old + (c.bias - vn) * c.n_mass, 0.f);
          const V3 P = m.n * (c.jn - old);
          A.v -= P * A.inv_m; A.w -= mul(A.inv_I, cross(c.rA, P));
          B.v += P * B.inv_m; B.w += mul(B.inv_I, cross(c.rB, P));
        }
      }
    }
    // store warm-start data and events
    for (const Manifold& m : ms) {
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
      next[m.key] = pi;
      ContactEvent ev{};
      ev.a = bodies[m.a].e;
      ev.b = bodies[m.b].e;
      put(ev.point, m.c[di].p);
      put(ev.normal, m.n);
      ev.depth = deepest;
      ev.impulse = total;
      events[m.key] = ev;
    }
    prev_.swap(next);
    next.clear();
    // integrate
    for (Body& b : bodies) {
      if (b.type == BodyType::Static) continue;
      b.pos += b.v * dt;
      const Quat dq = qmul(Quat{b.w.x, b.w.y, b.w.z, 0}, b.q);
      b.q = qnorm(Quat{b.q.x + 0.5f * dt * dq.x, b.q.y + 0.5f * dt * dq.y, b.q.z + 0.5f * dt * dq.z, b.q.w + 0.5f * dt * dq.w});
      update_derived(b);
    }
  }
  // write back
  for (const Body& b : bodies) {
    if (b.type == BodyType::Static) continue;
    Transform* t = world.get<Transform>(b.e);
    put(t->position, b.pos - mul(b.R, b.local_offset));
    t->rotation[0] = b.q.x; t->rotation[1] = b.q.y; t->rotation[2] = b.q.z; t->rotation[3] = b.q.w;
    RigidBody* rb = world.get<RigidBody>(b.e);
    put(rb->linear_velocity, b.v);
    put(rb->angular_velocity, b.w);
  }
  events_.clear();
  for (auto& [k, ev] : events) events_.push_back(ev);
  std::sort(events_.begin(), events_.end(), [](const ContactEvent& x, const ContactEvent& y) {
    return x.a.index != y.a.index ? x.a.index < y.a.index : x.b.index < y.b.index;
  });
}

// ---- queries ---------------------------------------------------------------------------------------------------------
bool PhysicsWorld::raycast(World& world, const float origin[3], const float dir[3], float max_distance, RayHit* hit) const {
  const V3 o = v3(origin), d = norm(v3(dir));
  float best = max_distance;
  bool found = false;
  RayHit out;
  std::vector<Entity> ents;
  world.each<Transform, Collider>([&](Entity e, Transform&, Collider&) { ents.push_back(e); });
  for (Entity e : ents) {
    const Body b = make_body(e, *world.get<Transform>(e), *world.get<Collider>(e));
    float t = 0;
    V3 n;
    if (b.shape == ColliderShape::Sphere) {
      const V3 oc = o - b.pos;
      const float bq = dot(oc, d), cq = dot(oc, oc) - b.radius * b.radius;
      const float disc = bq * bq - cq;
      if (disc < 0) continue;
      const float sq = std::sqrt(disc);
      t = -bq - sq;
      if (t < 0) t = -bq + sq;
      if (t < 0 || t > best) continue;
      n = norm(o + d * t - b.pos);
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
