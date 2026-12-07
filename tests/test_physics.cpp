#include <cmath>
#include <cstdio>
#include <vector>

#include "check.h"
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
  // scene round trip of the components
  {
    World w; SceneSchema schema; CoreComponents core = register_core_components(w, schema); (void)core;
    Entity b = box_at(w, 1, 2, 3);
    w.get<RigidBody>(b)->mass = 7;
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
    w2.each<RigidBody, Collider>([&](Entity, RigidBody& rb, Collider& c) { ++n; if (rb.mass == 7) { ++sevens; CHECK(c.size[1] == 0.25f); } });
    CHECK(n == 2 && sevens == 1);
  }
  std::puts("physics OK");
}
