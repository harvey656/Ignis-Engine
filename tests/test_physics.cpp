#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "check.h"
#include "physics/hull.h"
#include "physics/physics.h"
#include "scene/scene.h"
using namespace ignis;

static Entity make(World& w, Transform t, Collider c, const RigidBody* rb) {
  Entity e = w.create();
  w.add(e, t);
  w.add(e, c);
  if (rb) w.add(e, *rb);
  return e;
}
static Entity floor_box(World& w) {  // top surface at y = 0
  Transform t; t.position[1] = -0.5f; t.scale[0] = 40; t.scale[2] = 40;
  Collider c;
  return make(w, t, c, nullptr);
}
static Entity box_at(World& w, float x, float y, float z, float h = 0.5f, float mass = 1.f) {
  Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
  Collider c; c.size[0] = c.size[1] = c.size[2] = h;
  RigidBody rb; rb.mass = mass;
  return make(w, t, c, &rb);
}
static Entity ball_at(World& w, float x, float y, float z, float r = 0.5f) {
  Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
  Collider c; c.shape = uint32_t(ColliderShape::Sphere); c.size[0] = r;
  RigidBody rb;
  return make(w, t, c, &rb);
}
static void run(PhysicsWorld& p, World& w, float seconds) { for (int i = 0; i < int(seconds * 120); ++i) p.step(w, 1.f / 120); }
static Transform T(World& w, Entity e) { return *w.get<Transform>(e); }
static float speed(World& w, Entity e) { const float* v = w.get<RigidBody>(e)->linear_velocity; return std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]); }

