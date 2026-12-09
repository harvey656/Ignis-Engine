// Particle simulation: curves, the .vfx format, and the CPU simulation checked against analytic motion and distribution statistics.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "check.h"
#include "vfx/sim.h"
using namespace ignis;
using namespace ignis::vfx;

static std::shared_ptr<const EffectDef> make(EffectDef d) {
  d.finalize();
  return std::make_shared<EffectDef>(std::move(d));
}
// one emitter, one burst of `n` particles at t=0, straight up at `speed`
static EffectDef ballistic(float speed, uint32_t n = 1) {
  EffectDef d;
  d.duration = 100.f;
  d.loop = false;
  EmitterDef e;
  e.name = "e";
  e.bursts.push_back({0.f, {float(n), float(n)}, 1, 0.f, 1.f});
  e.shape.type = ShapeType::Point;
  e.shape.direction = Direction::Up;
  e.lifetime = {50.f, 50.f};
  e.speed = {speed, speed};
  d.emitters.push_back(e);
  return d;
}
static void run(EffectInstance& in, float total, float dt, const CollisionQuery* q = nullptr) {
  int steps = int(std::lround(total / dt));
  for (int i = 0; i < steps; ++i) in.update(dt, q);
}
static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

static void test_curves() {
  Curve c;
  CHECK(c.eval(0.3f) == 1.f);  // empty = neutral
  c.keys = {{0.f, 0.f}, {0.5f, 2.f}, {1.f, 1.f}};
  CHECK(near(c.eval(0.25f), 1.f, 1e-6f));
  CHECK(near(c.eval(0.75f), 1.5f, 1e-6f));
  CHECK(c.eval(-1.f) == 0.f && c.eval(2.f) == 1.f);
  c.smooth = true;
  CHECK(near(c.eval(0.25f), 1.f, 1e-6f));  // smoothstep(0.5) = 0.5
  CHECK(c.eval(0.1f) < 2.f * 0.1f / 0.5f);  // eased start is slower than linear
  Gradient g;
  float o[4];
  g.eval(0.5f, o);
  CHECK(o[0] == 1.f && o[3] == 1.f);
  g.keys = {{0.f, {1, 0, 0, 1}}, {1.f, {0, 0, 1, 0}}};
  g.eval(0.5f, o);
  CHECK(near(o[0], 0.5f, 1e-6f) && near(o[2], 0.5f, 1e-6f) && near(o[3], 0.5f, 1e-6f));
}

