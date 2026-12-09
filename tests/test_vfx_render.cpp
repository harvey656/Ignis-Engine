// The particle frame builder: curves / gradient / tint / flipbook evaluation, sorting, ribbon trails, particle lights and mesh particles.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "vfx/vfx_render.h"
using namespace ignis;
using namespace ignis::vfx;

static std::shared_ptr<const EffectDef> make(EffectDef d) {
  d.finalize();
  return std::make_shared<EffectDef>(std::move(d));
}
static EmitterDef burst_emitter(uint32_t n, float speed) {
  EmitterDef e;
  e.name = "e";
  e.bursts.push_back({0.f, {float(n), float(n)}, 1, 0.f, 1.f});
  e.shape.type = ShapeType::Point;
  e.shape.direction = Direction::Up;
  e.lifetime = {2.f, 2.f};
  e.speed = {speed, speed};
  return e;
}
static EffectDef one(EmitterDef e) {
  EffectDef d;
  d.duration = 100.f;
  d.loop = false;
  d.emitters.push_back(std::move(e));
  return d;
}
static bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

static void test_sprites() {
  EmitterDef e = burst_emitter(1, 1.f);
  e.size = {0.2f, 0.2f};
  e.size_over_life.keys = {{0.f, 1.f}, {1.f, 0.f}};
  e.color_over_life.keys = {{0.f, {1.f, 0.5f, 0.25f, 1.f}}, {1.f, {1.f, 0.5f, 0.25f, 0.f}}};
  e.render.flipbook_columns = e.render.flipbook_rows = 2;
  EffectInstance in(make(one(e)), 1);
  in.update(0.01f);
  in.update(0.49f);  // age 0.5 of 2 s: t = 0.25
  in.tint[0] = 0.5f;
  in.tint[3] = 0.8f;
  ParticleFrame f;
  ParticleBuildOptions opt;
  append_particles(in, Mat4{}, opt, &f);
  CHECK(f.instances.size() == 1 && f.batches.size() == 1);
  const ParticleInstance& p = f.instances[0];
  CHECK(near(p.size, 0.2f * 0.75f, 1e-4f));
  CHECK(near(p.color[0], 0.5f, 1e-4f) && near(p.color[1], 0.5f, 1e-4f) && near(p.color[2], 0.25f, 1e-4f));
  CHECK(near(p.color[3], 0.75f * 0.8f, 1e-4f));
  CHECK(near(p.frame, 1.f, 1e-3f));   // 4 frames over the lifetime: 0.25 * 4
  CHECK(near(p.pos[1], 0.5f, 1e-3f)); // 1 m/s for 0.5 s
  CHECK(f.batches[0].columns == 2 && f.batches[0].count == 1 && f.lights.empty() && f.meshes.empty());
}

static void test_sort() {
  EmitterDef e = burst_emitter(40, 0.f);
  e.shape.type = ShapeType::Box;
  e.shape.size[0] = e.shape.size[1] = 0.f;
  e.shape.size[2] = 20.f;
  e.render.sort = true;
  EffectInstance in(make(one(e)), 7);
  in.update(0.05f);
  ParticleFrame f;
  append_particles(in, Mat4{}, ParticleBuildOptions{}, &f);
  CHECK(f.instances.size() == 40);
  bool ordered = true;
  for (size_t i = 1; i < f.instances.size(); ++i) ordered = ordered && f.instances[i - 1].pos[2] <= f.instances[i].pos[2];  // farthest (most negative z) first
  CHECK(ordered);
  // without the flag the simulation order is kept (spawn order is random in z)
  e.render.sort = false;
  EffectInstance in2(make(one(e)), 7);
  in2.update(0.05f);
  ParticleFrame g;
  append_particles(in2, Mat4{}, ParticleBuildOptions{}, &g);
  bool sorted = true;
  for (size_t i = 1; i < g.instances.size(); ++i) sorted = sorted && g.instances[i - 1].pos[2] <= g.instances[i].pos[2];
  CHECK(!sorted);
}

