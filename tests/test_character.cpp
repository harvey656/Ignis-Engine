// CharacterController: standing, walking, jumping, wall sliding, steps, slope limits, following ground down a ramp, terrain, the camera and
// probe_contacts normals.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "physics/character.h"
#include "terrain/terrain_scene.h"
using namespace ignis;

static Entity box(World& w, float x, float y, float z, float hx, float hy, float hz, float rot_x = 0) {
  Entity e = w.create();
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  t.rotation[0] = std::sin(rot_x * 0.5f); t.rotation[3] = std::cos(rot_x * 0.5f);
  w.add<Transform>(e, t);
  Collider c;
  c.shape = uint32_t(ColliderShape::Box);
  c.size[0] = hx; c.size[1] = hy; c.size[2] = hz;
  w.add<Collider>(e, c);
  return e;
}

static Entity character(World& w, float x, float y, float z) {
  Entity e = w.create();
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  w.add<Transform>(e, t);
  CharacterController c;
  w.add<CharacterController>(e, c);
  w.add<Collider>(e, character_collider(c));  // its own capsule must not block it
  return e;
}

struct Scene {
  World w;
  SceneSchema schema;
  PhysicsWorld pw;
  CharacterSystem cs;
  Scene() { register_core_components(w, schema); }
  void run(Entity e, float seconds, float mx = 0, float mz = 0, bool jump = false) {
    const int frames = int(seconds * 60.f + 0.5f);
    for (int i = 0; i < frames; ++i) {
      CharacterController& c = *w.get<CharacterController>(e);
      c.move[0] = mx; c.move[2] = mz;
      if (jump && i == 0) c.jump = 1;
      pw.update(w, 1.f / 60.f);
      cs.update(w, pw, 1.f / 60.f);
    }
  }
  const float* pos(Entity e) { return w.get<Transform>(e)->position; }
  CharacterController& cc(Entity e) { return *w.get<CharacterController>(e); }
};