static void test_json() {
  const char* text = R"({
    "format": "ignis-vfx", "version": 1, "duration": 3, "loop": false, "seed": 9,
    "emitters": [
      { "name": "main", "rate": 50, "max_particles": 200,
        "bursts": [ { "time": 0.5, "count": [4, 6], "cycles": 3, "interval": 0.25 } ],
        "shape": { "type": "cone", "radius": 0.2, "angle": 30, "spread": 5 },
        "lifetime": [0.5, 1.5], "speed": [2, 3], "size": 0.1, "rotation": [0, 90], "angular_velocity": 45,
        "color": [1, 0.5, 0, 1], "color_b": [1, 0, 0, 1], "gravity": [0, -9.81, 0], "drag": 0.3,
        "turbulence": { "strength": 1, "frequency": 2, "octaves": 2, "scroll": [0, 1, 0] },
        "attractors": [ { "position": [0, 2, 0], "strength": 3, "radius": 4, "swirl": 1, "kill_radius": 0.1 } ],
        "collision": { "mode": "plane", "normal": [0, 2, 0], "offset": 2, "bounce": 0.6, "friction": 0.1 },
        "size_over_life": [[0, 1], [1, 0]], "spin_over_life": { "keys": [[0, 1], [1, 2]], "smooth": true },
        "color_over_life": [[0, 1, 1, 1, 1], [1, 1, 1, 1, 0]],
        "sub_emitters": [ { "on": "death", "emitter": "puff", "count": [1, 2], "inherit_velocity": 0.5 } ],
        "sounds": [ { "on": "collision", "sound": "tick.sound", "min_speed": 1 } ],
        "render": { "mode": "stretched", "blend": "additive", "texture": "fx/spark.png", "flipbook": { "columns": 4, "rows": 2, "fps": 12 },
                    "soft_distance": 0.3, "lit": true, "stretch": { "speed_scale": 0.1 }, "trail": { "lifetime": 0.7, "max_points": 16 } },
        "light": { "intensity": 4, "range": 2.5, "fraction": 0.25, "color": [1, 0.5, 0.2] } },
      { "name": "puff", "shape": { "type": "mesh", "positions": [0,0,0, 1,0,0, 0,0,1] }, "render": { "mode": "none" } }
    ] })";
  EffectDef d = effect_from_json(json::Value::parse(text));
  CHECK(d.emitters.size() == 2 && d.duration == 3.f && !d.loop && d.seed == 9);
  const EmitterDef& e = d.emitters[0];
  CHECK(e.bursts.size() == 1 && e.bursts[0].cycles == 3 && e.bursts[0].count.lo == 4 && e.bursts[0].count.hi == 6);
  CHECK(e.shape.type == ShapeType::Cone && e.shape.angle == 30.f);
  CHECK(near(e.rotation.hi, 3.14159265f / 2.f, 1e-5f));              // degrees in the file, radians inside
  CHECK(near(e.angular_velocity.lo, 3.14159265f / 4.f, 1e-5f));
  CHECK(e.random_color && e.collision.mode == CollisionMode::Plane);
  CHECK(near(e.collision.normal[1], 1.f, 1e-6f) && near(e.collision.offset, 1.f, 1e-6f));  // the plane was normalised
  CHECK(e.sub_emitters[0].target == 1);
  CHECK(e.event_mask == (kEventDeath | kEventCollision));  // implied by the sub-emitter and the sound hook
  CHECK(e.spin_over_life.smooth && e.render.mode == RenderMode::Stretched && e.render.blend == BlendMode::Additive);
  CHECK(e.render.flipbook_columns == 4 && e.render.trail_max_points == 16 && e.light.fraction == 0.25f);
  // round trip: writing and reading again gives the same document
  const std::string a = effect_to_json(d).dump(), b = effect_to_json(effect_from_json(json::Value::parse(a))).dump();
  CHECK(a == b);
  // errors name the key
  auto fails = [](const char* t, const char* what) {
    try {
      effect_from_json(json::Value::parse(t));
    } catch (const std::exception& ex) {
      if (std::string(ex.what()).find(what) != std::string::npos) return true;
      std::fprintf(stderr, "wrong message: %s (wanted %s)\n", ex.what(), what);
      return false;
    }
    std::fprintf(stderr, "no error for %s\n", t);
    return false;
  };
  CHECK(fails(R"({"emitters":[{"name":"a","ratee":1}]})", "ratee"));
  CHECK(fails(R"({"emitters":[{"name":"a","sub_emitters":[{"emitter":"zzz"}]}]})", "zzz"));
  CHECK(fails(R"({"emitters":[{"name":"a","sub_emitters":[{"emitter":"a"}]}]})", "cycle"));
  CHECK(fails(R"({"emitters":[{"name":"a","lifetime":0}]})", "lifetime"));
  CHECK(fails(R"({"emitters":[{"name":"a","shape":{"type":"torus"}}]})", "shape.type"));
  CHECK(fails(R"({"duration":-1})", "duration"));
  CHECK(fails(R"({"format":"nope"})", "format"));
  CHECK(fails(R"({"emitters":[{"render":{"mode":"mesh"}}]})", "render.mesh"));
  CHECK(fails(R"({"emitters":[{"size_over_life":[[0.5,1],[0.2,1]]}]})", "size_over_life"));
}

static void test_emission_counts() {
  for (float dt : {1.f / 30.f, 1.f / 60.f, 1.f / 144.f, 0.37f}) {
    EffectDef d;
    d.duration = 100.f;
    EmitterDef e;
    e.name = "e";
    e.rate = 100.f;
    e.max_particles = 100000;
    e.lifetime = {100.f, 100.f};
    d.emitters.push_back(e);
    EffectInstance in(make(d), 5);
    run(in, 2.f, dt);
    const uint32_t n = in.spawned(0);
    const float expected = 100.f * in.time();  // whole steps: 2 s rounded to a multiple of dt
    std::printf("rate 100/s for %.3f s at dt=%.4f: %u particles\n", double(in.time()), double(dt), n);
    CHECK(std::fabs(float(n) - expected) <= 1.01f);  // independent of the frame rate
  }
  // bursts: cycles + interval + start_delay, probability 0 never fires
  EffectDef d;
  d.duration = 100.f;
  d.loop = false;
  EmitterDef e;
  e.name = "e";
  e.start_delay = 0.5f;
  e.lifetime = {100.f, 100.f};
  e.bursts.push_back({0.f, {10.f, 10.f}, 3, 1.f, 1.f});   // at 0.5, 1.5, 2.5 s
  e.bursts.push_back({0.2f, {99.f, 99.f}, 1, 0.f, 0.f});
  d.emitters.push_back(e);
  EffectInstance in(make(d), 5);
  run(in, 0.49f, 0.01f);
  CHECK(in.spawned(0) == 0);
  run(in, 0.03f, 0.01f);
  CHECK(in.spawned(0) == 10);
  run(in, 1.f, 0.05f);
  CHECK(in.spawned(0) == 20);
  run(in, 3.f, 0.05f);
  CHECK(in.spawned(0) == 30);
  // looping duration: the burst repeats every loop
  EffectDef l;
  l.duration = 1.f;
  l.loop = true;
  EmitterDef le;
  le.name = "e";
  le.lifetime = {100.f, 100.f};
  le.bursts.push_back({0.f, {5.f, 5.f}, 1, 0.f, 1.f});
  l.emitters.push_back(le);
  EffectInstance li(make(l), 5);
  run(li, 3.5f, 0.016f);
  CHECK(li.spawned(0) == 20 || li.spawned(0) == 15);  // bursts at 0, 1, 2, 3 s (the 3.5 s run just reaches the fourth)
  CHECK(li.spawned(0) == 20);
  // max_particles
  EffectDef m;
  m.duration = 100.f;
  EmitterDef me;
  me.name = "e";
  me.rate = 1000.f;
  me.max_particles = 50;
  me.lifetime = {100.f, 100.f};
  m.emitters.push_back(me);
  EffectInstance mi(make(m), 5);
  run(mi, 1.f, 0.01f);
  CHECK(mi.alive() == 50 && mi.dropped(0) > 800);
}

