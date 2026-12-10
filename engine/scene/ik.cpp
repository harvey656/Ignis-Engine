#include "scene/ik.h"

#include <algorithm>
#include <cmath>

namespace ignis {
namespace {

struct V { float x = 0, y = 0, z = 0; };
V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float len(V a) { return std::sqrt(dot(a, a)); }
V norm(V a, V fallback = {0, 1, 0}) { const float l = len(a); return l > 1e-9f ? a * (1.f / l) : fallback; }
V pos_of(const WorldMatrix& w) { return {w.m.m[12], w.m.m[13], w.m.m[14]}; }

struct Q { float x = 0, y = 0, z = 0, w = 1; };
Q mul(Q a, Q b) { return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z}; }
Q conj(Q a) { return {-a.x, -a.y, -a.z, a.w}; }
Q normalize(Q a) { const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z + a.w * a.w); return l > 1e-12f ? Q{a.x / l, a.y / l, a.z / l, a.w / l} : Q{}; }
V rotate(Q q, V v) {
  const V u{q.x, q.y, q.z};
  return v + cross(u, cross(u, v) + v * q.w) * 2.f;
}
// the shortest rotation taking unit vector a to unit vector b
Q from_to(V a, V b) {
  const float d = dot(a, b);
  if (d > 0.999999f) return Q{};
  if (d < -0.999999f) {   // opposite: any perpendicular axis
    V axis = cross(V{1, 0, 0}, a);
    if (len(axis) < 1e-4f) axis = cross(V{0, 1, 0}, a);
    axis = norm(axis);
    return {axis.x, axis.y, axis.z, 0.f};
  }
  const V c = cross(a, b);
  return normalize({c.x, c.y, c.z, 1.f + d});
}
Q nlerp(Q a, Q b, float t) {
  if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.f) b = {-b.x, -b.y, -b.z, -b.w};
  return normalize({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
}
Q world_rot(const WorldMatrix& w) { const Transform t = decompose(w.m); return normalize({t.rotation[0], t.rotation[1], t.rotation[2], t.rotation[3]}); }
Q local_rot(const Transform& t) { return normalize({t.rotation[0], t.rotation[1], t.rotation[2], t.rotation[3]}); }
void set_rot(Transform* t, Q q) { t->rotation[0] = q.x; t->rotation[1] = q.y; t->rotation[2] = q.z; t->rotation[3] = q.w; }

// world rotation of an entity's parent (identity for none)
Q parent_rot(World& world, Entity e) {
  const Parent* p = world.get<Parent>(e);
  if (!p || !p->entity.valid() || !world.alive(p->entity)) return Q{};
  const WorldMatrix* pw = world.get<WorldMatrix>(p->entity);
  return pw ? world_rot(*pw) : Q{};
}
bool descends_from(World& world, Entity e, Entity ancestor) {
  for (int guard = 0; guard < 256; ++guard) {
    const Parent* p = world.get<Parent>(e);
    if (!p || !p->entity.valid() || !world.alive(p->entity)) return false;
    if (p->entity == ancestor) return true;
    e = p->entity;
  }
  return false;
}

}  // namespace

bool solve_two_bone_ik(World& world, const TwoBoneIk& ik) {
  if (!world.alive(ik.root) || !world.alive(ik.mid) || !world.alive(ik.end)) return false;
  if (ik.root == ik.mid || ik.mid == ik.end || !descends_from(world, ik.mid, ik.root) || !descends_from(world, ik.end, ik.mid)) return false;
  const WorldMatrix *wr = world.get<WorldMatrix>(ik.root), *wm = world.get<WorldMatrix>(ik.mid), *we = world.get<WorldMatrix>(ik.end);
  Transform *tr = world.get<Transform>(ik.root), *tm = world.get<Transform>(ik.mid);
  if (!wr || !wm || !we || !tr || !tm) return false;
  const float weight = std::clamp(ik.weight, 0.f, 1.f);
  if (weight <= 0.f) return true;

  const V p0 = pos_of(*wr), p1 = pos_of(*wm), p2 = pos_of(*we), target{ik.target[0], ik.target[1], ik.target[2]};
  const float a = len(p1 - p0), b = len(p2 - p1);
  if (a < 1e-6f || b < 1e-6f) return false;
  V to_target = target - p0;
  float d = len(to_target);
  if (d < 1e-6f) return false;
  const V axis = to_target * (1.f / d);
  d = std::clamp(d, std::fabs(a - b) + 1e-4f, a + b - 1e-4f);
  const V end_goal = p0 + axis * d;
  // bend direction: toward the pole (or the current knee), perpendicular to the root -> target axis
  V bend = ik.use_pole ? V{ik.pole[0], ik.pole[1], ik.pole[2]} - p0 : p1 - p0;
  bend = bend - axis * dot(bend, axis);
  if (len(bend) < 1e-5f) {   // pole / knee on the axis: use any perpendicular, preferring one close to the current bend
    bend = p1 - p0;
    bend = bend - axis * dot(bend, axis);
    if (len(bend) < 1e-5f) bend = cross(axis, std::fabs(axis.y) < 0.9f ? V{0, 1, 0} : V{1, 0, 0});
  }
  bend = norm(bend);
  const float cos_a = std::clamp((a * a + d * d - b * b) / (2.f * a * d), -1.f, 1.f), sin_a = std::sqrt(std::max(0.f, 1.f - cos_a * cos_a));
  const V mid_goal = p0 + axis * (a * cos_a) + bend * (a * sin_a);

  const Q root_world = world_rot(*wr), mid_world = world_rot(*wm), root_parent = parent_rot(world, ik.root), mid_parent = parent_rot(world, ik.mid);
  const Q delta_root = from_to(norm(p1 - p0), norm(mid_goal - p0));
  const V forearm_now = rotate(delta_root, norm(p2 - p1));
  const Q delta_mid = from_to(forearm_now, norm(end_goal - mid_goal));
  const Q root_new = normalize(mul(delta_root, root_world));
  const Q mid_new = normalize(mul(delta_mid, mul(delta_root, mid_world)));
  const Q mid_parent_new = normalize(mul(delta_root, mid_parent));   // the bones between root and mid turn with the root
  const Q root_local = normalize(mul(conj(root_parent), root_new));
  const Q mid_local = normalize(mul(conj(mid_parent_new), mid_new));
  set_rot(tr, nlerp(local_rot(*tr), root_local, weight));
  set_rot(tm, nlerp(local_rot(*tm), mid_local, weight));
  return true;
}

