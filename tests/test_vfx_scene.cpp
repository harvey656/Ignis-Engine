// Particle effects in the ECS: the ParticleEmitter component (scene defaults, flags), the library, the system (restart / stop / burst, one-shots,
// events) and world collisions through the real PhysicsWorld.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "vfx/vfx_scene.h"
using namespace ignis;
using namespace ignis::vfx;

static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

static EffectDef fountain() {
  EffectDef d;
  d.duration = 2.f;
  d.loop = true;
  EmitterDef e;
  e.name = "drops";
  e.rate = 100.f;
  e.max_particles = 500;
  e.shape.type = ShapeType::Point;
  e.shape.direction = Direction::Up;
  e.speed = {6.f, 6.f};
  e.lifetime = {1.f, 1.f};
  e.gravity[1] = -9.81f;
  e.event_mask = kEventDeath;
  d.emitters.push_back(e);
  return d;
}

int main() {
  World w;
  SceneSchema schema;
  register_core_components(w, schema);
  register_vfx_components(w, schema);
  VfxLibrary lib;
  lib.add("fountain", fountain());
  VfxSystem sys(w, lib);

  // ---- scene file: omitted fields load as the component's defaults ----
  {
    auto ents = scene_from_string(w, schema, R"({ "format": "ignis-scene", "version": 1, "entities": [ { "components": { "Transform": { "position": [1, 2, 3] },
        "ParticleEmitter": { "effect": "fountain", "rate_scale": 2 } } } ] })");
    CHECK(ents.size() == 1);
    const ParticleEmitter* c = w.get<ParticleEmitter>(ents[0]);
    CHECK(c && std::string(c->effect) == "fountain" && c->rate_scale == 2.f);
    CHECK(c->time_scale == 1.f && c->tint[0] == 1.f && c->tint[3] == 1.f && c->paused == 0);  // defaults, not zeros
    // round trip through the scene writer
    const std::string text = scene_to_json(w, schema).dump();
    CHECK(text.find("ParticleEmitter") != std::string::npos && text.find("rate_scale") != std::string::npos);
    w.destroy(ents[0]);
  }

  Transform t;
  t.position[1] = 1.f;
  ParticleEmitter pe;
  std::snprintf(pe.effect, sizeof pe.effect, "fountain");
  Entity e = w.create(t, pe);
  auto step = [&](int n, float dt = 1.f / 60.f) {
    for (int i = 0; i < n; ++i) {
      propagate_transforms(w);
      sys.update(dt);
    }
  };
  step(1);
  EffectInstance* in = sys.instance_of(e);
  CHECK(in && w.get<ParticleEmitter>(e)->playing == 1);
  step(60);
  CHECK(near(float(w.get<ParticleEmitter>(e)->alive), 100.f, 3.f));  // 100 / s with a 1 s lifetime
  CHECK(sys.particle_count() == w.get<ParticleEmitter>(e)->alive);
  // particles start at the entity's position (world space)
  for (const auto& p : in->particles(0)) CHECK(p.pos[1] > 0.99f);

  // rate_scale / paused / time_scale
  w.get<ParticleEmitter>(e)->rate_scale = 0.f;
  step(70);
  CHECK(w.get<ParticleEmitter>(e)->alive == 0 && w.get<ParticleEmitter>(e)->playing == 1);  // looping effects keep "playing"
  w.get<ParticleEmitter>(e)->rate_scale = 1.f;
  w.get<ParticleEmitter>(e)->paused = 1;
  step(30);
  CHECK(w.get<ParticleEmitter>(e)->alive == 0);
  w.get<ParticleEmitter>(e)->paused = 0;
  w.get<ParticleEmitter>(e)->time_scale = 0.5f;
  step(60);
  CHECK(near(float(w.get<ParticleEmitter>(e)->alive), 50.f * 0.5f + 25.f, 30.f) || w.get<ParticleEmitter>(e)->alive > 10);
  w.get<ParticleEmitter>(e)->time_scale = 1.f;

  // burst flag: N particles now (from a named emitter), flag cleared
  w.get<ParticleEmitter>(e)->rate_scale = 0.f;
  step(80);
  CHECK(w.get<ParticleEmitter>(e)->alive == 0);
  w.get<ParticleEmitter>(e)->burst = 25;
  std::snprintf(w.get<ParticleEmitter>(e)->burst_emitter, 24, "drops");
  step(1);
  CHECK(w.get<ParticleEmitter>(e)->burst == 0 && w.get<ParticleEmitter>(e)->alive == 25);
  w.get<ParticleEmitter>(e)->burst = 5;  // no emitter name: every emitter
  w.get<ParticleEmitter>(e)->burst_emitter[0] = 0;
  step(1);
  CHECK(w.get<ParticleEmitter>(e)->alive == 30);

  // events reach the callback (deaths after one second), then the lists are empty
  int deaths = 0;
  sys.on_event = [&](const VfxSystem::Item& it, const Event& ev) {
    CHECK(it.entity == e && it.comp);
    deaths += ev.kind == EventKind::Death;
  };
  step(70);
  CHECK(deaths == 30 && w.get<ParticleEmitter>(e)->alive == 0);
  sys.on_event = nullptr;

  // stop flag: emission ends; play flag restarts (clears the particles)
  w.get<ParticleEmitter>(e)->rate_scale = 1.f;
  step(30);
  CHECK(w.get<ParticleEmitter>(e)->alive > 20);
  w.get<ParticleEmitter>(e)->stop = 1;
  step(100);
  CHECK(w.get<ParticleEmitter>(e)->alive == 0 && w.get<ParticleEmitter>(e)->playing == 0 && w.get<ParticleEmitter>(e)->stop == 0);
  w.get<ParticleEmitter>(e)->play = 1;
  step(1);
  CHECK(w.get<ParticleEmitter>(e)->playing == 1 && w.get<ParticleEmitter>(e)->play == 0 && w.get<ParticleEmitter>(e)->alive > 0);

  // switching the effect, an unknown effect, and removing the entity
  std::snprintf(w.get<ParticleEmitter>(e)->effect, 128, "no/such.vfx");
  step(1);
  CHECK(sys.instance_of(e) == nullptr && !sys.last_error().empty());
  std::snprintf(w.get<ParticleEmitter>(e)->effect, 128, "fountain");
  step(2);
  CHECK(sys.instance_of(e) != nullptr);
  w.destroy(e);
  step(1);
  CHECK(sys.instance_count() == 0);

  // no_autoplay waits for `play`
  {
    ParticleEmitter q = pe;
    q.no_autoplay = 1;
    Entity e2 = w.create(Transform{}, q);
    step(30);
    CHECK(w.get<ParticleEmitter>(e2)->alive == 0 && w.get<ParticleEmitter>(e2)->playing == 0);
    w.get<ParticleEmitter>(e2)->play = 1;
    step(30);
    CHECK(w.get<ParticleEmitter>(e2)->alive > 20);
    w.destroy(e2);
    step(1);
  }

  // ---- spawned (fire-and-forget) effects ----
  {
    EffectDef d = fountain();
    d.loop = false;
    d.duration = 0.5f;
    lib.add("puff", d);
    Transform pt;
    pt.position[0] = 4.f;
    EffectHandle h = sys.spawn("puff", compose(pt));
    CHECK(h != 0 && sys.alive(h));
    step(30);
    CHECK(sys.particle_count() > 20);
    step(100);
    CHECK(!sys.alive(h) && sys.instance_count() == 0);   // removed once finished
    CHECK(sys.spawn("missing.vfx", Mat4{}) == 0 && !sys.last_error().empty());
    EffectHandle h2 = sys.spawn("fountain", compose(pt));
    sys.burst(h2, "drops", 12);
    sys.stop(h2);
    step(1);
    CHECK(sys.particle_count() >= 12);
    step(80);
    CHECK(!sys.alive(h2));
    // moving a spawned effect gives its particles the emitter's velocity
    EffectDef mv = fountain();
    mv.emitters[0].inherit_velocity = 1.f;
    mv.emitters[0].speed = {0.f, 0.f};
    mv.emitters[0].gravity[1] = 0.f;
    lib.add("mover", mv);
    EffectHandle h3 = sys.spawn("mover", Mat4{});
    for (int i = 0; i < 10; ++i) {
      Transform mt;
      mt.position[0] = float(i + 1) * 0.1f;  // 6 m/s at 60 Hz
      sys.move(h3, compose(mt));
      sys.update(1.f / 60.f);
    }
    float vx = 0.f;
    int n = 0;
    sys.each([&](const VfxSystem::Item& it) {
      if (it.handle != h3) return;
      for (const auto& p : it.instance->particles(0)) { vx += p.vel[0]; ++n; }
    });
    std::printf("mover: n=%d mean vx=%f\n", n, n ? double(vx / float(n)) : 0.0);
    CHECK(n > 0 && near(vx / float(n), 6.f, 0.2f));
    sys.clear();
    CHECK(sys.instance_count() == 0);
  }

  // ---- world collisions through PhysicsWorld ----
  {
    World w2;
    SceneSchema s2;
    register_core_components(w2, s2);
    register_vfx_components(w2, s2);
    PhysicsWorld ph;
    Transform ft;
    ft.position[1] = -0.5f;
    Collider floor;
    floor.size[0] = 20.f; floor.size[1] = 0.5f; floor.size[2] = 20.f;
    w2.create(ft, floor);   // a static box whose top face is at y = 0
    EffectDef d;
    d.duration = 10.f;
    d.loop = false;
    EmitterDef em;
    em.name = "rain";
    em.bursts.push_back({0.f, {20.f, 20.f}, 1, 0.f, 1.f});
    em.shape.type = ShapeType::Box;
    em.shape.size[0] = 4.f; em.shape.size[1] = 0.f; em.shape.size[2] = 4.f;
    em.speed = {0.f, 0.f};
    em.lifetime = {5.f, 5.f};
    em.gravity[1] = -9.81f;
    em.collision.mode = CollisionMode::World;
    em.collision.bounce = 0.f;
    em.collision.radius = 0.05f;
    em.event_mask = kEventCollision;
    d.emitters.push_back(em);
    VfxLibrary lib2;
    lib2.add("rain", d);
    VfxSystem s(w2, lib2, &ph);
    Transform et;
    et.position[1] = 3.f;
    ParticleEmitter p2;
    std::snprintf(p2.effect, sizeof p2.effect, "rain");
    Entity src = w2.create(et, p2);
    int hits = 0;
    s.on_event = [&](const VfxSystem::Item&, const Event& ev) {
      if (ev.kind == EventKind::Collision) {
        ++hits;
        CHECK(near(ev.pos[1], 0.05f, 0.02f));              // the particle's centre is one radius above the collider's face
        CHECK(near(ev.speed, std::sqrt(2.f * 9.81f * 2.95f), 0.5f));
      }
    };
    for (int i = 0; i < 180; ++i) {
      ph.step(w2, 1.f / 60.f);
      propagate_transforms(w2);
      s.update(1.f / 60.f);
    }
    CHECK(hits == 20);
    EffectInstance* in2 = s.instance_of(src);
    CHECK(in2 && in2->alive() == 20);
    for (const auto& p : in2->particles(0)) CHECK(p.pos[1] >= 0.049f && p.pos[1] < 0.06f);  // resting on the floor (bounce 0)
    // the same without the physics world: particles fall through
    s.collide_world = false;
    s.clear();
    w2.get<ParticleEmitter>(src)->play = 1;
    for (int i = 0; i < 180; ++i) {
      propagate_transforms(w2);
      s.update(1.f / 60.f);
    }
    float lowest = 0.f;
    for (const auto& p : s.instance_of(src)->particles(0)) lowest = std::min(lowest, p.pos[1]);
    CHECK(lowest < -1.f);
  }
  {  // sound hooks: death events -> play(), rate-limited per hook, per-tick cap, probability
    auto run = [&](float interval, float probability, uint32_t cap, std::vector<std::string>* names) {
      World w2;
      SceneSchema sc2;
      register_core_components(w2, sc2);
      register_vfx_components(w2, sc2);
      VfxLibrary l2;
      EffectDef d = fountain();
      SoundHook h;
      h.on = EventKind::Death;
      h.sound = "audio/pop.sound";
      h.min_interval = interval;
      h.probability = probability;
      d.emitters[0].sounds.push_back(h);
      l2.add("f", d);
      VfxSystem s2(w2, l2);
      SoundHooks hooks;
      hooks.max_per_tick = cap;
      hooks.play = [&](const std::string& name, const float pos[3], float) {
        CHECK(std::isfinite(pos[0]) && std::isfinite(pos[1]));
        if (names) names->push_back(name);
      };
      s2.on_event = [&](const VfxSystem::Item& i, const Event& e) { hooks.handle(i, e); };
      Mat4 m{};
      s2.spawn("f", m, 3);
      for (int i = 0; i < 180; ++i) { hooks.tick(1.f / 60.f); s2.update(1.f / 60.f); }
      return hooks.played();
    };
    std::vector<std::string> names;
    const uint32_t limited = run(0.25f, 1.f, 8, &names);
    CHECK(limited >= 6 && limited <= 14);  // ~2 s of deaths, one sound per 0.25 s
    CHECK(!names.empty() && names[0] == "audio/pop.sound");
    const uint32_t capped = run(0.f, 1.f, 2, nullptr);
    CHECK(capped > limited && capped <= 2 * 180);  // no interval: bounded by the per-tick cap
    const uint32_t half = run(0.f, 0.5f, 100, nullptr), all = run(0.f, 1.f, 100, nullptr);
    CHECK(all > 150 && half > all * 35 / 100 && half < all * 65 / 100);
  }
  std::puts("vfx_scene ok");
  return 0;
}