static void test_ballistic() {
  const float v0 = 10.f, g = -9.81f;
  for (float dt : {1.f / 60.f, 1.f / 7.f, 0.5f}) {
    EffectDef d = ballistic(v0);
    d.emitters[0].gravity[1] = g;
    EffectInstance in(make(d), 3);
    in.update(1e-6f);  // the burst at t = 0 fires in the first step
    const float t0 = in.time();
    run(in, 1.4f, dt);
    const float t = in.time() - t0;
    const Particle& p = in.particles(0)[0];
    const float y = v0 * t + 0.5f * g * t * t, vy = v0 + g * t;
    CHECK(near(p.pos[1], y, 2e-3f) && near(p.vel[1], vy, 2e-3f) && near(p.pos[0], 0.f, 1e-5f));
  }
  // linear drag with and without gravity: closed form
  for (float gy : {0.f, -9.81f}) {
    EffectDef d = ballistic(5.f);
    d.emitters[0].drag = 2.f;
    d.emitters[0].gravity[1] = gy;
    EffectInstance in(make(d), 3);
    in.update(1e-6f);
    const float t0 = in.time();
    run(in, 1.5f, 1.f / 30.f);
    const float t = in.time() - t0, k = 2.f, e = std::exp(-k * t);
    const float vt = gy / k, y = vt * t + (5.f - vt) * (1.f - e) / k, vy = vt + (5.f - vt) * e;
    const Particle& p = in.particles(0)[0];
    CHECK(near(p.pos[1], y, 2e-3f) && near(p.vel[1], vy, 2e-3f));
  }
  // wind: with drag, particles relax towards the air's velocity; without drag or influence they ignore it
  for (int mode = 0; mode < 3; ++mode) {
    EffectDef d = ballistic(0.f);
    d.emitters[0].drag = mode == 1 ? 0.f : 2.f;
    d.emitters[0].wind = mode == 2 ? 0.f : 1.f;
    EffectInstance in(make(d), 3);
    in.wind[0] = 6.f; in.wind[2] = -3.f;
    in.update(1e-6f);
    const float t0 = in.time();
    run(in, 1.5f, 1.f / 30.f);
    const float t = in.time() - t0, e = std::exp(-2.f * t);
    const Particle& p = in.particles(0)[0];
    if (mode == 0) CHECK(near(p.vel[0], 6.f * (1.f - e), 2e-3f) && near(p.vel[2], -3.f * (1.f - e), 2e-3f) && near(p.pos[0], 6.f * (t - (1.f - e) / 2.f), 2e-3f));
    else CHECK(near(p.vel[0], 0.f, 1e-5f) && near(p.vel[2], 0.f, 1e-5f));
  }
  {
    EffectDef d = effect_from_json(json::Value::parse(R"({ "format": "ignis-vfx", "version": 1, "emitters": [ { "drag": 1, "wind": 0.5 } ] })"));
    CHECK(d.emitters[0].wind == 0.5f);
    CHECK(effect_from_json(effect_to_json(d)).emitters[0].wind == 0.5f);
  }
  // speed over life scales the displacement: a constant 0.5 halves the distance
  {
    EffectDef d = ballistic(4.f);
    d.emitters[0].speed_over_life.keys = {{0.f, 0.5f}, {1.f, 0.5f}};
    EffectInstance in(make(d), 3);
    in.update(1e-6f);
    const float t0 = in.time();
    run(in, 2.f, 0.05f);
    CHECK(near(in.particles(0)[0].pos[1], 0.5f * 4.f * (in.time() - t0), 1e-3f));
  }
  // lifetime: particles die at their lifetime exactly, with a death event at the death position
  {
    EffectDef d = ballistic(3.f, 4);
    d.emitters[0].lifetime = {1.f, 1.f};
    d.emitters[0].event_mask = kEventDeath | kEventBirth;
    d.duration = 1.f;
    EffectInstance in(make(d), 3);
    run(in, 0.9f, 0.1f);
    CHECK(in.alive() == 4);
    run(in, 0.2f, 0.1f);
    CHECK(in.alive() == 0 && in.finished());
    int births = 0, deaths = 0;
    for (const Event& e : in.events()) {
      births += e.kind == EventKind::Birth;
      if (e.kind == EventKind::Death) {
        ++deaths;
        CHECK(near(e.pos[1], 3.f * 1.f, 1e-3f));  // v * lifetime
      }
    }
    CHECK(births == 4 && deaths == 4);
  }
}

