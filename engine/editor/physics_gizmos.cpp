#include "editor/physics_gizmos.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "physics/physics.h"

namespace ignis::editor {
namespace {

constexpr float kPi = 3.14159265f;

struct Frame {
  float o[3] = {0, 0, 0};
  float ax[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};  // world directions of local x, y, z
};

float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void cross3(const float* a, const float* b, float* o) {
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}
float len3(const float* a) { return std::sqrt(dot3(a, a)); }
void norm3(float* a, const float* fallback) {
  const float l = len3(a);
  if (l < 1e-8f) { std::memcpy(a, fallback, 12); return; }
  for (int i = 0; i < 3; ++i) a[i] /= l;
}

Frame frame_of(const Document& d, Entity e) {
  Frame f;
  if (!e.valid()) return f;
  const auto* wm = const_cast<World&>(d.world).get<WorldMatrix>(e);
  if (!wm) return f;
  for (int j = 0; j < 3; ++j) {
    f.o[j] = wm->m.at(j, 3);
    for (int i = 0; i < 3; ++i) f.ax[j][i] = wm->m.at(i, j);
    const float up[3] = {j == 0 ? 1.f : 0.f, j == 1 ? 1.f : 0.f, j == 2 ? 1.f : 0.f};
    norm3(f.ax[j], up);
  }
  return f;
}
void to_world(const Frame& f, const float* l, float* w) {
  for (int i = 0; i < 3; ++i) w[i] = f.o[i] + l[0] * f.ax[0][i] + l[1] * f.ax[1][i] + l[2] * f.ax[2][i];
}
void to_local(const Frame& f, const float* w, float* l) {
  const float r[3] = {w[0] - f.o[0], w[1] - f.o[1], w[2] - f.o[2]};
  for (int i = 0; i < 3; ++i) l[i] = dot3(r, f.ax[i]);
}
void dir_world(const Frame& f, const float* l, float* w) {
  for (int i = 0; i < 3; ++i) w[i] = l[0] * f.ax[0][i] + l[1] * f.ax[1][i] + l[2] * f.ax[2][i];
}
void dir_local(const Frame& f, const float* w, float* l) {
  for (int i = 0; i < 3; ++i) l[i] = dot3(w, f.ax[i]);
}

struct Pen {
  LineSink& out;
  float col[4];
  float width = 1.f;
  void line(const float* a, const float* b) { out.line(a, b, col, width); }
  void cross(const float* p, float r) {
    for (int i = 0; i < 3; ++i) {
      float a[3] = {p[0], p[1], p[2]}, b[3] = {p[0], p[1], p[2]};
      a[i] -= r;
      b[i] += r;
      line(a, b);
    }
  }
  // arc around `c` in the plane spanned by unit vectors u, v, from angle a0 to a1
  void arc(const float* c, const float* u, const float* v, float r, float a0, float a1, int segs = 24) {
    float prev[3];
    for (int k = 0; k <= segs; ++k) {
      const float a = a0 + (a1 - a0) * float(k) / float(segs);
      float p[3];
      for (int i = 0; i < 3; ++i) p[i] = c[i] + (u[i] * std::cos(a) + v[i] * std::sin(a)) * r;
      if (k) line(prev, p);
      std::memcpy(prev, p, sizeof prev);
    }
  }
  void circle(const float* c, const float* u, const float* v, float r) { arc(c, u, v, r, 0, 2 * kPi, 32); }
};

void perp(const float* n, float* u, float* v) {
  const float helper[3] = {std::fabs(n[1]) < 0.9f ? 0.f : 1.f, std::fabs(n[1]) < 0.9f ? 1.f : 0.f, 0.f};
  cross3(n, helper, u);
  norm3(u, helper);
  cross3(n, u, v);
  norm3(v, helper);
}

bool mesh_bounds(const Document& d, Entity e, float lo[3], float hi[3]) {
  auto* mr = const_cast<World&>(d.world).get<MeshRenderer>(e);
  if (!mr || mr->mesh >= d.assets.meshes.size()) return false;
  lo[0] = lo[1] = lo[2] = 1e30f;
  hi[0] = hi[1] = hi[2] = -1e30f;
  for (const SubMesh& sm : d.assets.meshes[mr->mesh].submeshes)
    for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], sm.bmin[a]); hi[a] = std::max(hi[a], sm.bmax[a]); }
  return lo[0] <= hi[0];
}

}  // namespace