int main() {
  // ---- probe contacts: normal from the obstacle toward the probe ----
  {
    Scene s;
    Entity floor = box(s.w, 0, -0.5f, 0, 10, 0.5f, 10);
    CharacterController c;
    Collider probe = character_collider(c);
    Transform t;
    t.position[1] = -0.1f;  // 10 cm into the floor
    std::vector<ProbeContact> out;
    s.pw.probe_contacts(s.w, probe, t, 0xFFFFFFFFu, Entity{}, &out);
    CHECK(!out.empty());
    CHECK(out[0].entity == floor);
    CHECK(out[0].normal[1] > 0.99f);
    CHECK(std::fabs(out[0].depth - 0.1f) < 0.02f);
    out.clear();
    s.pw.probe_contacts(s.w, probe, t, 0xFFFFFFFFu, floor, &out);
    CHECK(out.empty());
  }
  // ---- standing, walking, jumping on flat ground ----
  {
    Scene s;
    box(s.w, 0, -0.5f, 0, 50, 0.5f, 50);
    Entity e = character(s.w, 0, 0.5f, 0);
    s.run(e, 1.f);
    CHECK(s.cc(e).grounded);
    CHECK(std::fabs(s.pos(e)[1]) < 0.02f);
    s.run(e, 2.f, 0, -1);
    CHECK(s.pos(e)[2] < -7.f && s.pos(e)[2] > -9.1f);
    CHECK(std::fabs(s.pos(e)[1]) < 0.02f);
    CHECK(s.cc(e).grounded);
    CHECK(std::fabs(s.cc(e).velocity[2] + s.cc(e).walk_speed) < 0.05f);
    s.run(e, 1.f);  // stops (accelerates to zero)
    CHECK(std::fabs(s.cc(e).velocity[2]) < 1e-3f);
    // jump: rises about v^2 / 2g and lands again
    float top = 0;
    for (int i = 0; i < 90; ++i) {
      s.run(e, 1.f / 60.f, 0, 0, i == 0);
      top = std::max(top, s.pos(e)[1]);
    }
    const float expect = s.cc(e).jump_speed * s.cc(e).jump_speed / (2.f * s.cc(e).gravity);
    CHECK(top > expect * 0.85f && top < expect * 1.1f);
    CHECK(s.cc(e).grounded);
    CHECK(std::fabs(s.pos(e)[1]) < 0.02f);
    // no jump while airborne
    s.w.get<Transform>(e)->position[1] = 3.f;
    s.cc(e).grounded = 0;
    s.run(e, 1.f / 60.f, 0, 0, true);
    CHECK(s.cc(e).velocity[1] < 0);
  }
  // ---- falling onto the ground from a height ----
  {
    Scene s;
    box(s.w, 0, -0.5f, 0, 50, 0.5f, 50);
    Entity e = character(s.w, 0, 10, 0);
    s.run(e, 2.f);
    CHECK(s.cc(e).grounded);
    CHECK(std::fabs(s.pos(e)[1]) < 0.02f);
  }
  // ---- walls stop it and it slides along them ----
  {
    Scene s;
    box(s.w, 0, -0.5f, 0, 50, 0.5f, 50);
    box(s.w, 0, 1.5f, -3.5f, 20, 1.5f, 0.5f);  // wall face at z = -3
    Entity e = character(s.w, 0, 0, 0);
    s.run(e, 2.f, 0, -1);
    CHECK(s.pos(e)[2] > -3.f + 0.34f && s.pos(e)[2] < -3.f + 0.4f);
    CHECK(std::fabs(s.pos(e)[1]) < 0.02f);
    const float x0 = s.pos(e)[0];
    s.run(e, 1.f, 0.7071f, -0.7071f);
    CHECK(s.pos(e)[0] > x0 + 2.f);
    CHECK(s.pos(e)[2] > -3.f + 0.34f);
    // a fast run into a thin wall does not tunnel
    Scene t;
    box(t.w, 0, -0.5f, 0, 50, 0.5f, 50);
    box(t.w, 0, 1.5f, -3.05f, 20, 1.5f, 0.05f);
    Entity f = character(t.w, 0, 0, 0);
    t.cc(f).walk_speed = 40.f;
    t.cc(f).acceleration = 1000.f;
    t.run(f, 1.f, 0, -1);
    CHECK(t.pos(f)[2] > -3.f);
  }
  // ---- steps: climbs a 0.3 m ledge, not a 0.6 m one ----
  {
    Scene s;
    box(s.w, 0, -0.5f, 0, 50, 0.5f, 50);
    box(s.w, 0, 0.15f, -10, 20, 0.15f, 8);  // top at 0.3, from z = -2 to -18
    Entity e = character(s.w, 0, 0, 0);
    s.run(e, 2.f, 0, -1);
    CHECK(s.pos(e)[2] < -4.f);
    CHECK(std::fabs(s.pos(e)[1] - 0.3f) < 0.03f);
    CHECK(s.cc(e).grounded);
    // walks back down off it (ground snap keeps it grounded on the way down)
    s.run(e, 2.f, 0, 1);
    CHECK(s.pos(e)[2] > -1.f);
    CHECK(std::fabs(s.pos(e)[1]) < 0.03f);
    Scene t;
    box(t.w, 0, -0.5f, 0, 50, 0.5f, 50);
    box(t.w, 0, 0.3f, -10, 20, 0.3f, 8);  // top at 0.6
    Entity f = character(t.w, 0, 0, 0);
    t.run(f, 2.f, 0, -1);
    CHECK(t.pos(f)[2] > -2.f);
    CHECK(std::fabs(t.pos(f)[1]) < 0.03f);
  }
  // ---- slopes: walks up 30 degrees, not 70; follows a ramp down without leaving it ----
  {
    const float pi = 3.14159265f;
    for (float deg : {30.f, 70.f}) {
      Scene s;
      box(s.w, 0, -0.5f, 0, 50, 0.5f, 50);
      // ramp rising toward -z: a long thin box rotated about x, its top surface passing through (0,0,-2)
      const float a = deg * pi / 180.f;
      const float half = 6.f;
      // the top surface centre at (0, half*sin a, -2 - half*cos a); the box centre 0.25 below it along the surface normal
      const float nY = std::cos(a);
      Entity r = box(s.w, 0, half * std::sin(a) - 0.25f * nY, -2 - half * std::cos(a) - 0.25f * std::sin(a), 5, 0.25f, half, a);
      (void)r;
      Entity e = character(s.w, 0, 0, 0);
      s.run(e, 2.f, 0, -1);
      if (deg < 45) {
        CHECK(s.pos(e)[1] > 2.f);
        CHECK(s.cc(e).grounded);
        CHECK(s.cc(e).ground_normal[1] < 0.9f && s.cc(e).ground_normal[1] > 0.8f);
        // down again: stays on the ramp (grounded every frame)
        bool always = true;
        for (int i = 0; i < 60; ++i) {
          s.run(e, 1.f / 60.f, 0, 1);
          if (s.pos(e)[2] < -2.5f && !s.cc(e).grounded) always = false;
        }
        CHECK(always);
      } else {
        CHECK(s.pos(e)[1] < 0.5f);
      }
    }
  }
  // ---- terrain heightfield ----
  {
    Scene s;
    terrain::NoiseParams p;
    p.seed = 5; p.frequency = 0.04f; p.amplitude = 3.f; p.offset = 0.f; p.octaves = 3;
    const terrain::Heightfield hf = terrain::make_noise_heightfield(129, 129, 1.f, p);
    Entity t = s.w.create();
    s.w.add<Transform>(t, Transform{});
    Collider c;
    c.shape = uint32_t(ColliderShape::Mesh);
    c.mesh = s.pw.add_heightfield(hf);
    s.w.add<Collider>(t, c);
    Entity e = character(s.w, 20, hf.height_at(20, 20) + 1.f, 20);
    s.run(e, 1.f);
    CHECK(s.cc(e).grounded);
    float worst = 0;
    for (int i = 0; i < 240; ++i) {
      s.run(e, 1.f / 60.f, 0.6f, 0.8f);
      const float* q = s.pos(e);
      worst = std::max(worst, hf.height_at(q[0], q[2]) - q[1]);  // never sinks into the ground
    }
    CHECK(worst < 0.05f);
    CHECK(s.pos(e)[0] > 23.f);
    // the third-person camera is pulled in front of a wall behind the character
    Scene w;
    box(w.w, 0, -0.5f, 0, 50, 0.5f, 50);
    box(w.w, 0, 1.5f, 2.5f, 20, 1.5f, 0.5f);  // wall face at z = 2
    Entity f = character(w.w, 0, 0, 0);
    w.cc(f).yaw = 0; w.cc(f).pitch = 0;  // looking down -z: camera behind at +z
    Transform cam;
    CHECK(character_camera(w.w, w.pw, f, CharacterCamera::ThirdPerson, &cam));
    CHECK(cam.position[2] < 2.f && cam.position[2] > 0.5f);
    CHECK(character_camera(w.w, w.pw, f, CharacterCamera::FirstPerson, &cam));
    CHECK(std::fabs(cam.position[1] - 1.6f) < 1e-4f && std::fabs(cam.position[2]) < 1e-4f);
    // input: forward follows the view yaw
    CharacterController& cc = w.cc(f);
    CharacterInput in;
    in.forward = 1;
    apply_character_input(cc, in);
    CHECK(std::fabs(cc.move[2] + 1.f) < 1e-4f);
  }
  std::printf("character ok\n");
  return 0;
}