static float mean_len(const std::vector<Particle>& ps, float cx = 0, float cy = 0, float cz = 0) {
  double s = 0;
  for (const auto& p : ps) s += std::sqrt((p.pos[0] - cx) * (p.pos[0] - cx) + (p.pos[1] - cy) * (p.pos[1] - cy) + (p.pos[2] - cz) * (p.pos[2] - cz));
  return float(s / double(ps.size()));
}

static void test_shapes() {
  const uint32_t N = 20000;
  auto sample = [&](ShapeDef sh, Mat4 m = Mat4{}) {
    EffectDef d = ballistic(0.f, N);
    d.emitters[0].max_particles = N;
    d.emitters[0].shape = sh;
    d.emitters[0].lifetime = {10.f, 10.f};
    auto def = make(d);
    auto in = std::make_unique<EffectInstance>(def, 11, m);
    in->update(1e-6f);
    return in;
  };
  // sphere volume: radius distribution has E[r] = 3/4 R; surface: all on the shell; directions are outward
  {
    ShapeDef s;
    s.type = ShapeType::Sphere;
    s.radius = 2.f;
    auto in = sample(s);
    CHECK(in->alive() == N);
    CHECK(near(mean_len(in->particles(0)), 1.5f, 0.03f));
    for (const auto& p : in->particles(0)) CHECK(std::sqrt(p.pos[0] * p.pos[0] + p.pos[1] * p.pos[1] + p.pos[2] * p.pos[2]) <= 2.0001f);
    s.surface = true;
    auto sf = sample(s);
    for (const auto& p : sf->particles(0)) CHECK(near(std::sqrt(p.pos[0] * p.pos[0] + p.pos[1] * p.pos[1] + p.pos[2] * p.pos[2]), 2.f, 1e-4f));
    // isotropic: the centroid is near the origin
    double cx = 0, cy = 0, cz = 0;
    for (const auto& p : sf->particles(0)) { cx += p.pos[0]; cy += p.pos[1]; cz += p.pos[2]; }
    CHECK(std::fabs(cx / N) < 0.04 && std::fabs(cy / N) < 0.04 && std::fabs(cz / N) < 0.04);
  }
  // box: inside the extents, uniform; placed by the emitter matrix
  {
    ShapeDef s;
    s.type = ShapeType::Box;
    s.size[0] = 4.f; s.size[1] = 2.f; s.size[2] = 6.f;
    Transform t;
    t.position[0] = 10.f;
    t.position[1] = -3.f;
    auto in = sample(s, compose(t));
    double mx = 0, my = 0, mz = 0;
    for (const auto& p : in->particles(0)) {
      CHECK(p.pos[0] >= 8.f - 1e-4f && p.pos[0] <= 12.f + 1e-4f && p.pos[1] >= -4.f - 1e-4f && p.pos[1] <= -2.f + 1e-4f && p.pos[2] >= -3.f - 1e-4f && p.pos[2] <= 3.f + 1e-4f);
      mx += p.pos[0]; my += p.pos[1]; mz += p.pos[2];
    }
    CHECK(std::fabs(mx / N - 10.0) < 0.06 && std::fabs(my / N + 3.0) < 0.04 && std::fabs(mz / N) < 0.09);
    s.surface = true;
    auto sf = sample(s);
    for (const auto& p : sf->particles(0)) {
      const bool on_face = near(std::fabs(p.pos[0]), 2.f, 1e-4f) || near(std::fabs(p.pos[1]), 1.f, 1e-4f) || near(std::fabs(p.pos[2]), 3.f, 1e-4f);
      CHECK(on_face);
    }
  }
  // cone: every particle leaves within the half angle; the edge of the base emits at the full angle
  {
    ShapeDef s;
    s.type = ShapeType::Cone;
    s.radius = 0.5f;
    s.angle = 30.f;
    EffectDef d = ballistic(10.f, N);
    d.emitters[0].max_particles = N;
    d.emitters[0].shape = s;
    d.emitters[0].lifetime = {10.f, 10.f};
    EffectInstance in(make(d), 11);
    in.update(1e-6f);
    float max_angle = 0.f;
    for (const auto& p : in.particles(0)) {
      const float sp = std::sqrt(p.vel[0] * p.vel[0] + p.vel[1] * p.vel[1] + p.vel[2] * p.vel[2]);
      CHECK(near(sp, 10.f, 1e-3f));
      max_angle = std::max(max_angle, std::acos(std::clamp(p.vel[1] / sp, -1.f, 1.f)));
    }
    CHECK(max_angle <= 30.f * 3.14159265f / 180.f + 1e-3f && max_angle > 28.f * 3.14159265f / 180.f);
  }
  // direction spread: a uniform cone of 20 degrees around "up"
  {
    ShapeDef s;
    s.type = ShapeType::Point;
    s.direction = Direction::Up;
    s.spread = 20.f;
    EffectDef d = ballistic(1.f, N);
    d.emitters[0].max_particles = N;
    d.emitters[0].shape = s;
    d.emitters[0].lifetime = {10.f, 10.f};
    EffectInstance in(make(d), 11);
    in.update(1e-6f);
    double mean_cos = 0;
    for (const auto& p : in.particles(0)) {
      const float c = p.vel[1] / std::sqrt(p.vel[0] * p.vel[0] + p.vel[1] * p.vel[1] + p.vel[2] * p.vel[2]);
      CHECK(c >= std::cos(20.f * 3.14159265f / 180.f) - 1e-4f);
      mean_cos += c;
    }
    const double expected = 0.5 * (1.0 + std::cos(20.0 * 3.14159265358979 / 180.0));  // uniform in cos
    CHECK(std::fabs(mean_cos / N - expected) < 0.003);
  }
  // mesh surface: two triangles with areas 1 : 3 receive particles in that ratio, on their planes, with their normals as directions
  {
    ShapeDef s;
    s.type = ShapeType::Mesh;
    s.positions = {0, 0, 0, 1, 0, 0, 0, 0, -1,   0, 5, 0, 3, 5, 0, 0, 5, -2};  // area 0.5 and 3.0 -> 1 : 6 ... recomputed below
    EffectDef d = ballistic(1.f, N);
    d.emitters[0].max_particles = N;
    d.emitters[0].shape = s;
    d.emitters[0].lifetime = {10.f, 10.f};
    EffectInstance in(make(d), 11);
    in.update(1e-6f);
    uint32_t low = 0;
    for (const auto& p : in.particles(0)) {
      if (near(p.pos[1], 0.f, 1e-5f)) {
        ++low;
        CHECK(p.pos[0] >= -1e-5f && p.pos[2] <= 1e-5f && p.pos[0] - p.pos[2] <= 1.0001f);
        CHECK(near(std::fabs(p.vel[1]), 1.f, 1e-4f));  // moves along the triangle's normal
      } else CHECK(near(p.pos[1], 5.f, 1e-5f));
    }
    CHECK(std::fabs(double(low) / N - 0.5 / 3.5) < 0.012);
  }
}