// ---- colliders -------------------------------------------------------------------------------------------------------------------------
void draw_collider(const Document& d, uint64_t uid, LineSink& out, bool selected) {
  Entity e = d.find(uid);
  auto& w = const_cast<World&>(d.world);
  auto* c = w.get<Collider>(e);
  auto* t = w.get<Transform>(e);
  if (!c || !t) return;
  const Frame f = frame_of(d, e);
  auto* rb = w.get<RigidBody>(e);
  Pen pen{out, {0.35f, 0.6f, 1.f, selected ? 0.95f : 0.5f}, selected ? 1.5f : 1.f};
  if (c->trigger) { pen.col[0] = 1.f; pen.col[1] = 0.4f; pen.col[2] = 0.9f; }
  else if (rb && rb->type == uint32_t(BodyType::Dynamic)) { pen.col[0] = 0.4f; pen.col[1] = 0.95f; pen.col[2] = 0.5f; }
  else if (rb && rb->type == uint32_t(BodyType::Kinematic)) { pen.col[0] = 0.4f; pen.col[1] = 0.9f; pen.col[2] = 0.9f; }
  const float sx = std::fabs(t->scale[0]), sy = std::fabs(t->scale[1]), sz = std::fabs(t->scale[2]);
  const float off[3] = {c->offset[0] * t->scale[0], c->offset[1] * t->scale[1], c->offset[2] * t->scale[2]};
  float centre[3];
  to_world(f, off, centre);
  const ColliderShape shape = ColliderShape(c->shape);
  if (shape == ColliderShape::Box) {
    const float h[3] = {c->size[0] * sx, c->size[1] * sy, c->size[2] * sz};
    float p[8][3];
    for (int k = 0; k < 8; ++k) {
      const float l[3] = {off[0] + ((k & 1) ? h[0] : -h[0]), off[1] + ((k & 2) ? h[1] : -h[1]), off[2] + ((k & 4) ? h[2] : -h[2])};
      to_world(f, l, p[k]);
    }
    static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto& ed : edges) pen.line(p[ed[0]], p[ed[1]]);
  } else if (shape == ColliderShape::Sphere) {
    const float r = c->size[0] * std::max({sx, sy, sz});
    pen.circle(centre, f.ax[0], f.ax[1], r);
    pen.circle(centre, f.ax[0], f.ax[2], r);
    pen.circle(centre, f.ax[1], f.ax[2], r);
  } else if (shape == ColliderShape::Capsule) {
    const float r = c->size[0] * std::max(sx, sz), hl = c->size[1] * sy;
    float top[3], bot[3];
    for (int i = 0; i < 3; ++i) { top[i] = centre[i] + f.ax[1][i] * hl; bot[i] = centre[i] - f.ax[1][i] * hl; }
    pen.circle(top, f.ax[0], f.ax[2], r);
    pen.circle(bot, f.ax[0], f.ax[2], r);
    pen.arc(top, f.ax[0], f.ax[1], r, 0, kPi, 12);
    pen.arc(top, f.ax[2], f.ax[1], r, 0, kPi, 12);
    pen.arc(bot, f.ax[0], f.ax[1], r, kPi, 2 * kPi, 12);
    pen.arc(bot, f.ax[2], f.ax[1], r, kPi, 2 * kPi, 12);
    for (int s = 0; s < 4; ++s) {
      const float* u = (s & 1) ? f.ax[2] : f.ax[0];
      const float sg = (s & 2) ? -r : r;
      float a[3], b[3];
      for (int i = 0; i < 3; ++i) { a[i] = top[i] + u[i] * sg; b[i] = bot[i] + u[i] * sg; }
      pen.line(a, b);
    }
  } else {  // mesh / hull / compound: the render bounds, dashed-looking by being thin
    float lo[3], hi[3];
    if (!mesh_bounds(d, e, lo, hi)) return;
    float p[8][3];
    for (int k = 0; k < 8; ++k) {
      const float l[3] = {((k & 1) ? hi[0] : lo[0]) * t->scale[0], ((k & 2) ? hi[1] : lo[1]) * t->scale[1], ((k & 4) ? hi[2] : lo[2]) * t->scale[2]};
      to_world(f, l, p[k]);
    }
    static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto& ed : edges) pen.line(p[ed[0]], p[ed[1]]);
  }
}