static void test_ribbons() {
  EmitterDef e = burst_emitter(1, 2.f);  // up at 2 m/s
  e.lifetime = {1.f, 1.f};
  e.size = {0.1f, 0.1f};
  e.render.mode = RenderMode::Ribbon;
  e.render.trail_lifetime = 0.5f;
  e.render.trail_width = 2.f;
  e.render.trail_min_distance = 0.01f;
  EffectInstance in(make(one(e)), 1);
  // no store: a ribbon emitter draws nothing
  in.update(1.f / 60.f);
  ParticleFrame none;
  append_particles(in, Mat4{}, ParticleBuildOptions{}, &none);
  CHECK(none.instances.empty() && none.batches.empty());

  TrailStore ts;
  ParticleBuildOptions opt;
  opt.trails = &ts;
  opt.dt = 1.f / 60.f;
  ParticleFrame f;
  size_t seg_at_20 = 0;
  for (int frame = 0; frame < 30; ++frame) {
    in.update(1.f / 60.f);
    f.clear();
    ts.begin_frame(opt.dt);
    append_particles(in, Mat4{}, opt, &f);
    if (frame == 19) seg_at_20 = f.instances.size();
  }
  CHECK(f.batches.size() == 1 && f.batches[0].mode == ParticleMode::Stretched);
  CHECK(f.batches[0].stretch_speed == 1.f && f.batches[0].stretch_length == 0.f);
  CHECK(seg_at_20 > 5 && f.instances.size() >= seg_at_20);
  // the segments chain: together they cover the path travelled during the trail lifetime (0.5 s at 2 m/s = 1 m, up to quantisation to frames)
  float len = 0.f;
  bool taper = true, fade = true;
  for (size_t i = 0; i < f.instances.size(); ++i) {
    const ParticleInstance& s = f.instances[i];
    len += std::sqrt(s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1] + s.vel[2] * s.vel[2]);
    CHECK(s.size > 0.f && s.size <= 0.2f + 1e-5f);
    if (i) {
      taper = taper && s.size >= f.instances[i - 1].size - 1e-6f;   // oldest first: narrower and more transparent towards the tail
      fade = fade && s.color[3] >= f.instances[i - 1].color[3] - 1e-6f;
    }
  }
  CHECK(taper && fade);
  CHECK(near(len, 1.f, 0.1f));
  // after the particle died the trail fades out within its lifetime and the store is emptied
  const uint32_t before = in.alive();
  CHECK(before == 1);
  for (int frame = 0; frame < 120; ++frame) {
    in.update(1.f / 60.f);
    f.clear();
    ts.begin_frame(opt.dt);
    append_particles(in, Mat4{}, opt, &f);
  }
  CHECK(in.alive() == 0 && f.instances.empty() && ts.count() == 0);
}

static void test_lights_and_meshes() {
  EmitterDef e = burst_emitter(10, 1.f);
  e.color_over_life = {};
  e.render.mode = RenderMode::None;  // lights do not need anything drawn
  e.light.intensity = 5.f;
  e.light.range = 3.f;
  e.light.max_lights = 3;
  EffectInstance in(make(one(e)), 3);
  in.update(0.1f);
  ParticleFrame f;
  append_particles(in, Mat4{}, ParticleBuildOptions{}, &f);
  CHECK(f.lights.size() == 3 && f.instances.empty() && f.batches.empty());
  CHECK(near(f.lights[0].radiance[0], 5.f, 1e-4f) && f.lights[0].range == 3.f);  // white particle: colour * intensity
  e.light.color[0] = 1.f;
  e.light.max_lights = 100;
  e.light.fraction = 0.5f;
  EffectInstance in2(make(one(e)), 3);
  in2.update(0.1f);
  ParticleFrame g;
  append_particles(in2, Mat4{}, ParticleBuildOptions{}, &g);
  CHECK(g.lights.size() == 5);                                                   // half of the ten, picked by id
  CHECK(g.lights[0].radiance[1] == 0.f && near(g.lights[0].radiance[0], 5.f, 1e-4f));  // the light's own colour (red)

  EmitterDef m = burst_emitter(4, 1.f);
  m.size = {0.5f, 0.5f};
  m.rotation = {0.5f, 0.5f};
  m.render.mode = RenderMode::Mesh;
  m.render.mesh = "box.gltf";
  EffectInstance in3(make(one(m)), 5);
  in3.update(0.5f);
  ParticleFrame h;
  append_particles(in3, Mat4{}, ParticleBuildOptions{}, &h);   // no mesh callback: skipped
  CHECK(h.meshes.empty());
  int calls = 0;
  ParticleBuildOptions opt;
  opt.mesh = [&](const std::string& path) {
    ++calls;
    CHECK(path == "box.gltf");
    return 7u;
  };
  append_particles(in3, Mat4{}, opt, &h);
  CHECK(calls == 1 && h.meshes.size() == 4 && h.instances.empty());
  for (const ParticleMesh& pm : h.meshes) {
    CHECK(pm.mesh == 7 && pm.material == kNoAsset);
    CHECK(near(pm.model[13], 0.5f, 1e-3f));                           // moved 0.5 m up
    for (int c = 0; c < 3; ++c) {                                     // columns are the rotated axes scaled by the particle size
      const float* col = pm.model + c * 4;
      CHECK(near(std::sqrt(col[0] * col[0] + col[1] * col[1] + col[2] * col[2]), 0.5f, 1e-4f));
    }
    CHECK(pm.model[15] == 1.f && pm.color[3] == 1.f);
  }
}