static void test_local_space_and_motion() {
  // a local-space emitter carries its particles; a world-space one leaves them behind
  for (bool local : {true, false}) {
    EffectDef d = ballistic(0.f, 1);
    d.emitters[0].local_space = local;
    d.emitters[0].shape.type = ShapeType::Point;
    EffectInstance in(make(d), 3);
    in.update(1e-6f);
    Transform t;
    t.position[0] = 5.f;
    in.update(0.1f, compose(t));
    const Particle& p = in.particles(0)[0];
    if (local) CHECK(near(p.pos[0], 0.f, 1e-5f));   // stays at its place in the emitter's frame...
    else CHECK(near(p.pos[0], 0.f, 1e-5f));
    CHECK(in.world().m[12] == 5.f);
  }
  // rate over distance: moving the emitter 10 m at 5 per metre gives 50 particles, spread along the path
  {
    EffectDef d;
    d.duration = 100.f;
    EmitterDef e;
    e.name = "e";
    e.rate_over_distance = 5.f;
    e.max_particles = 1000;
    e.lifetime = {100.f, 100.f};
    d.emitters.push_back(e);
    EffectInstance in(make(d), 3);
    float x = 0.f;
    for (int i = 0; i < 100; ++i) {
      x += 0.1f;
      Transform t;
      t.position[0] = x;
      in.update(0.02f, compose(t));
    }
    CHECK(in.spawned(0) >= 49 && in.spawned(0) <= 50);
    float lo = 1e9f, hi = -1e9f;
    for (const auto& p : in.particles(0)) { lo = std::min(lo, p.pos[0]); hi = std::max(hi, p.pos[0]); }
    CHECK(lo < 0.4f && hi > 9.5f);
    // standing still emits nothing
    const uint32_t before = in.spawned(0);
    run(in, 1.f, 0.05f);
    CHECK(in.spawned(0) == before);
  }
  // inherit_velocity: an emitter moving at 4 m/s hands that speed to particles
  {
    EffectDef d = ballistic(0.f, 1);
    d.emitters[0].inherit_velocity = 0.5f;
    d.emitters[0].bursts[0].time = 0.1f;
    EffectInstance in(make(d), 3);
    float x = 0.f;
    for (int i = 0; i < 20; ++i) {
      x += 0.04f;
      Transform t;
      t.position[0] = x;
      in.update(0.01f, compose(t));
    }
    CHECK(in.alive() == 1 && near(in.particles(0)[0].vel[0], 2.f, 1e-3f));
  }
}