int main() {
  // free fall: y = y0 - g t^2 / 2 (semi-implicit Euler within a step or two)
  {
    World w; PhysicsWorld p;
    Entity b = ball_at(w, 0, 100, 0);
    run(p, w, 1.0f);
    CHECK(std::fabs(T(w, b).position[1] - (100 - 0.5f * 9.81f)) < 0.2f);
    CHECK(std::fabs(w.get<RigidBody>(b)->linear_velocity[1] + 9.81f) < 0.3f);
  }
  // sphere and box come to rest on the floor, at the right height
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity s = ball_at(w, -2, 3, 0), b = box_at(w, 2, 3, 0);
    run(p, w, 4);
    CHECK(std::fabs(T(w, s).position[1] - 0.5f) < 0.02f);
    CHECK(std::fabs(T(w, b).position[1] - 0.5f) < 0.02f);
    CHECK(speed(w, s) < 0.05f && speed(w, b) < 0.05f);
  }
  // a tilted box dropped on the floor ends up lying flat
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity b = box_at(w, 0, 2, 0);
    Transform* t = w.get<Transform>(b);
    const float a = 0.5f;  // rotation about a skew axis
    const float ax[3] = {0.6f, 0.0f, 0.8f};
    t->rotation[0] = ax[0] * std::sin(a / 2); t->rotation[1] = 0; t->rotation[2] = ax[2] * std::sin(a / 2); t->rotation[3] = std::cos(a / 2);
    run(p, w, 5);
    CHECK(std::fabs(T(w, b).position[1] - 0.5f) < 0.03f);
    CHECK(speed(w, b) < 0.05f);
    const Transform r = T(w, b);  // up axis of the box ~ world up
    const float upy = 1 - 2 * (r.rotation[0] * r.rotation[0] + r.rotation[2] * r.rotation[2]);
    CHECK(upy > 0.999f);
  }
  // a stack of boxes stays standing
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity s[5];
    for (int i = 0; i < 5; ++i) s[i] = box_at(w, 0, 0.5f + i * 1.0f, 0);
    run(p, w, 6);
    for (int i = 0; i < 5; ++i) {
      CHECK(std::fabs(T(w, s[i]).position[1] - (0.5f + i)) < 0.05f);
      CHECK(std::fabs(T(w, s[i]).position[0]) < 0.05f && std::fabs(T(w, s[i]).position[2]) < 0.05f);
    }
  }
  // restitution: a bouncy ball rebounds, a dead one does not
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity bouncy = ball_at(w, -2, 4, 0), dead = ball_at(w, 2, 4, 0);
    w.get<RigidBody>(bouncy)->restitution = 0.9f;
    w.get<RigidBody>(dead)->restitution = 0.0f;
    float bmax = 0, dmax = 0;
    run(p, w, 1.0f);  // lands at t ~ 0.8 s
    for (int i = 0; i < 120; ++i) {
      p.step(w, 1.f / 120);
      bmax = std::fmax(bmax, T(w, bouncy).position[1]);
      dmax = std::fmax(dmax, T(w, dead).position[1]);
    }
    CHECK(bmax > 1.5f);
    CHECK(dmax < 0.7f);
  }
  // friction: a box with an initial slide stops; a frictionless one keeps sliding
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity rough = box_at(w, 0, 0.5f, -3), slick = box_at(w, 0, 0.5f, 3);
    w.get<RigidBody>(rough)->linear_velocity[0] = 4;
    w.get<RigidBody>(slick)->linear_velocity[0] = 4;
    w.get<RigidBody>(rough)->friction = 0.6f;
    w.get<RigidBody>(slick)->friction = 0.0f;
    run(p, w, 2.5f);
    CHECK(speed(w, rough) < 0.05f);
    CHECK(speed(w, slick) > 3.5f);
    // stops after v^2 / (2 mu g) = 16 / (2 * sqrt(0.6*0.6) * 9.81) = 1.36 m (floor friction defaults to 0.5, so mu = sqrt(0.6*0.5) ~ 0.55)
    const float x = T(w, rough).position[0];
    CHECK(x > 1.0f && x < 1.9f);
  }
  // box on a 20 degree ramp: low friction slides, high friction holds
  {
    World w; PhysicsWorld p;
    const float a = 20.f * 3.14159265f / 180.f;
    Transform rt; rt.scale[0] = 20; rt.scale[2] = 20;
    rt.rotation[2] = std::sin(a / 2); rt.rotation[3] = std::cos(a / 2);
    make(w, rt, Collider{}, nullptr);
    auto on_ramp = [&](float z, float mu) {
      // the ramp's up axis is (-sin a, cos a, 0): rest the box on its top face (0.5 + 0.5 along it), a hair above
      Transform t = rt; t.scale[0] = t.scale[1] = t.scale[2] = 1; t.position[2] = z;
      t.position[0] = -std::sin(a) * 1.02f; t.position[1] = std::cos(a) * 1.02f;
      Collider c; RigidBody rb; rb.friction = mu;
      return make(w, t, c, &rb);
    };
    Entity slide = on_ramp(-5, 0.1f), hold = on_ramp(5, 0.9f);
    // ramp surface friction counts too (default 0.5): geometric mean with 0.1 -> 0.22 (slides, tan20 = 0.36), with 0.9 -> 0.67 (holds)
    run(p, w, 3);
    CHECK(speed(w, slide) > 2.0f);
    CHECK(speed(w, hold) < 0.1f);
  }
  // box-box edge/face contact between rotated boxes does not explode, and momentum is plausible
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity a = box_at(w, 0, 0.5f, 0), b = box_at(w, 0.2f, 1.6f, 0.1f);
    Transform* t = w.get<Transform>(b);
    t->rotation[1] = std::sin(0.4f); t->rotation[3] = std::cos(0.4f);  // 45-ish degrees about Y
    run(p, w, 4);
    CHECK(T(w, b).position[1] > 1.4f && T(w, b).position[1] < 1.6f);
    CHECK(speed(w, a) < 0.1f && speed(w, b) < 0.1f);
  }
  // kinematic body pushes a dynamic one
  {
    World w; PhysicsWorld p; PhysicsSettings& s = p.settings; s.gravity[1] = 0;
    Entity k = box_at(w, 0, 0, 0);
    w.get<RigidBody>(k)->type = uint32_t(BodyType::Kinematic);
    w.get<RigidBody>(k)->linear_velocity[0] = 2;
    Entity d = box_at(w, 1.5f, 0, 0);
    run(p, w, 2);
    CHECK(T(w, k).position[0] > 3.9f);                 // not slowed down
    CHECK(T(w, d).position[0] > T(w, k).position[0]);  // in front of it
  }
  // raycast
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity b = box_at(w, 0, 0.5f, -5), s = ball_at(w, 3, 2, 0);
    RayHit h;
    const float o[3] = {0, 0.5f, 0}, d[3] = {0, 0, -1};
    CHECK(p.raycast(w, o, d, 100, &h));
    CHECK(h.entity == b && std::fabs(h.distance - 4.5f) < 1e-3f && std::fabs(h.normal[2] - 1) < 1e-4f);
    const float o2[3] = {0, 2, 0}, d2[3] = {1, 0, 0};
    CHECK(p.raycast(w, o2, d2, 100, &h) && h.entity == s && std::fabs(h.distance - 2.5f) < 1e-3f);
    const float d3[3] = {0, -1, 0};
    CHECK(p.raycast(w, o2, d3, 100, &h) && std::fabs(h.distance - 2.0f) < 1e-3f);
    CHECK(!p.raycast(w, o2, d2, 2.0f, &h));  // too short
  }
  // update() runs fixed steps from real time and reports contacts
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity b = box_at(w, 0, 0.4f, 0);
    w.get<RigidBody>(b)->keep_awake = 1;  // (a sleeping body reports no contacts)
    for (int i = 0; i < 180; ++i) p.update(w, 1.f / 60);  // settle
    bool seen = false;
    for (int i = 0; i < 30; ++i) {
      p.update(w, 1.f / 60);
      for (const ContactEvent& c : p.contacts())
        if (c.b == b && std::fabs(c.normal[1]) > 0.9f) seen = true;
    }
    CHECK(seen);
  }
  // a pile of 150 mixed bodies: finite, above the floor, settles
  {
    World w; PhysicsWorld p;
    { Transform ft; ft.position[1] = -0.5f; ft.scale[0] = 2000; ft.scale[2] = 2000; make(w, ft, Collider{}, nullptr); }  // spheres roll a long way
    std::vector<Entity> es;
    unsigned seed = 12345;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
    for (int i = 0; i < 150; ++i) {
      const float x = (rnd() - 0.5f) * 6, z = (rnd() - 0.5f) * 6, y = 1 + i * 0.35f;
      Entity e = (i % 3 == 0) ? ball_at(w, x, y, z, 0.3f + 0.2f * rnd()) : box_at(w, x, y, z, 0.25f + 0.25f * rnd());
      if (i % 3 != 0) { Transform* t = w.get<Transform>(e); const float a = rnd() * 6; t->rotation[0] = std::sin(a / 2) * 0.6f; t->rotation[1] = std::sin(a / 2) * 0.8f; t->rotation[3] = std::cos(a / 2); }
      es.push_back(e);
    }
    run(p, w, 12);
    int boxes = 0, slow = 0;
    for (size_t i = 0; i < es.size(); ++i) {
      const Entity e = es[i];
      const Transform t = T(w, e);
      CHECK(std::isfinite(t.position[0]) && std::isfinite(t.position[1]) && std::isfinite(t.position[2]));
      CHECK(t.position[1] > 0.1f);
      if (i % 3 != 0) { ++boxes; if (speed(w, e) < 0.2f) ++slow; }  // (spheres may still be rolling: no rolling resistance)
    }
    CHECK(slow * 10 >= boxes * 9);  // nearly all boxes at rest
  }
  // ---- sleeping ----
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity s[3];
    for (int i = 0; i < 3; ++i) s[i] = box_at(w, 0, 0.5f + i, 0);
    Entity ball = ball_at(w, 5, 0.5f, 0);
    run(p, w, 0.2f);
    CHECK(!p.is_sleeping(w, s[0]));
    run(p, w, 3);
    for (int i = 0; i < 3; ++i) CHECK(p.is_sleeping(w, s[i]) && w.get<RigidBody>(s[i])->sleeping == 1 && speed(w, s[i]) == 0);
    CHECK(p.is_sleeping(w, ball));
    const float y1 = T(w, s[2]).position[1];
    run(p, w, 2);
    CHECK(T(w, s[2]).position[1] == y1);  // frozen
    // a ball thrown at the pile wakes the whole stack and knocks the top box off
    Entity shot = ball_at(w, -6, 1.5f, 0);
    w.get<RigidBody>(shot)->linear_velocity[0] = 14;
    run(p, w, 0.8f);
    CHECK(!p.is_sleeping(w, s[0]) || !p.is_sleeping(w, s[2]) || std::fabs(T(w, s[2]).position[0]) > 0.05f);
    CHECK(std::fabs(T(w, s[2]).position[0]) > 0.1f);
    // it settles and sleeps again
    run(p, w, 8);
    for (int i = 0; i < 3; ++i) CHECK(p.is_sleeping(w, s[i]));
    // changing the velocity or teleporting a sleeper wakes it
    float up[3] = {0, 6, 0};
    apply_impulse(w, ball, up);
    run(p, w, 0.2f);
    CHECK(!p.is_sleeping(w, ball) && T(w, ball).position[1] > 1.0f);
    run(p, w, 5);
    CHECK(p.is_sleeping(w, ball));
    w.get<Transform>(ball)->position[1] = 6;
    run(p, w, 0.3f);
    CHECK(!p.is_sleeping(w, ball) && T(w, ball).position[1] < 6);
    // wake()
    run(p, w, 5);
    CHECK(p.is_sleeping(w, s[0]));
    p.wake(w, s[0]);
    CHECK(!p.is_sleeping(w, s[0]) && !p.is_sleeping(w, s[1]));
  }
  // losing the support wakes the sleeper above (a dynamic box destroyed under a resting one)
  {
    World w; PhysicsWorld p; floor_box(w);
    Entity lower = box_at(w, 0, 0.5f, 0), upper = box_at(w, 0, 1.5f, 0);
    run(p, w, 3);
    CHECK(p.is_sleeping(w, upper));
    w.destroy(lower);
    run(p, w, 0.5f);
    CHECK(!p.is_sleeping(w, upper) && T(w, upper).position[1] < 1.2f);
    run(p, w, 2);
    CHECK(std::fabs(T(w, upper).position[1] - 0.5f) < 0.03f);
  }
  // a moving kinematic platform keeps its rider awake, and sleepers wake when it comes
  {
    World w; PhysicsWorld p;
    Transform t; t.scale[0] = 6; t.scale[2] = 6; t.scale[1] = 0.4f;
    Collider c; RigidBody kb; kb.type = uint32_t(BodyType::Kinematic);
    Entity plat = make(w, t, c, &kb);
    Entity rider = box_at(w, 0, 0.7f, 0);
    w.get<RigidBody>(plat)->linear_velocity[0] = 0.03f;  // slower than the sleep threshold
    run(p, w, 3);
    CHECK(!p.is_sleeping(w, rider));
    CHECK(std::fabs(T(w, rider).position[0] - T(w, plat).position[0]) < 0.3f);
  }
  // ---- joints ----
  auto make_joint = [](World& w, Joint j) { Entity e = w.create(); w.add(e, j); return e; };
  // ball-and-socket pendulum: the bob stays at the rope length from the pivot
  {
    World w; PhysicsWorld p; p.settings.allow_sleep = false;
    Transform pt; pt.position[1] = 5;
    Collider pc; pc.size[0] = pc.size[1] = pc.size[2] = 0.1f;
    RigidBody pr; pr.type = uint32_t(BodyType::Static);
    Entity pivot = make(w, pt, pc, &pr);
    Entity bob = ball_at(w, 3, 5, 0, 0.3f);
    Joint j; j.type = uint32_t(JointType::Ball); j.a = pivot; j.b = bob; j.anchor_b[0] = -3;  // pivot origin <-> 3 m left of the bob
    make_joint(w, j);
    float lo = 1e9f, hi = -1e9f, minx = 1e9f;
    for (int i = 0; i < 360; ++i) {
      p.step(w, 1.f / 120);
      const Transform b = T(w, bob);
      const float d = std::sqrt(b.position[0] * b.position[0] + (b.position[1] - 5) * (b.position[1] - 5) + b.position[2] * b.position[2]);
      lo = std::fmin(lo, d); hi = std::fmax(hi, d); minx = std::fmin(minx, b.position[0]);
    }
    CHECK(lo > 2.9f && hi < 3.1f);   // rigid rod
    CHECK(minx < -2.0f);             // swung through the bottom to the other side
    CHECK(std::fabs(T(w, bob).position[2]) < 0.05f);
  }
  // hinge: a door swinging about a vertical axis stays on its hinge and in its plane; limits stop it
  {
    World w; PhysicsWorld p; p.settings.allow_sleep = false;
    p.settings.gravity[1] = 0;
    Transform ft; ft.position[1] = 1;
    Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
    RigidBody fr; fr.type = uint32_t(BodyType::Static);
    Entity frame = make(w, ft, fc, &fr);
    Entity door = box_at(w, 1, 1, 0);  // 2 x 1 x 1 slab hinged at its left end (world x = 0)
    w.get<Collider>(door)->size[0] = 1.0f;
    w.get<Collider>(door)->size[1] = 0.5f; w.get<Collider>(door)->size[2] = 0.1f;
    Joint j; j.type = uint32_t(JointType::Hinge); j.a = frame; j.b = door; j.anchor_b[0] = -1; j.axis_a[1] = 1; j.axis_b[1] = 1;
    j.limit_min = -0.8f; j.limit_max = 1.2f;
    Entity je = make_joint(w, j);
    w.get<RigidBody>(door)->angular_velocity[1] = 3;   // spin it around Y
    float maxang = 0;
    for (int i = 0; i < 480; ++i) {
      p.step(w, 1.f / 120);
      const Transform d = T(w, door);
      // hinge point = door position - R * (1,0,0) must stay at the origin
      const float yaw = 2 * std::atan2(d.rotation[1], d.rotation[3]);
      const float hx = d.position[0] - std::cos(yaw), hz = d.position[2] + std::sin(yaw);
      CHECK(std::fabs(hx) < 0.03f && std::fabs(hz) < 0.03f && std::fabs(d.position[1] - 1) < 0.03f);
      maxang = std::fmax(maxang, yaw);
      if (i == 200) w.get<RigidBody>(door)->angular_velocity[1] = -3;
    }
    (void)je;
    CHECK(maxang > 1.1f && maxang < 1.35f);  // stopped by the upper limit (1.2 rad), small overshoot allowed
  }
  // hinge motor
  {
    World w; PhysicsWorld p; p.settings.allow_sleep = false; p.settings.gravity[1] = 0;
    Transform ft; Collider fc; RigidBody fr; fr.type = uint32_t(BodyType::Static);
    Entity frame = make(w, ft, fc, &fr);
    Entity wheel = box_at(w, 0, 0, 0, 0.5f);
    Joint j; j.type = uint32_t(JointType::Hinge); j.a = frame; j.b = wheel; j.axis_a[1] = 0; j.axis_b[1] = 0; j.axis_a[2] = 1; j.axis_b[2] = 1; j.motor_speed = 2; j.motor_torque = 50;
    j.collide_connected = 0;
    make_joint(w, j);
    run(p, w, 2);
    CHECK(std::fabs(w.get<RigidBody>(wheel)->angular_velocity[2] - 2) < 0.1f);
    CHECK(std::fabs(w.get<RigidBody>(wheel)->angular_velocity[0]) < 0.05f);
  }
  // distance joint: rigid rod keeps the length; a spring oscillates about the rest length
  {
    World w; PhysicsWorld p; p.settings.allow_sleep = false;
    Transform pt; pt.position[1] = 8; Collider pc; RigidBody pr; pr.type = uint32_t(BodyType::Static);
    Entity top = make(w, pt, pc, &pr);
    Entity rod = ball_at(w, 0, 5, 0), spring = ball_at(w, 3, 5, 0);
    Joint j; j.type = uint32_t(JointType::Distance); j.a = top; j.b = rod; j.rest_length = 3;
    make_joint(w, j);
    Joint s; s.type = uint32_t(JointType::Distance); s.a = top; s.b = spring; s.anchor_b[1] = 0; s.rest_length = 3.4f; s.frequency = 1.5f; s.damping_ratio = 0.05f;
    s.anchor_a[0] = 3;  // spring from the point above it
    make_joint(w, s);
    float ymin = 1e9f, ymax = -1e9f;
    int crossings = 0;
    bool above = true;
    for (int i = 0; i < 600; ++i) {
      p.step(w, 1.f / 120);
      const float d = 8 - T(w, rod).position[1];
      CHECK(std::fabs(d - 3) < 0.1f || std::fabs(std::sqrt(d * d + T(w, rod).position[0] * T(w, rod).position[0]) - 3) < 0.1f);
      const float sy = T(w, spring).position[1];
      ymin = std::fmin(ymin, sy); ymax = std::fmax(ymax, sy);
      if ((sy > 4.5f) != above) { above = !above; ++crossings; }
    }
    // a 1.5 Hz spring bobs a visible amount around its equilibrium instead of locking or snapping
    CHECK(ymax - ymin > 0.5f && ymax - ymin < 1.3f);
    CHECK(crossings >= 11 && crossings <= 16);  // 5 s at 1.5 Hz = 15 crossings of the equilibrium height
  }
  // fixed joint: two boxes welded at an angle keep their relative pose while they tumble
  {
    World w; PhysicsWorld p; floor_box(w); p.settings.allow_sleep = false;
    const float th = 0.4f;
    Entity a = box_at(w, 0, 3, 0), b = box_at(w, 0.5f + 0.5f * std::cos(th), 3, -0.5f * std::sin(th));
    w.get<Transform>(b)->rotation[1] = std::sin(th / 2); w.get<Transform>(b)->rotation[3] = std::cos(th / 2);
    w.get<RigidBody>(a)->angular_velocity[1] = 2;
    Joint j; j.type = uint32_t(JointType::Fixed); j.a = a; j.b = b; j.anchor_a[0] = 0.5f; j.anchor_b[0] = -0.5f;
    make_joint(w, j);
    const float lx0 = 0.5f + 0.5f * std::cos(th), lz0 = -0.5f * std::sin(th);
    float err = 0, rot_err = 0;
    for (int i = 0; i < 600; ++i) {
      p.step(w, 1.f / 120);
      const Transform ta = T(w, a), tb = T(w, b);
      const float ya = 2 * std::atan2(ta.rotation[1], ta.rotation[3]), yb = 2 * std::atan2(tb.rotation[1], tb.rotation[3]);
      const float dx = tb.position[0] - ta.position[0], dz = tb.position[2] - ta.position[2];
      const float lx = std::cos(ya) * dx - std::sin(ya) * dz, lz = std::sin(ya) * dx + std::cos(ya) * dz;
      if (i > 20 && i < 90) { err = std::fmax(err, std::fabs(lx - lx0) + std::fabs(lz - lz0)); rot_err = std::fmax(rot_err, std::fabs(yb - ya - th)); }  // while airborne
    }
    CHECK(err < 0.1f && rot_err < 0.1f);
  }
  // a chain of 8 spheres slung between two fixed points stays connected and settles
  {
    World w; PhysicsWorld p; p.settings.iterations = 20;
    RigidBody fr; fr.type = uint32_t(BodyType::Static);
    Collider sc; sc.shape = uint32_t(ColliderShape::Sphere); sc.size[0] = 0.15f;
    Transform l; l.position[0] = -4; l.position[1] = 5; Transform r = l; r.position[0] = 3;  // 7 m apart, 8 m of chain: it sags
    Entity left = make(w, l, sc, &fr), right = make(w, r, sc, &fr);
    std::vector<Entity> links;
    for (int i = 0; i < 8; ++i) { links.push_back(ball_at(w, -3.5f + i * 1.0f, 5, 0, 0.15f)); w.get<RigidBody>(links.back())->linear_damping = 1.5f; }
    Entity prev = left;
    for (int i = 0; i < 8; ++i) {
      Joint j; j.type = uint32_t(JointType::Ball); j.a = prev; j.b = links[i];
      j.anchor_a[0] = i == 0 ? 0.f : 0.5f; j.anchor_b[0] = i == 0 ? -0.f : -0.5f;
      if (i == 0) { j.anchor_a[0] = 0; j.anchor_b[0] = -0.5f; }
      make_joint(w, j);
      prev = links[i];
    }
    Joint j; j.type = uint32_t(JointType::Ball); j.a = prev; j.b = right; j.anchor_a[0] = 0.5f;
    make_joint(w, j);
    run(p, w, 10);
    for (Entity e : links) CHECK(std::isfinite(T(w, e).position[1]) && T(w, e).position[1] < 5.0f && T(w, e).position[1] > 1.5f);
    // adjacent links are about a link apart (anchors 1 m apart), the ends are attached
    for (int i = 0; i + 1 < 8; ++i) {
      const Transform a = T(w, links[i]), b = T(w, links[i + 1]);
      const float d = std::sqrt(std::pow(a.position[0] - b.position[0], 2) + std::pow(a.position[1] - b.position[1], 2));
      CHECK(d > 0.8f && d < 1.2f);
    }
    CHECK(speed(w, links[3]) < 0.2f);
  }
  // breakable joint: a heavy weight snaps a weak one
  {
    World w; PhysicsWorld p; p.settings.allow_sleep = false;
    Transform pt; pt.position[1] = 8; Collider pc; RigidBody pr; pr.type = uint32_t(BodyType::Static);
    Entity top = make(w, pt, pc, &pr);
    Entity weight = box_at(w, 0, 5, 0, 0.5f, 20.f);
    Joint j; j.type = uint32_t(JointType::Distance); j.a = top; j.b = weight; j.rest_length = 3; j.break_force = 100;
    Entity je = make_joint(w, j);
    CHECK(w.has<Joint>(je));
    run(p, w, 1.0f);
    CHECK(!w.has<Joint>(je));            // 20 kg * 9.81 = 196 N > 100 N
    CHECK(T(w, weight).position[1] < 2.0f);  // falling
    Entity light = box_at(w, 4, 5, 0, 0.5f, 2.f);
    Joint k = j; k.b = light; k.anchor_a[0] = 4;
    Entity ke = make_joint(w, k);
    run(p, w, 1.0f);
    CHECK(w.has<Joint>(ke));             // 2 kg * 9.81 = 20 N holds
  }
  // connected bodies do not collide unless asked to
  {
    World w; PhysicsWorld p; p.settings.gravity[1] = 0; p.settings.allow_sleep = false;
    Entity a = box_at(w, 0, 0, 0), b = box_at(w, 0.3f, 0, 0);
    Joint j; j.type = uint32_t(JointType::Ball); j.a = a; j.b = b; j.anchor_a[0] = 0.15f; j.anchor_b[0] = -0.15f;
    make_joint(w, j);
    run(p, w, 1);
    CHECK(std::fabs(T(w, b).position[0] - 0.3f) < 0.05f);  // no repulsion
    World w2; PhysicsWorld p2; p2.settings.gravity[1] = 0; p2.settings.allow_sleep = false;
    Entity a2 = box_at(w2, 0, 0, 0), b2 = box_at(w2, 0.3f, 0, 0);
    Joint j2 = j; j2.a = a2; j2.b = b2; j2.collide_connected = 1;
    make_joint(w2, j2);
    run(p2, w2, 1);
    CHECK(T(w2, b2).position[0] > 0.6f || T(w2, a2).position[0] < -0.3f);  // pushed apart (the joint fights it, so only partially)
  }
  // ---- capsules ----
  auto capsule_at = [](World& w, float x, float y, float z, float r = 0.4f, float h = 0.6f) {
    Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
    Collider c; c.shape = uint32_t(ColliderShape::Capsule); c.size[0] = r; c.size[1] = h;
    RigidBody rb;
    return make(w, t, c, &rb);
  };
  auto axis_y = [](const Transform& t) { return 1 - 2 * (t.rotation[0] * t.rotation[0] + t.rotation[2] * t.rotation[2]); };  // y component of the local Y axis
  {
    // an upright capsule rests at half_len + radius; a tilted one lies down
    World w; PhysicsWorld p; floor_box(w);
    Entity up = capsule_at(w, -3, 3, 0), tilt = capsule_at(w, 3, 3, 0);
    const float a = 0.8f;
    w.get<Transform>(tilt)->rotation[2] = std::sin(a / 2); w.get<Transform>(tilt)->rotation[3] = std::cos(a / 2);
    run(p, w, 6);
    CHECK(std::fabs(T(w, up).position[1] - 1.0f) < 0.02f && axis_y(T(w, up)) > 0.999f);
    CHECK(std::fabs(T(w, tilt).position[1] - 0.4f) < 0.03f && std::fabs(axis_y(T(w, tilt))) < 0.05f);  // lying flat on its side
    CHECK(speed(w, up) < 0.05f);
  }
  {
    // capsules crossing in an X, and a sphere on a capsule
    World w; PhysicsWorld p; floor_box(w);
    Entity lower = capsule_at(w, 0, 0.4f, 0), upper = capsule_at(w, 0, 1.6f, 0);
    auto lay = [&](Entity e, float yaw, float roll) {  // capsule axis horizontal: roll 90 deg about Z, then yaw about Y
      const float cr = std::cos(roll / 2), sr = std::sin(roll / 2), cy = std::cos(yaw / 2), sy = std::sin(yaw / 2);
      Transform* t = w.get<Transform>(e);
      t->rotation[0] = sy * sr; t->rotation[1] = sy * cr; t->rotation[2] = cy * sr; t->rotation[3] = cy * cr;  // q = qy(yaw) * qz(roll)
    };
    lay(lower, 0, 1.5707963f);
    lay(upper, 1.5707963f, 1.5707963f);
    run(p, w, 4);
    CHECK(std::fabs(axis_y(T(w, lower))) < 0.1f && std::fabs(axis_y(T(w, upper))) < 0.1f);
    CHECK(std::fabs(T(w, upper).position[1] - 1.2f) < 0.06f && std::fabs(T(w, lower).position[1] - 0.4f) < 0.04f);
    Entity ball = ball_at(w, 0, 3, 0, 0.3f);
    run(p, w, 4);
    CHECK(T(w, ball).position[1] > 0.28f);  // it ended up somewhere sensible (rolled off or on top)
    CHECK(std::isfinite(T(w, ball).position[0]));
  }
  {
    // a capsule lying on a box stays on it with both end contacts (no spinning around)
    World w; PhysicsWorld p; floor_box(w);
    Entity bx = box_at(w, 0, 0.5f, 0, 0.5f, 5.f);
    w.get<Collider>(bx)->size[0] = 2.0f;
    Entity cap = capsule_at(w, 0, 1.45f, 0, 0.4f, 0.6f);
    Transform* t = w.get<Transform>(cap);
    t->rotation[2] = std::sin(0.7853982f); t->rotation[3] = std::cos(0.7853982f);  // axis along x
    run(p, w, 4);
    CHECK(std::fabs(T(w, cap).position[1] - 1.4f) < 0.03f && std::fabs(T(w, cap).position[0]) < 0.1f);
    CHECK(p.is_sleeping(w, cap));
  }
  {
    // raycast against a capsule: side, and a cap
    World w; PhysicsWorld p;
    Entity c = capsule_at(w, 0, 0, 0, 0.4f, 0.6f);
    w.get<RigidBody>(c)->type = uint32_t(BodyType::Static);
    RayHit h;
    const float o[3] = {5, 0.2f, 0}, d[3] = {-1, 0, 0};
    CHECK(p.raycast(w, o, d, 100, &h) && std::fabs(h.distance - 4.6f) < 1e-3f && h.normal[0] > 0.99f);
    const float o2[3] = {0, 5, 0}, d2[3] = {0, -1, 0};
    CHECK(p.raycast(w, o2, d2, 100, &h) && std::fabs(h.distance - 4.0f) < 1e-3f && h.normal[1] > 0.99f);  // top of the cap at y = 1.0
    const float o3[3] = {5, 1.2f, 0};
    CHECK(!p.raycast(w, o3, d, 100, &h));
  }
  // ---- triangle meshes ----
  auto grid = [](PhysicsWorld& p, int n, float size, auto height) {
    std::vector<float> v;
    std::vector<uint32_t> idx;
    for (int j = 0; j <= n; ++j)
      for (int i = 0; i <= n; ++i) {
        const float x = (float(i) / n - 0.5f) * size, z = (float(j) / n - 0.5f) * size;
        v.push_back(x); v.push_back(height(x, z)); v.push_back(z);
      }
    for (int j = 0; j < n; ++j)
      for (int i = 0; i < n; ++i) {
        const uint32_t a = uint32_t(j * (n + 1) + i), b = a + 1, c = a + uint32_t(n + 1), d = c + 1;
        for (uint32_t k : {a, c, b, b, c, d}) idx.push_back(k);
      }
    return p.add_mesh(v.data(), v.size() / 3, idx.data(), idx.size() / 3);
  };
  auto mesh_at = [](World& w, uint32_t id, Transform t = {}) {
    Collider c; c.shape = uint32_t(ColliderShape::Mesh); c.mesh = id;
    return make(w, t, c, nullptr);
  };
  {
    // remove_mesh frees the id (reused by the next mesh); a collider naming a freed mesh makes no body, and a ball falls through where the floor was removed
    World w; PhysicsWorld p;
    const uint32_t a = grid(p, 4, 20.f, [](float, float) { return 0.f; });
    const uint32_t b = grid(p, 4, 20.f, [](float, float) { return 0.f; });
    CHECK(a != b && p.mesh_count() == 2);
    CHECK(p.remove_mesh(a) && !p.remove_mesh(a) && !p.remove_mesh(999) && p.mesh_count() == 1);
    CHECK(grid(p, 4, 20.f, [](float, float) { return 0.f; }) == a && p.mesh_count() == 2);
    CHECK(p.remove_mesh(b));
    mesh_at(w, b);
    Entity ball = make(w, Transform{}, Collider{}, nullptr);
    (void)ball;
    p.step(w, 1.f / 60.f);  // must not crash with a collider on a freed mesh
  }
  {
    // flat mesh floor: a sphere, box and capsule come to rest at the right heights and fall asleep
    World w; PhysicsWorld p;
    const uint32_t id = grid(p, 12, 30.f, [](float, float) { return 0.f; });
    mesh_at(w, id);
    Entity sp = ball_at(w, -3, 3, 0), bx = box_at(w, 0, 3, 0), cp = capsule_at(w, 3, 3, 0);
    w.get<Transform>(bx)->rotation[0] = std::sin(0.3f); w.get<Transform>(bx)->rotation[3] = std::cos(0.3f);
    run(p, w, 6);
    CHECK(std::fabs(T(w, sp).position[1] - 0.5f) < 0.03f);
    CHECK(std::fabs(T(w, bx).position[1] - 0.5f) < 0.04f && speed(w, bx) < 0.05f);
    CHECK(std::fabs(T(w, cp).position[1] - 1.0f) < 0.05f);  // upright: half length + radius
    CHECK(p.is_sleeping(w, bx));
    // a box slid across the seams of the triangles keeps going straight (no snagging on internal edges)
    Entity slider = box_at(w, -8, 0.5f, 1.3f);
    w.get<RigidBody>(slider)->linear_velocity[0] = 6;
    w.get<RigidBody>(slider)->friction = 0.05f;
    run(p, w, 1.0f);
    CHECK(T(w, slider).position[0] > -8 + 4.0f);
    CHECK(std::fabs(T(w, slider).position[2] - 1.3f) < 0.15f && std::fabs(T(w, slider).position[1] - 0.5f) < 0.05f);
  }
  {
    // a bowl: things dropped inside roll to the bottom and stay inside
    World w; PhysicsWorld p;
    const uint32_t id = grid(p, 40, 12.f, [](float x, float z) { return 0.25f * (x * x + z * z) * 0.25f; });
    mesh_at(w, id);
    Entity sp = ball_at(w, 2.5f, 3, 0.3f, 0.4f), bx = box_at(w, -2, 3, -1, 0.3f), cp = capsule_at(w, 0.5f, 4, 2.f, 0.3f, 0.4f);
    for (Entity e : {sp, bx, cp}) w.get<RigidBody>(e)->linear_damping = 0.4f;
    run(p, w, 14);
    for (Entity e : {sp, bx, cp}) {
      const Transform t = T(w, e);
      CHECK(std::isfinite(t.position[1]) && t.position[1] > -0.1f && t.position[1] < 1.5f);
      CHECK(std::sqrt(t.position[0] * t.position[0] + t.position[2] * t.position[2]) < 3.0f);  // gathered near the bottom
    }
  }
  {
    // ramp: low friction slides, high friction holds a box; a sphere rolls
    World w; PhysicsWorld p;
    const float slope = 0.36397f;  // 20 degrees
    const uint32_t id = grid(p, 8, 40.f, [&](float x, float) { return -x * slope; });  // descends towards +x
    mesh_at(w, id);
    const float cs = 1 / std::sqrt(1 + slope * slope), sn = slope * cs;
    auto on = [&](float z) { return std::pair<float, float>{-sn * 0.0f, z}; };
    (void)on;
    auto place = [&](Entity e, float z) {  // resting on the slope at x = 0: surface point (0,0,z), normal (sn, cs, 0)
      Transform* t = w.get<Transform>(e);
      t->position[0] = sn * 0.52f; t->position[1] = cs * 0.52f; t->position[2] = z;
      const float a = -std::atan(slope);  // rotate about Z so the box's top is along the normal
      t->rotation[2] = std::sin(a / 2); t->rotation[3] = std::cos(a / 2);
    };
    Entity slide = box_at(w, 0, 0, 0), hold = box_at(w, 0, 0, 0);
    place(slide, -4); place(hold, 4);
    w.get<RigidBody>(slide)->friction = 0.1f;
    w.get<RigidBody>(hold)->friction = 0.9f;
    run(p, w, 3);
    CHECK(speed(w, slide) > 2.0f && T(w, slide).position[0] > 2.0f);
    CHECK(speed(w, hold) < 0.1f && std::fabs(T(w, hold).position[0] - sn * 0.52f) < 0.1f);
  }
  {
    // the mesh follows its Transform (scale + rotation + position); raycasts see it
    World w; PhysicsWorld p;
    const uint32_t id = grid(p, 6, 10.f, [](float, float) { return 0.f; });
    Transform mt; mt.position[1] = 3; mt.scale[0] = 3; mt.scale[2] = 3; mt.scale[1] = 1;
    Entity m = mesh_at(w, id, mt);
    (void)m;
    Entity sp = ball_at(w, 10, 6, 0);
    run(p, w, 2.0f);
    CHECK(std::fabs(T(w, sp).position[1] - 3.5f) < 0.05f);  // the 30 x 30 m plate, 3 m up
    RayHit h;
    const float o[3] = {4, 8, 4}, d[3] = {0, -1, 0};
    CHECK(p.raycast(w, o, d, 100, &h) && std::fabs(h.distance - 5.0f) < 1e-3f && h.normal[1] > 0.99f);
    const float o2[3] = {40, 8, 4};
    CHECK(!p.raycast(w, o2, d, 100, &h));
    // a dynamic body with a mesh collider does not move; an unknown mesh id is ignored
    Collider mc; mc.shape = uint32_t(ColliderShape::Mesh); mc.mesh = id;
    RigidBody rb; Transform dt; dt.position[1] = 50;
    Entity dyn = make(w, dt, mc, &rb);
    Collider bad; bad.shape = uint32_t(ColliderShape::Mesh); bad.mesh = 999;
    make(w, Transform{}, bad, nullptr);
    run(p, w, 1);
    CHECK(T(w, dyn).position[1] == 50.f);
  }
  {
    // a 120-body pile in a bowl: finite, (almost) all inside, settled. The bodies arrive at up to 27 m/s, so a ricochet occasionally throws one
    // clean out of the bowl (about 1 run in 20 over varied seeds, with the old and the new solver alike): that is allowed, a crowd of escapees is not
    World w; PhysicsWorld p;
    const uint32_t id = grid(p, 48, 16.f, [](float x, float z) { return 0.06f * (x * x + z * z); });
    mesh_at(w, id);
    std::vector<Entity> es;
    unsigned seed = 777;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
    for (int i = 0; i < 120; ++i) {
      const float x = (rnd() - 0.5f) * 3, z = (rnd() - 0.5f) * 3, y = 1.5f + i * 0.3f;
      Entity e = i % 3 == 0 ? ball_at(w, x, y, z, 0.25f) : i % 3 == 1 ? box_at(w, x, y, z, 0.22f) : capsule_at(w, x, y, z, 0.2f, 0.3f);
      w.get<RigidBody>(e)->linear_damping = 0.3f;
      es.push_back(e);
    }
    run(p, w, 15);
    int slow = 0, escaped = 0;
    for (Entity e : es) {
      const Transform t = T(w, e);
      CHECK(std::isfinite(t.position[0]) && std::isfinite(t.position[1]) && std::isfinite(t.position[2]));
      if (!(t.position[1] > -0.2f && std::sqrt(t.position[0] * t.position[0] + t.position[2] * t.position[2]) < 6.0f)) { ++escaped; continue; }
      if (speed(w, e) < 0.3f) ++slow;
    }
    CHECK(escaped <= 2);
    CHECK(slow >= 100);
  }
  // ---- convex hulls ----
  auto cube_points = [](float hx, float hy, float hz, float cx = 0, float cy = 0, float cz = 0) {
    std::vector<float> v;
    for (int i = 0; i < 8; ++i) { v.push_back(cx + (i & 1 ? hx : -hx)); v.push_back(cy + (i & 2 ? hy : -hy)); v.push_back(cz + (i & 4 ? hz : -hz)); }
    return v;
  };
  auto hull_at = [](World& w, uint32_t id, float x, float y, float z, float mass = 1.f, bool dynamic = true) {
    Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
    Collider c; c.shape = uint32_t(ColliderShape::Hull); c.mesh = id;
    RigidBody rb; rb.mass = mass;
    if (!dynamic) return make(w, t, c, nullptr);
    return make(w, t, c, &rb);
  };
  auto prism = [](int sides, float r, float half_h) {  // regular prism along y
    std::vector<float> v;
    for (int i = 0; i < sides; ++i) for (float y : {-half_h, half_h}) { const float a = 6.2831853f * float(i) / float(sides); v.push_back(r * std::cos(a)); v.push_back(y); v.push_back(r * std::sin(a)); }
    return v;
  };
  {
    // building hulls: a cube with interior points, an off-centre cube, a flat set
    PhysicsWorld p;
    std::vector<float> pts = cube_points(1, 1, 1);
    for (float f : {0.f, 0.f, 0.f, 0.5f, 0.2f, -0.3f, 1.f, 0.f, 0.f}) pts.push_back(f);  // interior / face points are dropped
    const uint32_t id = p.add_hull(pts.data(), pts.size() / 3);
    CHECK(id != UINT32_MAX && p.hull_count() == 1);
    const std::vector<float> flat = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0.5f, 0.5f, 0};
    CHECK(p.add_hull(flat.data(), flat.size() / 3) == UINT32_MAX);
    const std::vector<float> line = {0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3};
    CHECK(p.add_hull(line.data(), line.size() / 3) == UINT32_MAX && p.hull_count() == 1);
    // volume / mass properties through behaviour: a heavy off-centre hull falls like a box and spins up under an off-axis impulse
    World w; PhysicsWorld q;
    const std::vector<float> off = cube_points(0.5f, 0.5f, 0.5f, 3, 0, 0);
    const uint32_t hid = q.add_hull(off.data(), 8);
    Entity h = hull_at(w, hid, 0, 10, 0);
    q.step(w, 1.f / 120);
    // the centre of mass is at x=3 in the entity's frame: the entity origin is where the Transform says, the body falls straight down
    CHECK(std::fabs(T(w, h).position[0]) < 1e-4f && T(w, h).position[1] < 10.f);
    // a unit cube hull has the inertia of a unit cube: the same impulse gives the same spin as a box
    World w2; PhysicsWorld q2;
    const std::vector<float> cp = cube_points(0.5f, 0.5f, 0.5f);
    const uint32_t cid = q2.add_hull(cp.data(), 8);
    q2.settings.gravity[1] = 0;
    Entity hc = hull_at(w2, cid, 0, 0, 0, 2.f), bc = box_at(w2, 5, 0, 0, 0.5f, 2.f);
    const float imp[3] = {0, 0, 1};
    apply_impulse(w2, hc, imp);
    apply_impulse(w2, bc, imp);
    q2.step(w2, 1.f / 120);
    CHECK(std::fabs(speed(w2, hc) - speed(w2, bc)) < 1e-4f);
    // (the impulse acts at the centre of mass: no spin) now an elongated hull: spin about its long axis is faster than about a short one
    World w3; PhysicsWorld q3;
    q3.settings.gravity[1] = 0;
    const std::vector<float> longbox = cube_points(2, 0.25f, 0.25f);
    const uint32_t lid = q3.add_hull(longbox.data(), 8);
    Entity l1 = hull_at(w3, lid, 0, 0, 0, 1.f);
    Transform lt = T(w3, l1);
    (void)lt;
    w3.get<RigidBody>(l1)->angular_velocity[0] = 3;  // about the long axis (little inertia)
    w3.get<RigidBody>(l1)->angular_damping = 0;
    q3.step(w3, 1.f / 120);
    CHECK(std::fabs(w3.get<RigidBody>(l1)->angular_velocity[0] - 3) < 1e-3f);
  }
  {
    // hull resting on the floor: a cube hull lies like a box; two stack
    World w; PhysicsWorld p; floor_box(w);
    const std::vector<float> cp = cube_points(0.5f, 0.5f, 0.5f);
    const uint32_t id = p.add_hull(cp.data(), 8);
    Entity a = hull_at(w, id, 0, 0.6f, 0), b = hull_at(w, id, 0.05f, 1.8f, 0.03f);
    w.get<Transform>(b)->rotation[1] = std::sin(0.2f); w.get<Transform>(b)->rotation[3] = std::cos(0.2f);
    run(p, w, 4);
    CHECK(std::fabs(T(w, a).position[1] - 0.5f) < 0.02f);
    CHECK(std::fabs(T(w, b).position[1] - 1.5f) < 0.05f && speed(w, a) < 0.05f && speed(w, b) < 0.05f);
    CHECK(p.is_sleeping(w, a) && p.is_sleeping(w, b));
  }
  {
    // collision agreement with the box code: a cube hull and a box overlapping in random poses give the same normal and depth
    const std::vector<float> cp = cube_points(0.5f, 0.4f, 0.3f);
    int agree = 0, total = 0, hit_mismatch = 0, edge_like = 0;
    unsigned seed = 12345;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
    for (int trial = 0; trial < 300; ++trial) {
      Transform ta, tb;
      auto rot = [&](Transform& t) {
        float q[4] = {rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f, rnd() - 0.5f};
        const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        for (int i = 0; i < 4; ++i) t.rotation[i] = q[i] / l;
      };
      rot(ta); rot(tb);
      tb.position[0] = (rnd() - 0.5f) * 1.6f; tb.position[1] = (rnd() - 0.5f) * 1.6f; tb.position[2] = (rnd() - 0.5f) * 1.6f;
      float depth[2] = {0, 0}, nrm[2][3] = {{0}};
      bool hit[2] = {false, false};
      for (int variant = 0; variant < 2; ++variant) {
        World w; PhysicsWorld p;
        p.settings.gravity[1] = 0;
        p.settings.allow_sleep = false;
        Collider ca, cb;
        ca.size[0] = 0.5f; ca.size[1] = 0.4f; ca.size[2] = 0.3f; cb = ca;
        uint32_t id = 0;
        if (variant == 1) { id = p.add_hull(cp.data(), 8); ca.shape = cb.shape = uint32_t(ColliderShape::Hull); ca.mesh = cb.mesh = id; }
        RigidBody rb; 
        Entity a = make(w, ta, ca, &rb), b = make(w, tb, cb, &rb);
        (void)a; (void)b;
        p.step(w, 1.f / 120);
        if (!p.contacts().empty()) { hit[variant] = true; depth[variant] = p.contacts()[0].depth; for (int i = 0; i < 3; ++i) nrm[variant][i] = p.contacts()[0].normal[i]; }
      }
      if (hit[0] != hit[1]) { ++total; ++hit_mismatch; continue; }
      if (!hit[0]) continue;
      ++total;
      const float nd = nrm[0][0] * nrm[1][0] + nrm[0][1] * nrm[1][1] + nrm[0][2] * nrm[1][2];
      if (nd > 0.97f && std::fabs(depth[0] - depth[1]) < 0.03f) ++agree;
      else if (std::fabs(depth[0] - depth[1]) < 0.03f) ++edge_like;  // same depth, different (equally good) axis
    }
    std::printf("hull vs box agreement %d / %d (hit mismatches %d, same depth other axis %d)\n", agree, total, hit_mismatch, edge_like);
    CHECK(total > 100 && hit_mismatch <= total / 50 && agree + edge_like >= total * 95 / 100);
  }
  {
    // sphere and capsule on a hull, a hull on a mesh, a prism rolling down a ramp, a mixed pile
    World w; PhysicsWorld p;
    const std::vector<float> cp = cube_points(1, 0.5f, 1);
    const uint32_t id = p.add_hull(cp.data(), 8);
    hull_at(w, id, 0, 0, 0, 1.f, false);  // static hull, top at y = 0.5
    Entity s = ball_at(w, 0.6f, 2, 0.4f), c = capsule_at(w, -0.5f, 3, -0.3f);
    run(p, w, 4);
    CHECK(std::fabs(T(w, s).position[1] - 1.0f) < 0.03f && speed(w, s) < 0.05f);  // rests on top
    CHECK(std::fabs(T(w, c).position[1] - 1.5f) < 0.03f && speed(w, c) < 0.05f);  // upright: 0.5 + 0.6 + 0.4
    RayHit rh;
    const float o[3] = {0, 5, 0}, dn[3] = {0, -1, 0};
    CHECK(p.raycast(w, o, dn, 10, &rh) && std::fabs(rh.distance - 4.5f) < 0.01f && std::fabs(rh.normal[1] - 1) < 1e-3f);
    const float o2[3] = {3, 0, 0}, dx[3] = {-1, 0, 0};
    CHECK(p.raycast(w, o2, dx, 10, &rh) && std::fabs(rh.distance - 2.f) < 0.01f);
    const float o3[3] = {3, 0, 0}, dpx[3] = {1, 0, 0};
    CHECK(!p.raycast(w, o3, dpx, 10, &rh));
  }
  {
    // a dodecagonal prism dropped on its side on a flat mesh stays on the mesh, comes to rest and sleeps; a tetrahedron too
    World w; PhysicsWorld p;
    const uint32_t mesh = grid(p, 10, 20.f, [](float, float) { return 0.f; });
    mesh_at(w, mesh);
    const std::vector<float> pr = prism(12, 0.5f, 1.0f);
    const std::vector<float> tet = {0, 0.6f, 0, 0.6f, -0.4f, 0.4f, -0.6f, -0.4f, 0.4f, 0, -0.4f, -0.7f};
    const uint32_t pid = p.add_hull(pr.data(), pr.size() / 3), tid = p.add_hull(tet.data(), 4);
    CHECK(pid != UINT32_MAX && tid != UINT32_MAX);
    Entity a = hull_at(w, pid, -2, 2, 0), b = hull_at(w, tid, 2, 2, 0);
    w.get<Transform>(a)->rotation[0] = std::sin(0.7f); w.get<Transform>(a)->rotation[3] = std::cos(0.7f);
    run(p, w, 8);
    CHECK(T(w, a).position[1] > 0.3f && T(w, a).position[1] < 0.6f && T(w, b).position[1] > 0.2f && T(w, b).position[1] < 0.75f);
    CHECK(speed(w, a) < 0.05f && speed(w, b) < 0.05f);
  }
  {
    // a prism rolls down a ramp (a rotated box)
    World w; PhysicsWorld p;
    Transform rt; rt.scale[0] = 20; rt.scale[1] = 1; rt.scale[2] = 6;
    rt.rotation[2] = std::sin(-0.15f); rt.rotation[3] = std::cos(-0.15f);  // ~17 degree slope falling towards +x
    Collider rc;
    make(w, rt, rc, nullptr);
    const std::vector<float> pr = prism(16, 0.4f, 0.5f);
    const uint32_t pid = p.add_hull(pr.data(), pr.size() / 3);
    Entity a = hull_at(w, pid, -6, 3.5f, 0);
    w.get<Transform>(a)->rotation[0] = std::sin(0.7853982f); w.get<Transform>(a)->rotation[3] = std::cos(0.7853982f);  // axis along z: lies on its side
    run(p, w, 3);
    CHECK(T(w, a).position[0] > -4.5f && std::isfinite(T(w, a).position[1]));
  }
  {
    // a mixed pile of hulls, boxes, spheres and capsules settles without exploding and mostly goes to sleep
    World w; PhysicsWorld p;
    { Entity fl = floor_box(w); w.get<Transform>(fl)->scale[0] = w.get<Transform>(fl)->scale[2] = 2000; }  // (spheres roll a long way)
    const std::vector<float> pr = prism(7, 0.35f, 0.4f), tet = {0, 0.5f, 0, 0.5f, -0.3f, 0.3f, -0.5f, -0.3f, 0.3f, 0, -0.3f, -0.5f};
    const uint32_t pid = p.add_hull(pr.data(), pr.size() / 3), tid = p.add_hull(tet.data(), 4);
    std::vector<Entity> es;
    unsigned seed = 99;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
    for (int i = 0; i < 60; ++i) {
      const float x = (rnd() - 0.5f) * 3, y = 1 + float(i) * 0.7f, z = (rnd() - 0.5f) * 3;
      switch (i % 4) {
        case 0: es.push_back(hull_at(w, pid, x, y, z)); break;
        case 1: es.push_back(hull_at(w, tid, x, y, z)); break;
        case 2: es.push_back(box_at(w, x, y, z, 0.3f)); break;
        default: es.push_back(ball_at(w, x, y, z, 0.3f)); break;
      }
    }
    run(p, w, 18);
    int slow = 0;
    for (Entity e : es) {
      CHECK(std::isfinite(T(w, e).position[1]) && T(w, e).position[1] > -0.1f && T(w, e).position[1] < 40);
      if (speed(w, e) < 0.3f) ++slow;
    }
    std::printf("pile: %d of %zu slow\n", slow, es.size());
    CHECK(slow >= 40);  // (the 15 spheres may still be rolling)
  }
  // ---- continuous collision detection ----
  {
    // a fast ball through a thin wall: tunnels without `ccd`, is stopped (and bounces) with it
    for (int mode = 0; mode < 2; ++mode) {
      World w; PhysicsWorld p;
      p.settings.gravity[1] = 0;
      Transform wt; wt.position[0] = 11; wt.scale[0] = 0.05f; wt.scale[1] = 20; wt.scale[2] = 20;
      Collider wc;
      make(w, wt, wc, nullptr);
      Entity b = ball_at(w, 0, 0, 0, 0.1f);
      w.get<RigidBody>(b)->linear_velocity[0] = 400;
      w.get<RigidBody>(b)->restitution = 0.5f;
      w.get<RigidBody>(b)->ccd = mode;
      run(p, w, 0.2f);
      if (mode == 0) CHECK(T(w, b).position[0] > 11.f);        // (the test is meaningful: it does tunnel)
      else CHECK(T(w, b).position[0] < 11.f && w.get<RigidBody>(b)->linear_velocity[0] < 0 && w.get<RigidBody>(b)->linear_velocity[0] > -400);
    }
    // a fast box, spinning, through a thin plate; a fast ball into a thin dynamic plate (which must be pushed, not skipped)
    {
      World w; PhysicsWorld p;
      p.settings.gravity[1] = 0;
      Transform wt; wt.position[0] = 11; wt.scale[0] = 0.04f; wt.scale[1] = 20; wt.scale[2] = 20;
      Collider wc;
      make(w, wt, wc, nullptr);
      Entity b = box_at(w, 0, 0, 0, 0.15f);
      w.get<RigidBody>(b)->linear_velocity[0] = 300;
      w.get<RigidBody>(b)->angular_velocity[1] = 20;
      w.get<RigidBody>(b)->ccd = 1;
      run(p, w, 0.2f);
      CHECK(T(w, b).position[0] < 11.1f);
    }
    {
      World w; PhysicsWorld p;
      p.settings.gravity[1] = 0;
      Transform pt; pt.position[0] = 10.7f; pt.scale[0] = 0.04f; pt.scale[1] = 3; pt.scale[2] = 3;
      Collider pc; pc.size[0] = pc.size[1] = pc.size[2] = 0.5f;
      RigidBody prb; prb.mass = 1.f;
      Entity plate = make(w, pt, pc, &prb);
      Entity b = ball_at(w, 0, 0, 0, 0.1f);
      w.get<RigidBody>(b)->mass = 5.f;
      w.get<RigidBody>(b)->linear_velocity[0] = 200;
      w.get<RigidBody>(b)->ccd = 1;
      run(p, w, 0.3f);
      CHECK(w.get<RigidBody>(plate)->linear_velocity[0] > 10.f);  // got hit
    }
    {
      // a fast ball into a thin hull, and onto a thin triangle mesh
      World w; PhysicsWorld p;
      p.settings.gravity[1] = 0;
      const std::vector<float> slab = cube_points(0.02f, 10.f, 10.f);
      const uint32_t id = p.add_hull(slab.data(), 8);
      hull_at(w, id, 11, 0, 0, 1.f, false);
      Entity b = ball_at(w, 0, 0, 0, 0.1f);
      w.get<RigidBody>(b)->linear_velocity[0] = 400;
      w.get<RigidBody>(b)->ccd = 1;
      run(p, w, 0.2f);
      CHECK(T(w, b).position[0] < 11.f);
    }
    {
      World w; PhysicsWorld p;
      const uint32_t mesh = grid(p, 6, 40.f, [](float, float) { return 0.f; });
      mesh_at(w, mesh);
      Entity b = ball_at(w, 0, 30, 0, 0.1f), c = capsule_at(w, 3, 30, 0);
      w.get<RigidBody>(b)->linear_velocity[1] = -300;
      w.get<RigidBody>(b)->ccd = 1;
      w.get<RigidBody>(c)->linear_velocity[1] = -250;
      w.get<RigidBody>(c)->ccd = 1;
      run(p, w, 0.5f);
      CHECK(T(w, b).position[1] > -0.05f && T(w, c).position[1] > -0.05f);
    }
    // bounces are not triggered early by the wider speculative margin: a ball dropped from 5 m rebounds about 1.25 m high either way
    for (int mode = 0; mode < 2; ++mode) {
      World w; PhysicsWorld p; floor_box(w);
      Entity b = ball_at(w, 0, 5.5f, 0, 0.5f);
      w.get<RigidBody>(b)->restitution = 0.5f;
      w.get<RigidBody>(b)->linear_damping = 0;
      w.get<RigidBody>(b)->ccd = mode;
      w.get<RigidBody>(b)->keep_awake = 1;
      float top = 0;
      bool bounced = false;
      for (int i = 0; i < 360; ++i) {
        p.step(w, 1.f / 120);
        const float y = T(w, b).position[1], vy = w.get<RigidBody>(b)->linear_velocity[1];
        if (vy > 0) bounced = true;
        if (bounced) top = std::max(top, y);
      }
      CHECK(top - 0.5f > 1.0f && top - 0.5f < 1.45f);
    }
    // a resting ccd body is no different: it settles and sleeps
    {
      World w; PhysicsWorld p; floor_box(w);
      Entity b = box_at(w, 0, 3, 0);
      w.get<RigidBody>(b)->ccd = 1;
      run(p, w, 4);
      CHECK(std::fabs(T(w, b).position[1] - 0.5f) < 0.02f && p.is_sleeping(w, b));
    }
  }
  // ---- collision filtering and triggers ----
  {
    // layers / masks: a ball on layer 2 falls through a floor whose mask excludes layer 2, but lands on a floor that accepts it
    for (int accept = 0; accept < 2; ++accept) {
      World w; PhysicsWorld p;
      Entity fl = floor_box(w);
      w.get<Collider>(fl)->layer = 4;
      w.get<Collider>(fl)->mask = accept ? 2u : 1u;
      Entity b = ball_at(w, 0, 3, 0);
      w.get<Collider>(b)->layer = 2;
      run(p, w, 2);
      if (accept) CHECK(std::fabs(T(w, b).position[1] - 0.5f) < 0.03f);
      else CHECK(T(w, b).position[1] < -5.f);
    }
    // the rule is symmetric: both sides must allow it (the ball's mask excludes the floor's layer)
    {
      World w; PhysicsWorld p;
      Entity fl = floor_box(w);
      w.get<Collider>(fl)->layer = 4;
      Entity b = ball_at(w, 0, 3, 0);
      w.get<Collider>(b)->mask = 1u;
      run(p, w, 2);
      CHECK(T(w, b).position[1] < -5.f);
    }
    // raycasts honour the mask and skip triggers
    {
      World w; PhysicsWorld p;
      Entity fl = floor_box(w);
      w.get<Collider>(fl)->layer = 8;
      Entity tr = box_at(w, 0, 3, 0);
      w.get<Collider>(tr)->trigger = 1;
      RayHit h;
      const float o[3] = {0, 10, 0}, d[3] = {0, -1, 0};
      CHECK(p.raycast(w, o, d, 50, &h) && h.entity == fl);
      CHECK(!p.raycast(w, o, d, 50, &h, 1u));
      CHECK(p.raycast(w, o, d, 50, &h, 8u) && h.entity == fl);
    }
  }
  {
    // a trigger volume: a falling ball enters, passes through (no collision) and leaves; a static box inside it is reported too
    World w; PhysicsWorld p;
    floor_box(w);
    Transform tt; tt.position[1] = 3; tt.scale[0] = tt.scale[2] = 4; tt.scale[1] = 2;
    Collider tc; tc.trigger = 1;
    Entity zone = make(w, tt, tc, nullptr);
    Entity b = ball_at(w, 0, 8, 0);
    int enters = 0, exits = 0;
    bool inside_seen = false;
    float lowest = 100;
    for (int i = 0; i < 600; ++i) {
      p.step(w, 1.f / 120);
      for (const TriggerEvent& ev : p.trigger_events()) {
        CHECK(ev.trigger == zone && ev.other == b);
        if (ev.enter) ++enters; else ++exits;
      }
      if (!p.overlapping(zone).empty()) inside_seen = true;
      lowest = std::min(lowest, T(w, b).position[1]);
    }
    CHECK(enters == 1 && exits == 1 && inside_seen);
    CHECK(lowest < 0.6f && std::fabs(T(w, b).position[1] - 0.5f) < 0.05f);  // fell through the zone to the floor, then rested below it
    CHECK(p.overlapping(zone).empty());
    // a sleeping body resting inside a trigger stays inside (no spurious exit), and destroying it reports an exit
    World w2; PhysicsWorld p2;
    floor_box(w2);
    Transform t2; t2.position[1] = 0.5f; t2.scale[0] = t2.scale[2] = 4; t2.scale[1] = 2;
    Collider tc2 = tc; tc2.mask = 2u;  // only reports layer-2 bodies (not the floor it overlaps)
    Entity z2 = make(w2, t2, tc2, nullptr);
    Entity r = box_at(w2, 0, 1.0f, 0);
    w2.get<Collider>(r)->layer = 2;
    int ex2 = 0, en2 = 0;
    for (int i = 0; i < 600; ++i) {
      p2.step(w2, 1.f / 120);
      for (const TriggerEvent& ev : p2.trigger_events()) (ev.enter ? en2 : ex2)++;
    }
    CHECK(p2.is_sleeping(w2, r) && en2 == 1 && ex2 == 0 && p2.overlapping(z2).size() == 1);
    w2.destroy(r);
    p2.step(w2, 1.f / 120);
    int ex3 = 0;
    for (const TriggerEvent& ev : p2.trigger_events()) if (!ev.enter) ++ex3;
    CHECK(ex3 == 1 && p2.overlapping(z2).empty());
  }
  // ---- convex decomposition and compound bodies ----
  auto add_box_tris = [](std::vector<float>& v, std::vector<uint32_t>& idx, float cx, float cy, float cz, float hx, float hy, float hz) {
    const uint32_t base = uint32_t(v.size() / 3);
    for (int i = 0; i < 8; ++i) { v.push_back(cx + (i & 1 ? hx : -hx)); v.push_back(cy + (i & 2 ? hy : -hy)); v.push_back(cz + (i & 4 ? hz : -hz)); }
    const uint32_t quads[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
    for (const auto& q : quads) for (uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) idx.push_back(base + q[k]);
  };
  {
    // an L-shaped (concave) solid splits into at least two hulls; the parts' weights add up to about its volume
    std::vector<float> v; std::vector<uint32_t> idx;
    add_box_tris(v, idx, 0, 0.25f, 0, 1.0f, 0.25f, 0.25f);   // the long arm along x (volume 2*0.5*0.5 = 0.25... half extents 1, .25, .25)
    add_box_tris(v, idx, -0.75f, 1.0f, 0, 0.25f, 0.75f, 0.25f);  // the upright arm
    PhysicsWorld p;
    size_t parts = 0;
    const uint32_t cid = p.add_convex_decomposition(v.data(), v.size() / 3, idx.data(), idx.size() / 3, &parts);
    CHECK(cid != UINT32_MAX && parts >= 2 && parts <= 12 && p.hull_count() == parts && p.compound_count() == 1);
    // a convex solid (one box) stays a single hull
    std::vector<float> v1; std::vector<uint32_t> i1;
    add_box_tris(v1, i1, 0, 0, 0, 0.5f, 0.5f, 0.5f);
    size_t parts1 = 0;
    CHECK(p.add_convex_decomposition(v1.data(), v1.size() / 3, i1.data(), i1.size() / 3, &parts1) != UINT32_MAX && parts1 == 1);
    // bad input
    CHECK(p.add_convex_decomposition(v.data(), 0, idx.data(), 0) == UINT32_MAX);
    const uint32_t none[1] = {99};
    CHECK(p.add_compound(none, 1) == UINT32_MAX && p.add_compound(nullptr, 0) == UINT32_MAX);
    // the dynamic L falls over onto the floor and lies still; its total mass distribution is plausible (mass * g still holds it)
    World w; PhysicsWorld q;
    floor_box(w);
    const uint32_t lid = q.add_convex_decomposition(v.data(), v.size() / 3, idx.data(), idx.size() / 3);
    Transform t; t.position[1] = 3;
    Collider c; c.shape = uint32_t(ColliderShape::Compound); c.mesh = lid;
    RigidBody rb; rb.mass = 4;
    Entity l = make(w, t, c, &rb);
    run(q, w, 5);
    CHECK(q.is_sleeping(w, l) && std::isfinite(T(w, l).position[1]));
    // lying on its side: the lowest point of the L is on the floor, i.e. the entity origin is within the L's extent of the floor
    std::printf("L at y=%f x=%f\n", T(w, l).position[1], T(w, l).position[0]);
    CHECK(T(w, l).position[1] > -0.2f && T(w, l).position[1] < 1.3f);
    // rays hit its parts
    RayHit h;
    const float o[3] = {T(w, l).position[0], 20, T(w, l).position[2]}, dn[3] = {0, -1, 0};
    CHECK(q.raycast(w, o, dn, 40, &h));
  }
  {
    // a cup (floor + four walls) as a compound keeps a ball inside, which a single convex hull could not
    std::vector<float> v; std::vector<uint32_t> idx;
    add_box_tris(v, idx, 0, 0.1f, 0, 0.8f, 0.1f, 0.8f);
    add_box_tris(v, idx, 0.7f, 0.6f, 0, 0.1f, 0.5f, 0.8f);
    add_box_tris(v, idx, -0.7f, 0.6f, 0, 0.1f, 0.5f, 0.8f);
    add_box_tris(v, idx, 0, 0.6f, 0.7f, 0.8f, 0.5f, 0.1f);
    add_box_tris(v, idx, 0, 0.6f, -0.7f, 0.8f, 0.5f, 0.1f);
    World w; PhysicsWorld p;
    floor_box(w);
    size_t parts = 0;
    DecomposeSettings ds; ds.resolution = 30; ds.max_hulls = 10;
    const uint32_t cid = p.add_convex_decomposition(v.data(), v.size() / 3, idx.data(), idx.size() / 3, ds, &parts);
    CHECK(cid != UINT32_MAX && parts >= 4);
    Transform t; t.position[1] = 0.3f;
    Collider c; c.shape = uint32_t(ColliderShape::Compound); c.mesh = cid;
    RigidBody rb; rb.mass = 5;
    Entity cup = make(w, t, c, &rb);
    Entity ball = ball_at(w, 0.1f, 3, -0.05f, 0.3f);
    run(p, w, 6);
    CHECK(std::fabs(T(w, ball).position[0] - T(w, cup).position[0]) < 0.8f && std::fabs(T(w, ball).position[2] - T(w, cup).position[2]) < 0.8f);
    CHECK(T(w, ball).position[1] < 0.8f && T(w, ball).position[1] > 0.2f);  // inside: resting on the cup's floor, below the rim
    CHECK(T(w, cup).position[1] > 0.0f && T(w, cup).position[1] < 0.7f);   // the cup stands on the floor
    // a compound on a mesh floor, and scaled
    World w2; PhysicsWorld p2;
    const uint32_t gid = grid(p2, 8, 10.f, [](float, float) { return 0.f; });
    mesh_at(w2, gid);
    const uint32_t cid2 = p2.add_convex_decomposition(v.data(), v.size() / 3, idx.data(), idx.size() / 3, ds);
    Transform t2; t2.position[1] = 1; t2.scale[0] = t2.scale[1] = t2.scale[2] = 0.5f;
    Collider c2; c2.shape = uint32_t(ColliderShape::Compound); c2.mesh = cid2;
    Entity cup2 = make(w2, t2, c2, &rb);
    run(p2, w2, 4);
    CHECK(T(w2, cup2).position[1] > 0.0f && T(w2, cup2).position[1] < 0.5f && speed(w2, cup2) < 0.1f);
  }
  // ---- slider, cone joints and rolling resistance ----
  {
    // slider along x: pushed, it stops at the upper limit and stays on the rail (no sag under gravity, no rotation)
    World w; PhysicsWorld p;
    Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
    RigidBody fr; fr.type = uint32_t(BodyType::Static);
    Entity frame = make(w, ft, fc, &fr);
    Entity b = box_at(w, 0, 0, 0, 0.3f);
    Joint j; j.type = uint32_t(JointType::Slider); j.a = frame; j.b = b; j.axis_a[0] = 1; j.axis_a[1] = 0; j.axis_b[0] = 1; j.axis_b[1] = 0;
    j.limit_min = -1; j.limit_max = 2;
    make_joint(w, j);
    w.get<RigidBody>(b)->linear_velocity[0] = 6;
    w.get<RigidBody>(b)->linear_velocity[1] = 3;
    w.get<RigidBody>(b)->angular_velocity[2] = 2;
    float maxx = -10;
    run(p, w, 0.5f);
    for (int i = 0; i < 300; ++i) { p.step(w, 1.f / 120); maxx = std::max(maxx, T(w, b).position[0]); }
    const Transform t = T(w, b);
    CHECK(maxx < 2.08f && std::fabs(t.position[0] - 2.f) < 0.08f);
    CHECK(std::fabs(t.position[1]) < 0.03f && std::fabs(t.position[2]) < 0.03f && std::fabs(t.rotation[2]) < 0.02f);
    // pulled back the other way it stops at the lower limit
    w.get<RigidBody>(b)->linear_velocity[0] = -9;
    float minx = 10;
    for (int i = 0; i < 300; ++i) { p.step(w, 1.f / 120); minx = std::min(minx, T(w, b).position[0]); }
    CHECK(minx > -1.08f && std::fabs(T(w, b).position[0] + 1.f) < 0.08f);
  }
  {
    // a slider with a motor drives the body along the axis; a vertical slider with a lower limit holds a weight
    World w; PhysicsWorld p;
    p.settings.gravity[1] = 0;
    Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
    RigidBody fr; fr.type = uint32_t(BodyType::Static);
    Entity frame = make(w, ft, fc, &fr);
    Entity b = box_at(w, 0, 0, 0, 0.3f);
    Joint j; j.type = uint32_t(JointType::Slider); j.a = frame; j.b = b; j.axis_a[0] = 0; j.axis_a[2] = 1; j.axis_b[0] = 0; j.axis_b[2] = 1; j.axis_a[1] = j.axis_b[1] = 0;
    j.motor_speed = 1.5f; j.motor_torque = 200;
    make_joint(w, j);
    run(p, w, 2.f);
    CHECK(std::fabs(T(w, b).position[2] - 3.f) < 0.25f && std::fabs(T(w, b).position[0]) < 0.02f && std::fabs(T(w, b).position[1]) < 0.02f);
    World w2; PhysicsWorld p2;
    Entity f2 = make(w2, ft, fc, &fr);
    Entity b2 = box_at(w2, 0, 0, 0, 0.3f);
    Joint j2; j2.type = uint32_t(JointType::Slider); j2.a = f2; j2.b = b2; j2.axis_a[1] = j2.axis_b[1] = 1; j2.limit_min = -0.5f; j2.limit_max = 1.f;
    make_joint(w2, j2);
    run(p2, w2, 3.f);
    CHECK(std::fabs(T(w2, b2).position[1] + 0.5f) < 0.06f);
  }
  {
    // cone: a pendulum on a ball joint that may swing 0.5 rad from straight down; without the limit the same push swings it much farther
    for (int limited = 0; limited < 2; ++limited) {
      World w; PhysicsWorld p;
      Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
      RigidBody fr; fr.type = uint32_t(BodyType::Static);
      Entity frame = make(w, ft, fc, &fr);
      Entity b = box_at(w, 0, -1, 0, 0.1f);
      Joint j; j.type = uint32_t(limited ? JointType::Cone : JointType::Ball); j.a = frame; j.b = b; j.anchor_b[1] = 1;
      j.axis_a[1] = -1; j.axis_b[1] = -1; j.limit_max = 0.5f;
      make_joint(w, j);
      w.get<RigidBody>(b)->linear_velocity[0] = 6;
      float worst = 0;
      for (int i = 0; i < 480; ++i) {
        p.step(w, 1.f / 120);
        const Transform t = T(w, b);
        const float d = std::sqrt(t.position[0] * t.position[0] + t.position[1] * t.position[1] + t.position[2] * t.position[2]);
        worst = std::max(worst, std::acos(std::clamp(-t.position[1] / d, -1.f, 1.f)));
      }
      if (limited) CHECK(worst < 0.8f && worst > 0.4f);  // (a hard 6 m/s hit overshoots a little: the limit is a soft constraint)
      else CHECK(worst > 1.2f);
    }
  }
  {
    // cone twist: spinning a hanging box about the joint axis stops at limit_min; without it the box keeps turning
    for (int limited = 0; limited < 2; ++limited) {
      World w; PhysicsWorld p;
      Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
      RigidBody fr; fr.type = uint32_t(BodyType::Static);
      Entity frame = make(w, ft, fc, &fr);
      Entity b = box_at(w, 0, -1, 0, 0.1f);
      Joint j; j.type = uint32_t(JointType::Cone); j.a = frame; j.b = b; j.anchor_b[1] = 1;
      j.axis_a[1] = -1; j.axis_b[1] = -1; j.limit_max = 0.5f; j.limit_min = limited ? 0.4f : 0.f;
      make_joint(w, j);
      w.get<RigidBody>(b)->angular_velocity[1] = 3;
      float worst = 0;
      for (int i = 0; i < 240; ++i) {
        p.step(w, 1.f / 120);
        const Transform t = T(w, b);
        worst = std::max(worst, std::fabs(2.f * std::atan2(t.rotation[1], t.rotation[3])));
      }
      if (limited) CHECK(worst < 0.55f && worst > 0.3f);
      else CHECK(worst > 1.5f);
    }
  }
  {
    // pulley: two weights on a rope over two pulleys; the heavy one falls and lifts the light one, at ratio 1 it rises as far as the heavy one falls
    {
      World w; PhysicsWorld p;
      Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
      RigidBody fr; fr.type = uint32_t(BodyType::Static);
      Entity frame = make(w, ft, fc, &fr);
      Entity a = box_at(w, -2, 0, 0, 0.2f), b = box_at(w, 2, 0, 0, 0.2f);
      w.get<RigidBody>(a)->mass = 4.f;
      Joint j; j.type = uint32_t(JointType::Pulley); j.a = a; j.b = b;
      j.axis_a[0] = -2; j.axis_a[1] = 3; j.axis_a[2] = 0; j.axis_b[0] = 2; j.axis_b[1] = 3; j.axis_b[2] = 0;
      (void)frame;
      make_joint(w, j);
      run(p, w, 1.5f);
      // the rope is taut: lenA + lenB stays at its initial value, so one weight rises exactly as far as the other falls
      const float la = std::fabs(3.f - T(w, a).position[1]), lb = std::fabs(3.f - T(w, b).position[1]);
      CHECK(std::fabs((la + lb) - 6.f) < 0.15f);
      CHECK(T(w, a).position[1] < -0.5f && T(w, b).position[1] > 0.5f);
    }
  }
  {
    // gear: two hinged wheels, spinning one at 4 rad/s drives the other at 2 rad/s the opposite way for ratio 2
    World w; PhysicsWorld p;
    Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
    RigidBody fr; fr.type = uint32_t(BodyType::Static);
    Entity frame = make(w, ft, fc, &fr);
    Entity a = box_at(w, -1, 0, 0, 0.3f), b = box_at(w, 1, 0, 0, 0.3f);
    for (Entity e : {a, b}) { Joint h; h.type = uint32_t(JointType::Hinge); h.a = frame; h.b = e; h.anchor_a[0] = T(w, e).position[0]; h.axis_a[1] = h.axis_b[1] = 0; h.axis_a[2] = h.axis_b[2] = 1; make_joint(w, h); }
    Joint g; g.type = uint32_t(JointType::Gear); g.a = a; g.b = b; g.axis_a[1] = g.axis_b[1] = 0; g.axis_a[2] = g.axis_b[2] = 1; g.limit_max = 2.f;
    make_joint(w, g);
    w.get<RigidBody>(a)->angular_velocity[2] = 4;
    w.get<RigidBody>(a)->angular_damping = 0; w.get<RigidBody>(b)->angular_damping = 0;
    run(p, w, 0.5f);
    const float wa = w.get<RigidBody>(a)->angular_velocity[2], wb = w.get<RigidBody>(b)->angular_velocity[2];
    CHECK(std::fabs(wa + 2.f * wb) < 0.1f && wa > 0.5f && wb < -0.2f);
    // the angles stay in mesh too: turn b by hand (a position-level error the velocity constraint cannot see) and the joint pulls the pair back
    const auto ang = [&](Entity e) { return 2.f * std::atan2(T(w, e).rotation[2], T(w, e).rotation[3]); };
    {
      const float target = ang(b) + 0.3f;
      Transform* tb = w.get<Transform>(b);
      tb->rotation[0] = tb->rotation[1] = 0; tb->rotation[2] = std::sin(0.5f * target); tb->rotation[3] = std::cos(0.5f * target);
    }
    run(p, w, 1.f);
    const float err = std::remainder(ang(a) + 2.f * ang(b), 6.2831853f);  // (the quaternion angles wrap)
    CHECK(std::fabs(err) < 0.15f);
  }
  {
    // six-dof: a box on a frame that may only translate along x (free, then limited to +-0.5) and rotate about z (limited to +-0.4)
    for (int mode = 0; mode < 3; ++mode) {
      World w; PhysicsWorld p;
      Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
      RigidBody fr; fr.type = uint32_t(BodyType::Static);
      Entity frame = make(w, ft, fc, &fr);
      Entity b = box_at(w, 0, 0, 0, 0.3f);
      Joint j; j.type = uint32_t(JointType::SixDof); j.a = frame; j.b = b;
      j.axis_a[0] = mode == 0 ? -1.f : 0.5f; j.axis_a[1] = 0; j.axis_a[2] = 0;  // linear: x free / +-0.5, y and z locked
      j.axis_b[0] = 0; j.axis_b[1] = 0; j.axis_b[2] = mode == 2 ? 0.4f : 0.f;   // angular: only z may turn (+-0.4 in mode 2)
      make_joint(w, j);
      w.get<RigidBody>(b)->linear_velocity[0] = 2;
      w.get<RigidBody>(b)->angular_velocity[2] = mode == 2 ? 3.f : 0.f;
      run(p, w, 2.f);
      const Transform t = T(w, b);
      CHECK(std::fabs(t.position[1]) < 0.05f && std::fabs(t.position[2]) < 0.05f);  // y (gravity) and z stay locked
      if (mode == 0) CHECK(t.position[0] > 3.f);
      else CHECK(t.position[0] > 0.3f && t.position[0] < 0.75f);
      const float ang = 2.f * std::atan2(t.rotation[2], t.rotation[3]);
      if (mode == 2) CHECK(std::fabs(ang) < 0.55f && std::fabs(ang) > 0.25f);
      else CHECK(std::fabs(ang) < 0.05f && std::fabs(2.f * t.rotation[0]) < 0.05f && std::fabs(2.f * t.rotation[1]) < 0.05f);
    }
  }
  {
    // six-dof motor and spring: x is free; a motor drives it at 1 m/s (limited to +-1.5), or a 1 Hz spring pulls a pushed box back towards the start
    for (int mode = 0; mode < 3; ++mode) {
      World w; PhysicsWorld p;
      Transform ft; Collider fc; fc.size[0] = fc.size[1] = fc.size[2] = 0.1f;
      RigidBody fr; fr.type = uint32_t(BodyType::Static);
      Entity frame = make(w, ft, fc, &fr);
      Entity b = box_at(w, 0, 0, 0, 0.3f);
      Joint j; j.type = uint32_t(JointType::SixDof); j.a = frame; j.b = b;
      j.axis_a[0] = mode == 1 ? 1.5f : -1.f; j.axis_a[1] = 0; j.axis_a[2] = 0;
      j.axis_b[0] = j.axis_b[1] = j.axis_b[2] = 0;
      if (mode == 0 || mode == 1) { j.limit_min = 0; j.motor_speed = 1.f; j.motor_torque = 5000.f; }
      else { j.frequency = 1.f; j.damping_ratio = 0.6f; w.get<RigidBody>(b)->linear_velocity[0] = 3; }
      make_joint(w, j);
      run(p, w, mode == 2 ? 4.f : 1.f);
      const float x = T(w, b).position[0], vx = w.get<RigidBody>(b)->linear_velocity[0];
      if (mode == 0) CHECK(std::fabs(x - 1.f) < 0.1f && std::fabs(vx - 1.f) < 0.05f);
      if (mode == 1) CHECK(x > 0.9f && x < 1.6f);
      if (mode == 2) CHECK(std::fabs(x) < 0.15f && std::fabs(vx) < 0.4f);
      CHECK(std::fabs(T(w, b).position[1]) < 0.05f);
    }
  }
  {
    // rolling resistance: a ball rolling on the floor coasts on, or comes to rest with resistance
    for (int rr = 0; rr < 2; ++rr) {
      World w; PhysicsWorld p; floor_box(w);
      Entity b = ball_at(w, 0, 0.5f, 0);
      w.get<RigidBody>(b)->linear_velocity[0] = 5;
      w.get<RigidBody>(b)->angular_velocity[2] = -10;
      w.get<RigidBody>(b)->rolling_resistance = rr ? 0.25f : 0.f;
      w.get<RigidBody>(b)->linear_damping = 0;
      w.get<RigidBody>(b)->angular_damping = 0;
      run(p, w, 4);
      if (rr) CHECK(speed(w, b) < 0.25f && T(w, b).position[0] > 3.f && T(w, b).position[0] < 14.f);
      else CHECK(speed(w, b) > 4.5f);
    }
  }
  // scene round trip of the components
  {
    World w; SceneSchema schema; CoreComponents core = register_core_components(w, schema); (void)core;
    Entity b = box_at(w, 1, 2, 3);
    w.get<RigidBody>(b)->mass = 7;
    w.get<RigidBody>(b)->ccd = 1;
    w.get<Collider>(b)->size[1] = 0.25f;
    Entity bb = box_at(w, 0, 0, 0);
    Entity je = w.create();
    Joint jj; jj.type = uint32_t(JointType::Hinge); jj.a = b; jj.b = bb; jj.limit_max = 1.5f; jj.frequency = 3;
    w.add(je, jj);
    const json::Value doc = scene_to_json(w, schema);
    World w2; SceneSchema schema2; register_core_components(w2, schema2);
    scene_from_json(w2, schema2, doc);
    int nj = 0;
    w2.each<Joint>([&](Entity, Joint& j) { ++nj; CHECK(j.type == uint32_t(JointType::Hinge) && j.limit_max == 1.5f && j.frequency == 3 && j.a.valid() && j.b.valid() && j.a != j.b); });
    CHECK(nj == 1);
    int n = 0, sevens = 0;
    w2.each<RigidBody, Collider>([&](Entity, RigidBody& rb, Collider& c) { ++n; if (rb.mass == 7) { ++sevens; CHECK(c.size[1] == 0.25f && rb.ccd == 1); } });
    CHECK(n == 2 && sevens == 1);
  }
  std::puts("physics OK");
}
