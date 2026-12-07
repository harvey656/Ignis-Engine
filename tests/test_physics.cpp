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
  // scene round trip of the components
  {
    World w; SceneSchema schema; CoreComponents core = register_core_components(w, schema); (void)core;
    Entity b = box_at(w, 1, 2, 3);
    w.get<RigidBody>(b)->mass = 7;
    w.get<Collider>(b)->size[1] = 0.25f;
    const json::Value doc = scene_to_json(w, schema);
    World w2; SceneSchema schema2; register_core_components(w2, schema2);
    scene_from_json(w2, schema2, doc);
    int n = 0;
    w2.each<RigidBody, Collider>([&](Entity, RigidBody& rb, Collider& c) { ++n; CHECK(rb.mass == 7 && c.size[1] == 0.25f); });
    CHECK(n == 1);
  }
  std::puts("physics OK");
}