static void test_collisions() {
  const float h = 10.f, g = -9.81f;
  struct Floor : CollisionQuery {
    bool raycast(const float o[3], const float d[3], float maxd, uint32_t, CollisionHit* hit) const override {
      if (d[1] >= 0.f || o[1] < 0.f) return false;
      const float t = -o[1] / d[1];
      if (t > maxd) return false;
      hit->distance = t;
      for (int i = 0; i < 3; ++i) hit->point[i] = o[i] + d[i] * t;
      hit->normal[0] = 0.f; hit->normal[1] = 1.f; hit->normal[2] = 0.f;
      return true;
    }
  } floor_q;
  for (int mode = 0; mode < 2; ++mode) {
    EffectDef d = ballistic(0.f);
    EmitterDef& e = d.emitters[0];
    e.shape.type = ShapeType::Point;
    e.gravity[1] = g;
    e.collision.mode = mode ? CollisionMode::World : CollisionMode::Plane;
    e.collision.bounce = 0.5f;
    e.event_mask = kEventCollision;
    Transform t;
    t.position[1] = h;
    EffectInstance in(make(d), 3, compose(t));
    in.update(1e-6f, &floor_q);
    // first impact at sqrt(2h/g) with speed sqrt(2 g h); then it rises to h * bounce^2
    const float t_hit = std::sqrt(2.f * h / -g), v_hit = std::sqrt(2.f * -g * h);
    float max_after = 0.f, first_t = -1.f;
    float tt = 0.f;
    for (int i = 0; i < 400; ++i) {
      in.update(1.f / 120.f, &floor_q);
      tt += 1.f / 120.f;
      if (first_t < 0.f && !in.events().empty()) first_t = tt;
      if (first_t > 0.f && tt < first_t + 1.5f * 0.5f * v_hit / -g * 2.f) max_after = std::max(max_after, in.particles(0)[0].pos[1]);
    }
    CHECK(first_t > 0.f);
    CHECK(near(first_t, t_hit, 0.02f));
    CHECK(near(in.events()[0].speed, v_hit, 0.03f * v_hit));
    CHECK(near(max_after, h * 0.25f, 0.08f * h * 0.25f));
    // it never goes below the floor
    CHECK(in.particles(0)[0].pos[1] >= -1e-3f);
    // and it settles: after many bounces the speed is tiny and it rests on the plane
    for (int i = 0; i < 1200; ++i) in.update(1.f / 120.f, &floor_q);
    CHECK(in.particles(0)[0].pos[1] < 0.02f && std::fabs(in.particles(0)[0].vel[1]) < 0.4f);
    std::printf("collision mode %d: first impact %.3f s (analytic %.3f), %zu collision events\n", mode, double(first_t), double(t_hit), in.events().size());
  }
  // kill on hit + lifetime loss + max_hits
  {
    EffectDef d = ballistic(0.f);
    EmitterDef& e = d.emitters[0];
    e.gravity[1] = g;
    e.collision.mode = CollisionMode::Plane;
    e.collision.kill = true;
    e.event_mask = kEventDeath | kEventCollision;
    Transform t;
    t.position[1] = 1.f;
    EffectInstance in(make(d), 3, compose(t));
    run(in, 1.f, 1.f / 60.f);
    CHECK(in.alive() == 0);
    int col = 0, death = 0;
    for (const auto& ev : in.events()) { col += ev.kind == EventKind::Collision; death += ev.kind == EventKind::Death; }
    CHECK(col == 1 && death == 1);
    EffectDef d2 = ballistic(0.f);
    EmitterDef& e2 = d2.emitters[0];
    e2.gravity[1] = g;
    e2.collision.mode = CollisionMode::Plane;
    e2.collision.bounce = 0.9f;
    e2.collision.max_hits = 3;
    EffectInstance in2(make(d2), 3, compose(t));
    run(in2, 4.f, 1.f / 60.f);
    CHECK(in2.alive() == 0);
  }
}

