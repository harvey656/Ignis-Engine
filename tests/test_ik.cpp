// Inverse kinematics: the two-bone solver (reach, clamp, pole, weight, parented / rotated chains), look-at, and the IkSystem's bookkeeping.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "check.h"
#include "scene/ik.h"
using namespace ignis;

static bool near(float a, float b, float e = 2e-3f) { return std::fabs(a - b) <= e; }
static void world_pos(World& w, Entity e, float p[3]) { const WorldMatrix* m = w.get<WorldMatrix>(e); for (int i = 0; i < 3; ++i) p[i] = m->m.m[12 + i]; }
static float dist(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); }
static void world_dir(World& w, Entity e, const float local[3], float out[3]) {   // a local direction in world space
  const WorldMatrix* m = w.get<WorldMatrix>(e);
  float v[3];
  for (int r = 0; r < 3; ++r) v[r] = m->m.m[r] * local[0] + m->m.m[4 + r] * local[1] + m->m.m[8 + r] * local[2];
  const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  for (int r = 0; r < 3; ++r) out[r] = v[r] / l;
}

struct Arm { Entity base, root, mid, end; };
// base (any transform) -> root -> mid (1 m along local +X) -> end (1 m along +X): an arm 2 m long along the base's X axis
static Arm make_arm(World& w, const Transform& base_t) {
  Arm a;
  a.base = w.create(base_t);
  Transform t;
  a.root = w.create(t, Parent{a.base});
  t.position[0] = 1.f;
  a.mid = w.create(t, Parent{a.root});
  a.end = w.create(t, Parent{a.mid});
  propagate_transforms(w);
  return a;
}

