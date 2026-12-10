// Script ABI additions: entity lookup by name, screen rays, angular velocity, and the pointer in the script context.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "script/script_host.h"
#include "script/script_runtime.h"
using namespace ignis;

static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }
static Name named(const char* s) { Name n; std::snprintf(n.text, sizeof n.text, "%s", s); return n; }

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, physics_set_angular_velocity) + sizeof(void*));

  // ---- names ----
  const Entity a = world.create(Transform{}, named("enemy_1"));
  const Entity b = world.create(Transform{}, named("enemy_2"));
  const Entity c = world.create(Transform{}, named("player"));
  const Entity unnamed = world.create(Transform{});
  IgnisEntity found{};
  CHECK(host.find_entity(host.user, "player", &found) == IGNIS_OK && found.index == c.index && found.generation == c.generation);
  CHECK(host.find_entity(host.user, "enemy", &found) != IGNIS_OK);          // exact match only
  CHECK(host.find_entity(host.user, "nobody", &found) != IGNIS_OK && host.find_entity(host.user, nullptr, &found) != IGNIS_OK);
  IgnisEntity list[8];
  CHECK(host.find_entities(host.user, "enemy_", list, 8) == 2 && list[0].index == a.index && list[1].index == b.index);
  CHECK(host.find_entities(host.user, "enemy_", list, 1) == 1);               // capped
  CHECK(host.find_entities(host.user, "", list, 8) == 3 && host.find_entities(host.user, nullptr, list, 8) == 3);
  char buf[16];
  CHECK(host.entity_name(host.user, {b.index, b.generation}, buf, sizeof buf) == 7 && !std::strcmp(buf, "enemy_2"));
  CHECK(host.entity_name(host.user, {b.index, b.generation}, buf, 4) == 7 && !std::strcmp(buf, "ene"));   // truncated, still terminated
  CHECK(host.entity_name(host.user, {unnamed.index, unnamed.generation}, buf, sizeof buf) == 0 && buf[0] == 0);
  world.destroy(a);
  CHECK(host.entity_name(host.user, {a.index, a.generation}, buf, sizeof buf) == 0);   // dead entity
  CHECK(host.find_entities(host.user, "enemy_", list, 8) == 1);

  // ---- screen rays ----
  Transform ct;
  ct.position[0] = 1.f; ct.position[1] = 2.f; ct.position[2] = 3.f;
  Camera cam;
  cam.fov_y = 1.5707964f;   // 90 degrees: tan(45) = 1
  const Entity ce = world.create(ct, cam);
  ignis_propagate_transforms(cworld);
  float o[3], d[3];
  CHECK(host.screen_ray(host.user, {ce.index, ce.generation}, 400.f, 300.f, 800, 600, o, d) == IGNIS_OK);
  CHECK(near(o[0], 1.f) && near(o[1], 2.f) && near(o[2], 3.f) && near(d[0], 0.f) && near(d[1], 0.f) && near(d[2], -1.f));     // the centre looks straight ahead
  CHECK(host.screen_ray(host.user, {ce.index, ce.generation}, 800.f, 0.f, 800, 600, o, d) == IGNIS_OK);                         // top-right corner
  const float asp = 800.f / 600.f, l = std::sqrt(asp * asp + 2.f);   // (aspect * tan, tan, -1) with tan 1
  CHECK(near(d[0], asp / l) && near(d[1], 1.f / l) && near(d[2], -1.f / l));
  CHECK(host.screen_ray(host.user, {ce.index, ce.generation}, 0.f, 600.f, 800, 600, o, d) == IGNIS_OK && d[0] < 0.f && d[1] < 0.f);
  CHECK(host.screen_ray(host.user, {ce.index, ce.generation}, 1.f, 1.f, 0, 600, o, d) != IGNIS_OK);                             // empty viewport
  CHECK(host.screen_ray(host.user, {c.index, c.generation}, 1.f, 1.f, 800, 600, o, d) != IGNIS_OK);                             // not a camera
  // a rotated camera: yaw 90 degrees to the left looks along -X
  Transform rt;
  rt.rotation[1] = std::sin(0.7853982f); rt.rotation[3] = std::cos(0.7853982f);
  Camera cam2;
  const Entity ce2 = world.create(rt, cam2);
  ignis_propagate_transforms(cworld);
  CHECK(host.screen_ray(host.user, {ce2.index, ce2.generation}, 400.f, 300.f, 800, 600, o, d) == IGNIS_OK && near(d[0], -1.f, 1e-3f) && near(d[2], 0.f, 1e-3f));
  // orthographic: parallel rays, origin spread over the view
  Camera oc;
  oc.projection = uint32_t(Projection::Orthographic);
  oc.ortho_height = 10.f;
  const Entity ce3 = world.create(Transform{}, oc);
  ignis_propagate_transforms(cworld);
  CHECK(host.screen_ray(host.user, {ce3.index, ce3.generation}, 800.f, 0.f, 800, 600, o, d) == IGNIS_OK);
  CHECK(near(d[2], -1.f) && near(o[0], 5.f * 800.f / 600.f) && near(o[1], 5.f));

  // ---- angular velocity ----
  const Entity body = world.create(Transform{});
  const float w[3] = {1.f, 2.f, 3.f};
  float out[3];
  CHECK(host.physics_set_angular_velocity(host.user, {body.index, body.generation}, w) != IGNIS_OK);   // no body yet
  IgnisBodyDesc bd{};
  bd.type = IGNIS_BODY_DYNAMIC; bd.shape = IGNIS_SHAPE_SPHERE; bd.mass = 1.f; bd.size[0] = 0.5f;
  CHECK(host.physics_add_body(host.user, {body.index, body.generation}, &bd) == IGNIS_OK);
  CHECK(host.physics_set_angular_velocity(host.user, {body.index, body.generation}, w) == IGNIS_OK);
  CHECK(host.physics_angular_velocity(host.user, {body.index, body.generation}, out) == IGNIS_OK && near(out[0], 1.f) && near(out[1], 2.f) && near(out[2], 3.f));

  // ---- the pointer in the context ----
  {
    ScriptRuntime rt2(cworld, host);
    IgnisPointer p{};
    p.x = 10.f; p.y = 20.f; p.buttons = IGNIS_BUTTON_LEFT; p.viewport_w = 640; p.viewport_h = 480; p.inside = 1; p.wheel = 2.f;
    rt2.update(0.016f, IgnisInput{}, &p);
    const IgnisPointer& q = rt2.context().pointer;
    CHECK(rt2.context().size >= offsetof(IgnisScriptContext, pointer) + sizeof(IgnisPointer));
    CHECK(q.x == 10.f && q.y == 20.f && q.wheel == 2.f && q.viewport_w == 640 && q.inside == 1 && q.pressed == IGNIS_BUTTON_LEFT && q.released == 0);
    rt2.update(0.016f, IgnisInput{}, &p);                       // still held: no new press
    CHECK(rt2.context().pointer.pressed == 0 && rt2.context().pointer.buttons == IGNIS_BUTTON_LEFT);
    p.buttons = IGNIS_BUTTON_RIGHT;
    rt2.update(0.016f, IgnisInput{}, &p);
    CHECK(rt2.context().pointer.pressed == IGNIS_BUTTON_RIGHT && rt2.context().pointer.released == IGNIS_BUTTON_LEFT);
    rt2.update(0.016f, IgnisInput{});                           // no pointer given: all zero, the held button is released
    CHECK(rt2.context().pointer.buttons == 0 && rt2.context().pointer.released == IGNIS_BUTTON_RIGHT && rt2.context().pointer.inside == 0);
  }
  ignis_world_destroy(cworld);
  std::printf("script queries: ok\n");
  return 0;
}