static void test_forces() {
  // turbulence: a bounded, zero-mean, smooth field
  Turbulence t;
  t.strength = 3.f;
  t.frequency = 0.7f;
  t.octaves = 3;
  double mean[3] = {0, 0, 0};
  float peak = 0.f;
  const int N = 20000;
  for (int i = 0; i < N; ++i) {
    const float p[3] = {float(i % 37) * 0.913f, float((i / 37) % 29) * 0.771f, float(i / 1073) * 1.37f};
    float a[3];
    turbulence_accel(t, p, 0.3f, a);
    for (int k = 0; k < 3; ++k) { mean[k] += a[k]; peak = std::max(peak, std::fabs(a[k])); }
  }
  for (int k = 0; k < 3; ++k) CHECK(std::fabs(mean[k] / N) < 0.15);
  CHECK(peak <= 3.f + 1e-4f && peak > 1.f);
  const float p0[3] = {1.f, 2.f, 3.f}, p1[3] = {1.001f, 2.f, 3.f};
  float a0[3], a1[3];
  turbulence_accel(t, p0, 0.f, a0);
  turbulence_accel(t, p1, 0.f, a1);
  for (int k = 0; k < 3; ++k) CHECK(near(a0[k], a1[k], 0.02f));
  float s0[3];
  Turbulence moving = t;
  moving.scroll[0] = 2.f;
  turbulence_accel(moving, p0, 0.5f, s0);  // scrolling by 1 m along x at t = 0.5
  const float shifted[3] = {2.f, 2.f, 3.f};
  float s1[3];
  turbulence_accel(t, shifted, 0.f, s1);
  for (int k = 0; k < 3; ++k) CHECK(near(s0[k], s1[k], 1e-4f));

  // attractor: a resting particle falls toward it, accelerating by strength at the linear-falloff centre; kill radius removes it
  {
    EffectDef d = ballistic(0.f);
    EmitterDef& e = d.emitters[0];
    e.shape.type = ShapeType::Point;
    Attractor a;
    a.position[0] = 1.f;
    a.strength = 4.f;
    a.radius = 0.f;       // softened inverse square: 1 / (1 + d^2)
    a.kill_radius = 0.2f;
    e.attractors.push_back(a);
    EffectInstance in(make(d), 3);
    in.update(0.01f);
    run(in, 0.5f, 0.01f);
    const Particle& p = in.particles(0)[0];
    CHECK(p.pos[0] > 0.1f && near(p.pos[1], 0.f, 1e-4f) && p.vel[0] > 0.f);
    run(in, 10.f, 0.01f);
    CHECK(in.alive() == 0);  // reached the kill radius
  }
  // swirl: tangential acceleration makes the particle circle
  {
    EffectDef d = ballistic(0.f);
    EmitterDef& e = d.emitters[0];
    e.shape.type = ShapeType::Point;
    Attractor a;
    a.position[0] = 2.f;
    a.swirl = 5.f;
    a.radius = 10.f;
    e.attractors.push_back(a);
    EffectInstance in(make(d), 3);
    in.update(0.01f);
    run(in, 0.3f, 0.01f);
    CHECK(std::fabs(in.particles(0)[0].vel[2]) > 0.1f && near(in.particles(0)[0].vel[1], 0.f, 1e-5f));
  }
}