static void test_gpu_stream() {
  EmitterDef e;
  e.name = "g";
  e.max_particles = 40;
  e.rate = 300.f;
  e.lifetime = {0.2f, 0.4f};
  e.shape.type = ShapeType::Cone;
  e.speed = {1.f, 2.f};
  e.gravity[1] = -9.8f;
  e.size_over_life.keys = {{0.f, 1.f}, {1.f, 0.f}};
  e.color_over_life.keys = {{0.f, {1.f, 0.f, 0.f, 1.f}}, {1.f, {0.f, 0.f, 1.f, 0.f}}};
  EffectDef d = one(e);
  d.simulation = Simulation::Gpu;
  d.loop = true;
  d.duration = 10.f;
  EffectInstance in(make(d), 11);
  CHECK(in.gpu());
  std::vector<float> life, age;  // nominal replay of the stream: a slot must be free when a spawn lands on it
  life.assign(40, 0.f);
  age.assign(40, 0.f);
  std::vector<char> live(40, 0);
  size_t spawns = 0, steps = 0;
  uint32_t max_alive = 0;
  for (int frame = 0; frame < 120; ++frame) {
    in.update(1.f / 60.f);
    max_alive = std::max(max_alive, in.alive());
    GpuStream gs = in.take_gpu_stream();
    CHECK(gs.reset == (frame == 0));
    CHECK(gs.emitters.size() == 1);
    for (const GpuStepRec& st : gs.emitters[0]) {
      ++steps;
      for (size_t k = 0; k < 40; ++k)
        if (live[k]) {
          if (st.dt >= life[k] - age[k]) live[k] = 0;
          else age[k] += st.dt;
        }
      for (const GpuSpawn& sp : st.spawns) {
        CHECK(sp.slot < 40 && !live[sp.slot]);   // never lands on a (nominally) live particle
        live[sp.slot] = 1;
        life[sp.slot] = sp.p.life;
        age[sp.slot] = sp.adv;
        CHECK(sp.p.life >= 0.2f && sp.p.life <= 0.4f && sp.adv >= 0.f && sp.adv < sp.p.life);
        ++spawns;
      }
    }
  }
  CHECK(steps == 120 && spawns > 150 && max_alive <= 40);
  CHECK(in.particles(0).empty());   // nothing is simulated on the CPU

  ParticleFrame f;
  EffectInstance in2(make(d), 11);
  in2.update(1.f / 60.f);
  ParticleBuildOptions opt;
  append_particles(in2, Mat4{}, opt, &f);
  CHECK(f.instances.empty() && f.batches.empty() && f.gpu.size() == 1 && f.gpu[0].reset && f.gpu[0].emitters.size() == 1);
  const GpuEmitterRun& run = f.gpu[0].emitters[0];
  CHECK(run.capacity == 40 && run.steps.size() == 1);
  const float* P = run.data.data();
  CHECK(P[gpu_particles::param::Gravity + 1] == -9.8f);
  uint32_t n;
  std::memcpy(&n, P + gpu_particles::param::SizeCurve, 4);
  CHECK(n == 2 && P[gpu_particles::param::SizeCurve + 2 + 3] == 0.f);
  std::memcpy(&n, P + gpu_particles::param::Gradient, 4);
  CHECK(n == 2 && P[gpu_particles::param::Gradient + 1 + 5 + 3] == 1.f);  // second key's blue
  const float* step = P + run.steps[0].offset;
  CHECK(near(step[0], 1.f / 60.f, 1e-7f));
  // unsupported features are rejected when the effect is finalized
  EmitterDef bad = e;
  bad.render.mode = RenderMode::Ribbon;
  EffectDef bd = one(bad);
  bd.simulation = Simulation::Gpu;
  bool threw = false;
  try { bd.finalize(); } catch (const std::exception& ex) { threw = std::string(ex.what()).find("ribbons") != std::string::npos; }
  CHECK(threw);
}

#ifdef IGNIS_SAMPLE_ASSETS
// The shipped GPU sample must load and be accepted by the GPU simulation's validation.
static void test_gpu_sample() {
  using namespace vfx;
  const EffectDef d = load_effect(std::string(IGNIS_SAMPLE_ASSETS) + "/fx/swarm_gpu.vfx");
  CHECK(d.simulation == Simulation::Gpu && d.emitters.size() == 1 && d.emitters[0].max_particles == 20000);
  const EffectDef leaves = load_effect(std::string(IGNIS_SAMPLE_ASSETS) + "/fx/leaves.vfx");
  CHECK(leaves.emitters.size() == 1 && leaves.emitters[0].wind == 1.f && leaves.emitters[0].drag > 0.f);   // follows the global wind
  // what the editor does when it saves: write, read again, write again: nothing the file holds may be lost
  for (const char* name : {"swarm_gpu.vfx", "campfire.vfx", "leaves.vfx"}) {
    const EffectDef a = load_effect(std::string(IGNIS_SAMPLE_ASSETS) + "/fx/" + name);
    const std::string once = effect_to_json(a).dump(2);
    const EffectDef b = effect_from_json(json::Value::parse(once));
    CHECK(effect_to_json(b).dump(2) == once && b.emitters.size() == a.emitters.size());
  }
}
#endif

int main() {
#ifdef IGNIS_SAMPLE_ASSETS
  test_gpu_sample();
#endif
  test_gpu_stream();
  test_sprites();
  test_sort();
  test_ribbons();
  test_lights_and_meshes();
  std::puts("vfx render ok");
  return 0;
}