// ---- joints ----------------------------------------------------------------------------------------------------------------------------
namespace {
struct JointGeo {
  const Joint* j = nullptr;
  Frame fa, fb;
  bool a_world = true, b_world = true;
  float pa[3], pb[3];     // anchors, world
  float xa[3], xb[3];     // axes, world (unit)
};

bool joint_geo(const Document& d, uint64_t uid, JointGeo* g) {
  Entity e = d.find(uid);
  auto* j = const_cast<World&>(d.world).get<Joint>(e);
  if (!j) return false;
  g->j = j;
  const bool aw = !j->a.valid() || !d.world.alive(j->a), bw = !j->b.valid() || !d.world.alive(j->b);
  g->a_world = aw;
  g->b_world = bw;
  g->fa = aw ? Frame{} : frame_of(d, j->a);
  g->fb = bw ? Frame{} : frame_of(d, j->b);
  to_world(g->fa, j->anchor_a, g->pa);
  to_world(g->fb, j->anchor_b, g->pb);
  const float up[3] = {0, 1, 0};
  float la[3] = {j->axis_a[0], j->axis_a[1], j->axis_a[2]}, lb[3] = {j->axis_b[0], j->axis_b[1], j->axis_b[2]};
  norm3(la, up);
  norm3(lb, up);
  dir_world(g->fa, la, g->xa);
  dir_world(g->fb, lb, g->xb);
  return true;
}
void axis_point(const float* p, const float* dir, float s, float* out) {
  for (int i = 0; i < 3; ++i) out[i] = p[i] + dir[i] * s;
}
}  // namespace