static void test_subemitters_and_determinism() {
  EffectDef d;
  d.duration = 100.f;
  d.loop = false;
  EmitterDef shell;
  shell.name = "shell";
  shell.bursts.push_back({0.f, {3.f, 3.f}, 1, 0.f, 1.f});
  shell.shape.type = ShapeType::Point;
  shell.shape.direction = Direction::Up;
  shell.speed = {10.f, 10.f};
  shell.lifetime = {1.f, 1.f};
  shell.sub_emitters.push_back({EventKind::Death, "spark", {7.f, 7.f}, 1.f, 0.f, -1});
  EmitterDef spark;
  spark.name = "spark";
  spark.shape.type = ShapeType::Sphere;
  spark.shape.radius = 0.f;
  spark.speed = {2.f, 2.f};
  spark.lifetime = {0.5f, 0.5f};
  spark.sub_emitters.push_back({EventKind::Birth, "glint", {1.f, 1.f}, 1.f, 0.f, -1});
  EmitterDef glint;
  glint.name = "glint";
  glint.lifetime = {0.25f, 0.25f};
  d.emitters = {shell, spark, glint};
  auto def = make(d);
  EffectInstance in(def, 3);
  run(in, 1.05f, 0.01f);
  CHECK(in.spawned(0) == 3 && in.spawned(1) == 21 && in.spawned(2) == 21);  // 3 shells x 7 sparks, each spark births one glint
  // the sparks appeared where the shells died (10 m up) and have flown for 0.05 s at 2 m/s
  for (const auto& p : in.particles(1)) CHECK(near(p.pos[1], 10.f, 0.12f));
  // inherited velocity
  d.emitters[0].sub_emitters[0].inherit_velocity = 0.5f;
  d.emitters[1].sub_emitters.clear();
  EffectInstance iv(make(d), 3);
  run(iv, 1.0f, 0.01f);
  run(iv, 0.02f, 0.01f);
  double vy = 0;
  for (const auto& p : iv.particles(1)) vy += p.vel[1];
  CHECK(near(float(vy / double(iv.alive(1))), 5.f, 0.3f));
  // determinism: same seed => identical state; different seed => different
  EffectDef r = ballistic(3.f, 50);
  r.emitters[0].shape.type = ShapeType::Cone;
  r.emitters[0].speed = {1.f, 5.f};
  r.emitters[0].turbulence.strength = 2.f;
  r.emitters[0].gravity[1] = -3.f;
  auto rd = make(r);
  EffectInstance a(rd, 77), b(rd, 77), c(rd, 78);
  run(a, 1.f, 1.f / 60.f);
  run(b, 1.f, 1.f / 60.f);
  run(c, 1.f, 1.f / 60.f);
  CHECK(a.alive(0) == b.alive(0) && a.alive(0) == 50);
  bool same = true, diff = false;
  for (size_t i = 0; i < a.alive(0); ++i)
    for (int k = 0; k < 3; ++k) {
      same = same && a.particles(0)[i].pos[k] == b.particles(0)[i].pos[k];
      diff = diff || a.particles(0)[i].pos[k] != c.particles(0)[i].pos[k];
    }
  CHECK(same && diff);
  // play() restarts the sequence exactly
  a.play();
  run(a, 1.f, 1.f / 60.f);
  same = true;
  for (size_t i = 0; i < a.alive(0); ++i)
    for (int k = 0; k < 3; ++k) same = same && a.particles(0)[i].pos[k] == b.particles(0)[i].pos[k];
  CHECK(same);
}

static void test_lifecycle() {
  EffectDef d;
  d.duration = 1.f;
  d.loop = false;
  EmitterDef e;
  e.name = "e";
  e.rate = 50.f;
  e.lifetime = {0.5f, 0.5f};
  d.emitters.push_back(e);
  EffectInstance in(make(d), 3);
  run(in, 0.9f, 0.01f);
  CHECK(!in.finished() && in.alive() > 0);
  run(in, 0.3f, 0.01f);   // emission over at 1 s; the last particles live until 1.5 s
  CHECK(!in.finished());
  const uint32_t spawned = in.spawned(0);
  CHECK(spawned >= 49 && spawned <= 50);
  run(in, 0.5f, 0.01f);
  CHECK(in.finished());
  // stop(): no more emission, live particles finish
  EffectDef l = d;
  l.loop = true;
  EffectInstance li(make(l), 3);
  run(li, 0.5f, 0.01f);
  li.stop();
  const uint32_t n = li.spawned(0);
  run(li, 0.7f, 0.01f);
  CHECK(li.spawned(0) == n && li.finished());
  // prewarm: a looping effect starts with particles already flowing
  EffectDef pw = l;
  pw.prewarm = true;
  EffectInstance pi(make(pw), 3);
  CHECK(pi.alive() > 10);
  // a particle never advances twice in a step: spawn timing is smooth (ages are spread over the step)
  EffectDef sm;
  sm.duration = 100.f;
  EmitterDef se;
  se.name = "e";
  se.rate = 600.f;
  se.lifetime = {100.f, 100.f};
  sm.emitters.push_back(se);
  EffectInstance si(make(sm), 3);
  si.update(0.1f);  // 60 particles within one step get ages evenly spread over 0..0.1 s
  float lo = 1e9f, hi = -1e9f;
  for (const auto& p : si.particles(0)) { lo = std::min(lo, p.age); hi = std::max(hi, p.age); }
  CHECK(si.alive() == 60 && lo < 0.005f && hi > 0.09f);
}

int main() {
  test_curves();
  test_json();
  test_emission_counts();
  test_ballistic();
  test_shapes();
  test_local_space_and_motion();
  test_collisions();
  test_forces();
  test_subemitters_and_determinism();
  test_lifecycle();
  std::puts("vfx ok");
  return 0;
}