bool solve_look_at_ik(World& world, const LookAtIk& ik) {
  if (!world.alive(ik.joint)) return false;
  const WorldMatrix* w = world.get<WorldMatrix>(ik.joint);
  Transform* t = world.get<Transform>(ik.joint);
  if (!w || !t) return false;
  const float weight = std::clamp(ik.weight, 0.f, 1.f);
  if (weight <= 0.f) return true;
  const V axis_local = norm({ik.axis[0], ik.axis[1], ik.axis[2]}, V{0, 0, -1});
  const Q rot = world_rot(*w);
  const V now = norm(rotate(rot, axis_local));
  const V want = norm(V{ik.target[0], ik.target[1], ik.target[2]} - pos_of(*w), now);
  Q delta = from_to(now, want);
  if (ik.max_angle > 0.f) {   // limit the turn
    const float angle = 2.f * std::acos(std::clamp(std::fabs(delta.w), 0.f, 1.f));
    if (angle > ik.max_angle) {   // exact: keep the axis, shrink the angle
      if (delta.w < 0.f) delta = {-delta.x, -delta.y, -delta.z, -delta.w};
      const float sn = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
      if (sn > 1e-8f) {
        const float h = 0.5f * ik.max_angle, k = std::sin(h) / sn;
        delta = {delta.x * k, delta.y * k, delta.z * k, std::cos(h)};
      }
    }
  }
  const Q world_new = normalize(mul(delta, rot));
  set_rot(t, nlerp(local_rot(*t), normalize(mul(conj(parent_rot(world, ik.joint)), world_new)), weight));
  return true;
}

uint32_t IkSystem::add(const TwoBoneIk& ik) { two_.push_back({next_, ik}); return next_++; }
uint32_t IkSystem::add(const LookAtIk& ik) { look_.push_back({next_, ik}); return next_++; }

bool IkSystem::set_target(uint32_t handle, const float target[3], const float* pole, float weight) {
  for (Two& t : two_)
    if (t.id == handle) {
      for (int i = 0; i < 3; ++i) t.ik.target[i] = target[i];
      if (pole) { for (int i = 0; i < 3; ++i) t.ik.pole[i] = pole[i]; t.ik.use_pole = true; }
      if (weight >= 0.f) t.ik.weight = weight;
      return true;
    }
  for (Look& l : look_)
    if (l.id == handle) {
      for (int i = 0; i < 3; ++i) l.ik.target[i] = target[i];
      if (weight >= 0.f) l.ik.weight = weight;
      return true;
    }
  return false;
}

bool IkSystem::remove(uint32_t handle) {
  const size_t n = size();
  two_.erase(std::remove_if(two_.begin(), two_.end(), [&](const Two& t) { return t.id == handle; }), two_.end());
  look_.erase(std::remove_if(look_.begin(), look_.end(), [&](const Look& l) { return l.id == handle; }), look_.end());
  return size() != n;
}

void IkSystem::apply(World& world) {
  if (two_.empty() && look_.empty()) return;
  two_.erase(std::remove_if(two_.begin(), two_.end(), [&](const Two& t) { return !world.alive(t.ik.root) || !world.alive(t.ik.mid) || !world.alive(t.ik.end); }), two_.end());
  look_.erase(std::remove_if(look_.begin(), look_.end(), [&](const Look& l) { return !world.alive(l.ik.joint); }), look_.end());
  propagate_transforms(world);
  // in the order they were added (ids grow with every add)
  size_t i = 0, j = 0;
  while (i < two_.size() || j < look_.size()) {
    const bool take_two = j >= look_.size() || (i < two_.size() && two_[i].id < look_[j].id);
    const bool ok = take_two ? solve_two_bone_ik(world, two_[i++].ik) : solve_look_at_ik(world, look_[j++].ik);
    if (ok) propagate_transforms(world);
  }
}

}  // namespace ignis