int main() {
  // ---- reaching ----
  {
    World w;
    Arm a = make_arm(w, Transform{});
    TwoBoneIk ik;
    ik.root = a.root; ik.mid = a.mid; ik.end = a.end;
    const float target[3] = {1.2f, 0.8f, 0.3f};
    for (int i = 0; i < 3; ++i) ik.target[i] = target[i];
    CHECK(solve_two_bone_ik(w, ik));
    propagate_transforms(w);
    float r[3], m[3], e[3];
    world_pos(w, a.root, r); world_pos(w, a.mid, m); world_pos(w, a.end, e);
    CHECK(dist(e, target) < 2e-3f);
    CHECK(near(dist(r, m), 1.f) && near(dist(m, e), 1.f));   // bone lengths survive
    CHECK(near(r[0], 0.f) && near(r[1], 0.f));              // the root joint stays put

    // out of reach: the chain straightens toward the target
    ik.target[0] = 5.f; ik.target[1] = 0.f; ik.target[2] = 0.f;
    CHECK(solve_two_bone_ik(w, ik));
    propagate_transforms(w);
    world_pos(w, a.end, e);
    CHECK(near(e[0], 2.f, 5e-3f) && near(e[1], 0.f, 5e-3f) && near(e[2], 0.f, 5e-3f));
    ik.target[0] = 0.f; ik.target[1] = 0.f; ik.target[2] = -9.f;   // another direction, from the pose we are in now
    CHECK(solve_two_bone_ik(w, ik));
    propagate_transforms(w);
    world_pos(w, a.end, e);
    CHECK(near(e[2], -2.f, 5e-3f) && near(e[0], 0.f, 5e-3f));
  }
  // ---- the pole steers the bend ----
  {
    World w;
    Arm a = make_arm(w, Transform{});
    TwoBoneIk ik;
    ik.root = a.root; ik.mid = a.mid; ik.end = a.end;
    ik.target[0] = 1.2f; ik.use_pole = true;
    ik.pole[0] = 0.6f; ik.pole[1] = 5.f;
    solve_two_bone_ik(w, ik);
    propagate_transforms(w);
    float m[3], e[3];
    world_pos(w, a.mid, m); world_pos(w, a.end, e);
    CHECK(m[1] > 0.3f && dist(e, ik.target) < 2e-3f);   // the elbow points up
    ik.pole[1] = -5.f;
    Arm b = make_arm(w, Transform{});
    ik.root = b.root; ik.mid = b.mid; ik.end = b.end;
    solve_two_bone_ik(w, ik);
    propagate_transforms(w);
    world_pos(w, b.mid, m); world_pos(w, b.end, e);
    CHECK(m[1] < -0.3f && dist(e, ik.target) < 2e-3f);   // ... down
    ik.pole[1] = 0.f; ik.pole[2] = 5.f;
    Arm c = make_arm(w, Transform{});
    ik.root = c.root; ik.mid = c.mid; ik.end = c.end;
    solve_two_bone_ik(w, ik);
    propagate_transforms(w);
    world_pos(w, c.mid, m);
    CHECK(m[2] > 0.3f);                                    // ... sideways
  }
  // ---- weight ----
  {
    World w;
    Arm a = make_arm(w, Transform{});
    TwoBoneIk ik;
    ik.root = a.root; ik.mid = a.mid; ik.end = a.end;
    ik.target[0] = 0.5f; ik.target[1] = 1.2f;
    ik.weight = 0.f;
    CHECK(solve_two_bone_ik(w, ik));
    propagate_transforms(w);
    float e[3];
    world_pos(w, a.end, e);
    CHECK(near(e[0], 2.f) && near(e[1], 0.f));             // untouched
    ik.weight = 0.5f;
    solve_two_bone_ik(w, ik);
    propagate_transforms(w);
    world_pos(w, a.end, e);
    const float d_half = dist(e, ik.target);
    CHECK(d_half > 0.05f && e[1] > 0.1f);   // moved some of the way
    Arm b = make_arm(w, Transform{});
    ik.root = b.root; ik.mid = b.mid; ik.end = b.end; ik.weight = 1.f;
    solve_two_bone_ik(w, ik);
    propagate_transforms(w);
    world_pos(w, b.end, e);
    CHECK(dist(e, ik.target) < 2e-3f && d_half > dist(e, ik.target));
  }
  // ---- a rotated, scaled and offset parent; the target is in world space ----
  {
    World w;
    Transform bt;
    bt.position[0] = 3.f; bt.position[1] = 1.f; bt.position[2] = -2.f;
    bt.rotation[1] = std::sin(0.7f); bt.rotation[3] = std::cos(0.7f);   // yaw 80 degrees
    Arm a = make_arm(w, bt);
    TwoBoneIk ik;
    ik.root = a.root; ik.mid = a.mid; ik.end = a.end;
    const float target[3] = {3.5f, 2.2f, -3.1f};
    for (int i = 0; i < 3; ++i) ik.target[i] = target[i];
    CHECK(solve_two_bone_ik(w, ik));
    propagate_transforms(w);
    float e[3];
    world_pos(w, a.end, e);
    CHECK(dist(e, target) < 3e-3f);
    // a joint between mid and end (a "twist" bone) is fine; a chain out of order is refused
    World w2;
    Arm b = make_arm(w2, Transform{});
    Entity twist = w2.create(Transform{}, Parent{b.mid});
    w2.add(b.end, Parent{twist});
    propagate_transforms(w2);
    TwoBoneIk ik2;
    ik2.root = b.root; ik2.mid = b.mid; ik2.end = b.end; ik2.target[0] = 1.f; ik2.target[1] = 1.f;
    CHECK(solve_two_bone_ik(w2, ik2));
    propagate_transforms(w2);
    world_pos(w2, b.end, e);
    CHECK(near(e[0], 1.f) && near(e[1], 1.f));
    TwoBoneIk bad = ik2;
    bad.root = b.end; bad.end = b.root;
    CHECK(!solve_two_bone_ik(w2, bad));
    bad = ik2; bad.mid = bad.root;
    CHECK(!solve_two_bone_ik(w2, bad));
    Entity dead = w2.create(Transform{});
    w2.destroy(dead);
    bad = ik2; bad.end = dead;
    CHECK(!solve_two_bone_ik(w2, bad));
  }
  // ---- look at ----
  {
    World w;
    Transform head_t;
    head_t.position[1] = 1.7f;
    Entity base = w.create(Transform{});
    const Entity head = w.create(head_t, Parent{base});
    propagate_transforms(w);
    LookAtIk ik;
    ik.joint = head;
    const float target[3] = {4.f, 1.7f, 0.f};
    for (int i = 0; i < 3; ++i) ik.target[i] = target[i];
    CHECK(solve_look_at_ik(w, ik));
    propagate_transforms(w);
    float f[3];
    world_dir(w, head, ik.axis, f);
    CHECK(near(f[0], 1.f) && near(f[1], 0.f) && near(f[2], 0.f));
    // a turn limit
    World w2;
    const Entity h2 = w2.create(head_t);
    propagate_transforms(w2);
    ik.joint = h2; ik.max_angle = 0.5f;
    CHECK(solve_look_at_ik(w2, ik));
    propagate_transforms(w2);
    world_dir(w2, h2, ik.axis, f);
    CHECK(near(std::acos(std::clamp(-f[2], -1.f, 1.f)), 0.5f, 5e-3f) && f[0] > 0.f);   // 0.5 rad from -Z toward +X
    // a different local axis and a rotated parent
    World w3;
    Transform pt;
    pt.rotation[0] = std::sin(0.4f); pt.rotation[3] = std::cos(0.4f);   // pitched
    const Entity p3 = w3.create(pt);
    const Entity j3 = w3.create(head_t, Parent{p3});
    propagate_transforms(w3);
    LookAtIk side;
    side.joint = j3; side.axis[0] = 1.f; side.axis[1] = 0.f; side.axis[2] = 0.f;
    side.target[0] = -2.f; side.target[1] = 5.f; side.target[2] = 3.f;
    CHECK(solve_look_at_ik(w3, side));
    propagate_transforms(w3);
    float jp[3];
    world_pos(w3, j3, jp);
    world_dir(w3, j3, side.axis, f);
    float want[3] = {side.target[0] - jp[0], side.target[1] - jp[1], side.target[2] - jp[2]};
    const float wl = std::sqrt(want[0] * want[0] + want[1] * want[1] + want[2] * want[2]);
    CHECK(near(f[0], want[0] / wl) && near(f[1], want[1] / wl) && near(f[2], want[2] / wl));
    side.weight = 0.f;
    World w4;
    const Entity j4 = w4.create(head_t);
    propagate_transforms(w4);
    side.joint = j4;
    CHECK(solve_look_at_ik(w4, side) && near(w4.get<Transform>(j4)->rotation[3], 1.f));   // weight 0: untouched
  }
  // ---- the system ----
  {
    World w;
    Arm a = make_arm(w, Transform{});
    Entity head = w.create(Transform{});
    IkSystem sys;
    TwoBoneIk ik;
    ik.root = a.root; ik.mid = a.mid; ik.end = a.end; ik.target[0] = 1.f; ik.target[1] = 1.f;
    const uint32_t h1 = sys.add(ik);
    LookAtIk look;
    look.joint = head; look.target[0] = 5.f;
    const uint32_t h2 = sys.add(look);
    CHECK(h1 != 0 && h2 != 0 && h1 != h2 && sys.size() == 2);
    sys.apply(w);
    float e[3];
    world_pos(w, a.end, e);
    CHECK(near(e[0], 1.f) && near(e[1], 1.f));
    const float moved[3] = {0.f, 1.5f, 0.5f};
    CHECK(sys.set_target(h1, moved) && !sys.set_target(999, moved));
    sys.apply(w);
    world_pos(w, a.end, e);
    CHECK(dist(e, moved) < 3e-3f);   // re-solves from the pose the previous apply left (animation would reset it every frame)
    const float pole[3] = {0.f, -5.f, 0.f};
    CHECK(sys.set_target(h1, moved, pole, 0.25f));
    CHECK(sys.remove(h2) && !sys.remove(h2) && sys.size() == 1);
    w.destroy(a.mid);
    sys.apply(w);   // the constraint's joint is gone: dropped, no crash
    CHECK(sys.size() == 0);
  }
  std::puts("ik ok");
  return 0;
}