void draw_joint(const Document& d, uint64_t uid, LineSink& out, bool selected) {
  JointGeo g;
  if (!joint_geo(d, uid, &g)) return;
  const Joint& j = *g.j;
  const float al = selected ? 0.95f : 0.55f;
  Pen pen{out, {1.f, 0.82f, 0.25f, al}, selected ? 1.5f : 1.f};
  const JointType type = JointType(j.type);
  const float s = 0.12f;
  if (type == JointType::Pulley) {
    pen.cross(g.pa, s);
    pen.cross(g.pb, s);
    pen.line(g.pa, j.axis_a);
    pen.line(g.pb, j.axis_b);
    pen.line(j.axis_a, j.axis_b);
    pen.cross(j.axis_a, s * 1.5f);
    pen.cross(j.axis_b, s * 1.5f);
    return;
  }
  pen.cross(g.pa, s);
  pen.cross(g.pb, s);
  Pen link = pen;
  link.col[0] = 0.7f; link.col[1] = 0.7f; link.col[2] = 0.75f; link.col[3] *= 0.7f;
  link.line(g.pa, g.pb);
  const float L = 0.6f;
  float tip[3];
  switch (type) {
    case JointType::Ball: break;
    case JointType::Hinge: {
      axis_point(g.pa, g.xa, L, tip);
      float back[3];
      axis_point(g.pa, g.xa, -L, back);
      pen.line(back, tip);
      if (j.limit_min != j.limit_max) {
        float u[3], v[3];
        perp(g.xa, u, v);
        pen.arc(g.pa, u, v, 0.35f, j.limit_min, j.limit_max, 20);
        for (float ang : {j.limit_min, j.limit_max}) {  // the two ends of the range
          float rim[3];
          for (int i = 0; i < 3; ++i) rim[i] = g.pa[i] + (u[i] * std::cos(ang) + v[i] * std::sin(ang)) * 0.35f;
          pen.line(g.pa, rim);
        }
      }
      break;
    }
    case JointType::Slider: {
      float lo[3], hi[3];
      axis_point(g.pa, g.xa, j.limit_min != j.limit_max ? j.limit_min : -L, lo);
      axis_point(g.pa, g.xa, j.limit_min != j.limit_max ? j.limit_max : L, hi);
      pen.line(lo, hi);
      pen.cross(lo, s * 0.6f);
      pen.cross(hi, s * 0.6f);
      break;
    }
    case JointType::Distance: break;
    case JointType::Fixed: {
      float p[3];
      for (int i = 0; i < 3; ++i) p[i] = (g.pa[i] + g.pb[i]) * 0.5f;
      pen.cross(p, s * 0.7f);
      break;
    }
    case JointType::Cone: {
      axis_point(g.pa, g.xa, 0.6f, tip);
      pen.line(g.pa, tip);
      if (j.limit_max > 0.f) {
        const float ang = std::min(j.limit_max, 1.5f), r = std::tan(ang) * 0.6f;
        float u[3], v[3], c[3];
        perp(g.xa, u, v);
        axis_point(g.pa, g.xa, 0.6f, c);
        pen.circle(c, u, v, r);
        for (int k = 0; k < 4; ++k) {
          const float a = float(k) * kPi * 0.5f;
          float rim[3];
          for (int i = 0; i < 3; ++i) rim[i] = c[i] + (u[i] * std::cos(a) + v[i] * std::sin(a)) * r;
          pen.line(g.pa, rim);
        }
      }
      break;
    }
    case JointType::Gear: {
      float u[3], v[3];
      perp(g.xa, u, v);
      pen.circle(g.pa, u, v, 0.25f);
      axis_point(g.pa, g.xa, L * 0.6f, tip);
      pen.line(g.pa, tip);
      perp(g.xb, u, v);
      pen.circle(g.pb, u, v, 0.25f * (j.limit_max > 0.f ? 1.f / j.limit_max : 1.f));
      axis_point(g.pb, g.xb, L * 0.6f, tip);
      pen.line(g.pb, tip);
      break;
    }
    case JointType::SixDof: {
      for (int i = 0; i < 3; ++i) {
        const float r = j.axis_a[i];
        float a[3], b[3];
        if (r > 0.f) {
          axis_point(g.pa, g.fa.ax[i], -r, a);
          axis_point(g.pa, g.fa.ax[i], r, b);
          pen.line(a, b);
          pen.cross(a, s * 0.4f);
          pen.cross(b, s * 0.4f);
        } else if (r < 0.f) {
          axis_point(g.pa, g.fa.ax[i], -0.5f, a);
          axis_point(g.pa, g.fa.ax[i], 0.5f, b);
          Pen faint = pen;
          faint.col[3] *= 0.5f;
          faint.line(a, b);
        }
        const float rr = j.axis_b[i];
        if (rr != 0.f) {
          const float* n = g.fa.ax[i];
          float u[3], v[3];
          perp(n, u, v);
          if (rr > 0.f) pen.arc(g.pa, u, v, 0.25f + 0.05f * float(i), -rr, rr, 16);
          else pen.circle(g.pa, u, v, 0.25f + 0.05f * float(i));
        }
      }
      break;
    }
    default: break;
  }
  if (type == JointType::Hinge || type == JointType::Gear || type == JointType::Cone) {
    Pen b = pen;
    b.col[3] *= 0.6f;
    axis_point(g.pb, g.xb, L * 0.5f, tip);
    b.line(g.pb, tip);
  }
}

// ---- handles ---------------------------------------------------------------------------------------------------------------------------
std::vector<JointHandle> joint_handles(const Document& d, uint64_t uid) {
  JointGeo g;
  std::vector<JointHandle> hs;
  if (!joint_geo(d, uid, &g)) return hs;
  const Joint& j = *g.j;
  const JointType type = JointType(j.type);
  auto add = [&](HandleKind k, const float* p) {
    JointHandle h{k, {p[0], p[1], p[2]}};
    hs.push_back(h);
  };
  if (type == JointType::Pulley) {
    add(HandleKind::AnchorA, g.pa);
    add(HandleKind::AnchorB, g.pb);
    add(HandleKind::PulleyA, j.axis_a);
    add(HandleKind::PulleyB, j.axis_b);
    return hs;
  }
  if (type != JointType::Gear) {
    add(HandleKind::AnchorA, g.pa);
    add(HandleKind::AnchorB, g.pb);
  }
  float p[3];
  if (type == JointType::Hinge || type == JointType::Slider || type == JointType::Cone || type == JointType::Gear) {
    axis_point(g.pa, g.xa, 0.6f, p);
    add(HandleKind::AxisA, p);
  }
  if (type == JointType::Hinge || type == JointType::Cone || type == JointType::Gear) {
    axis_point(g.pb, g.xb, 0.5f, p);
    add(HandleKind::AxisB, p);
  }
  return hs;
}

bool drag_joint_handle(Document& d, uint64_t uid, HandleKind kind, const float w[3]) {
  JointGeo g;
  if (!joint_geo(d, uid, &g)) return false;
  Joint j = *g.j;
  switch (kind) {
    case HandleKind::AnchorA: to_local(g.fa, w, j.anchor_a); break;
    case HandleKind::AnchorB: to_local(g.fb, w, j.anchor_b); break;
    case HandleKind::PulleyA: std::memcpy(j.axis_a, w, 12); break;
    case HandleKind::PulleyB: std::memcpy(j.axis_b, w, 12); break;
    case HandleKind::AxisA:
    case HandleKind::AxisB: {
      const bool a = kind == HandleKind::AxisA;
      const float* from = a ? g.pa : g.pb;
      float dir[3] = {w[0] - from[0], w[1] - from[1], w[2] - from[2]};
      if (len3(dir) < 1e-4f) return false;
      float l[3];
      dir_local(a ? g.fa : g.fb, dir, l);
      norm3(l, dir);
      std::memcpy(a ? j.axis_a : j.axis_b, l, 12);
      break;
    }
  }
  return d.set_component(uid, d.world.component<Joint>(), &j);
}

// ---- presets ---------------------------------------------------------------------------------------------------------------------------
const char* preset_name(PhysicsPreset p) {
  switch (p) {
    case PhysicsPreset::StaticBox: return "Static box collider";
    case PhysicsPreset::DynamicBox: return "Dynamic box body";
    case PhysicsPreset::DynamicSphere: return "Dynamic sphere body";
    case PhysicsPreset::DynamicCapsule: return "Dynamic capsule body";
    case PhysicsPreset::TriggerBox: return "Trigger volume";
    case PhysicsPreset::BallJoint: return "Ball joint";
    case PhysicsPreset::HingeJoint: return "Hinge joint";
    case PhysicsPreset::SliderJoint: return "Slider joint";
    case PhysicsPreset::FixedJoint: return "Fixed joint";
    case PhysicsPreset::DistanceJoint: return "Distance joint";
    case PhysicsPreset::ConeJoint: return "Cone (swing/twist) joint";
    case PhysicsPreset::PulleyJoint: return "Pulley joint";
    case PhysicsPreset::GearJoint: return "Gear joint";
    case PhysicsPreset::SixDofJoint: return "6-DOF joint";
  }
  return "";
}

bool is_joint_preset(PhysicsPreset p) { return p >= PhysicsPreset::BallJoint; }

bool add_body_preset(Document& d, uint64_t uid, PhysicsPreset p) {
  Entity e = d.find(uid);
  if (!e.valid() || is_joint_preset(p)) return false;
  float lo[3] = {-0.5f, -0.5f, -0.5f}, hi[3] = {0.5f, 0.5f, 0.5f};
  mesh_bounds(d, e, lo, hi);
  float c[3], h[3];
  for (int i = 0; i < 3; ++i) {
    c[i] = (lo[i] + hi[i]) * 0.5f;
    h[i] = (hi[i] - lo[i]) * 0.5f;
    if (h[i] < 0.1f) {  // a flat mesh (a plane): give it thickness, below the surface, so bodies cannot tunnel through it
      if (i == 1) c[i] -= 0.1f - h[i];
      h[i] = 0.1f;
    }
  }
  Collider col;
  std::memcpy(col.offset, c, 12);
  switch (p) {
    case PhysicsPreset::DynamicSphere:
      col.shape = uint32_t(ColliderShape::Sphere);
      col.size[0] = std::max({h[0], h[1], h[2]});
      break;
    case PhysicsPreset::DynamicCapsule: {
      col.shape = uint32_t(ColliderShape::Capsule);
      const float r = std::max(h[0], h[2]);
      col.size[0] = r;
      col.size[1] = std::max(h[1] - r, 0.f);
      break;
    }
    default:
      col.shape = uint32_t(ColliderShape::Box);
      std::memcpy(col.size, h, 12);
  }
  if (p == PhysicsPreset::TriggerBox) col.trigger = 1;
  const ComponentId cc = d.world.component<Collider>(), rc = d.world.component<RigidBody>();
  d.begin_edit(std::string("Add ") + preset_name(p));
  if (!d.world.has_raw(e, cc)) d.add_component(uid, cc);
  d.set_component(uid, cc, &col);
  const bool dynamic = p == PhysicsPreset::DynamicBox || p == PhysicsPreset::DynamicSphere || p == PhysicsPreset::DynamicCapsule;
  if (dynamic) {
    RigidBody rb;
    if (!d.world.has_raw(e, rc)) d.add_component(uid, rc);
    d.set_component(uid, rc, &rb);
  }
  d.end_edit();
  return true;
}

uint64_t create_joint_preset(Document& d, PhysicsPreset p, uint64_t a, uint64_t b) {
  if (!is_joint_preset(p)) return 0;
  if (a && !d.exists(a)) a = 0;
  if (b && !d.exists(b)) b = 0;
  d.update();
  const Frame fa = a ? frame_of(d, d.find(a)) : Frame{}, fb = b ? frame_of(d, d.find(b)) : Frame{};
  float pivot[3];
  if (a && b) for (int i = 0; i < 3; ++i) pivot[i] = (fa.o[i] + fb.o[i]) * 0.5f;
  else std::memcpy(pivot, a ? fa.o : fb.o, 12);
  Joint j;
  j.a = a ? d.find(a) : Entity{};
  j.b = b ? d.find(b) : Entity{};
  to_local(fa, pivot, j.anchor_a);
  to_local(fb, pivot, j.anchor_b);
  auto set_axis = [&](const float* world_dir) {
    dir_local(fa, world_dir, j.axis_a);
    dir_local(fb, world_dir, j.axis_b);
  };
  const float up[3] = {0, 1, 0}, xdir[3] = {1, 0, 0};
  switch (p) {
    case PhysicsPreset::BallJoint: j.type = uint32_t(JointType::Ball); break;
    case PhysicsPreset::HingeJoint: j.type = uint32_t(JointType::Hinge); set_axis(up); break;
    case PhysicsPreset::SliderJoint: j.type = uint32_t(JointType::Slider); set_axis(xdir); j.limit_min = -1.f; j.limit_max = 1.f; break;
    case PhysicsPreset::FixedJoint: j.type = uint32_t(JointType::Fixed); break;
    case PhysicsPreset::DistanceJoint: j.type = uint32_t(JointType::Distance); break;
    case PhysicsPreset::ConeJoint: j.type = uint32_t(JointType::Cone); set_axis(up); j.limit_max = 0.8f; j.limit_min = 0.5f; break;
    case PhysicsPreset::PulleyJoint: {
      j.type = uint32_t(JointType::Pulley);
      j.limit_max = 1.f;
      for (int i = 0; i < 3; ++i) {  // pulleys above each body
        j.axis_a[i] = (a ? fa.o[i] : pivot[i]) + (i == 1 ? 3.f : 0.f);
        j.axis_b[i] = (b ? fb.o[i] : pivot[i]) + (i == 1 ? 3.f : 0.f);
      }
      if (a) std::memset(j.anchor_a, 0, 12);
      if (b) std::memset(j.anchor_b, 0, 12);
      break;
    }
    case PhysicsPreset::GearJoint: j.type = uint32_t(JointType::Gear); set_axis(up); j.limit_max = 1.f; break;
    case PhysicsPreset::SixDofJoint:
      j.type = uint32_t(JointType::SixDof);
      j.axis_a[0] = j.axis_a[1] = j.axis_a[2] = 0.f;  // linear: locked
      j.axis_b[0] = j.axis_b[1] = j.axis_b[2] = 0.5f;  // angular: +-0.5 rad about each axis
      break;
    default: break;
  }
  Transform t;
  std::memcpy(t.position, pivot, 12);
  const ComponentId jc = d.world.component<Joint>();
  d.begin_edit(std::string("Create ") + preset_name(p));
  const uint64_t u = d.create_entity(preset_name(p), 0, &t);
  d.add_component(u, jc);
  d.set_component(u, jc, &j);
  d.end_edit();
  d.update();
  return u;
}

}  // namespace ignis::editor
