// GPU particle simulation checked against the CPU reference (vfx/sim.cpp). Shared by the Vulkan and the D3D12 test.
//
// Each case runs one effect twice with the same seed and the same sequence of time steps: once as a normal CPU effect, once as a GPU effect (the CPU spawns,
// the compute kernels integrate). The GPU's particle records are read back and compared with the CPU's, particle by particle (matched by id). The kernels
// are a line-by-line port, so the results agree up to float rounding (different libm / fused operations): positions to a millimetre-ish tolerance, with a few
// ids allowed to differ at the exact frame a particle dies. A second check renders both versions with additive blending (order independent) and compares the
// images, which covers the instance-building kernel (curves, gradient, tint, flipbook) and the draw from the GPU-written vertex buffer.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <vector>

#include "check.h"
#include "particle_checks.h"
#include "vfx/sim.h"
#include "vfx/vfx_render.h"

namespace ignis {

// `render(frame, key_for_readback)` draws a frame with the given particles; `state(key, emitter, words)` returns the emitter's GPU state (after the frames
// were submitted).
struct GpuParticleHarness {
  std::function<std::vector<uint8_t>(const ParticleFrame&)> render;
  std::function<bool(uint64_t key, uint32_t emitter, std::vector<float>* words)> state;
  uint32_t w = 480, h = 270;
};

inline vfx::EmitterDef gpu_base_emitter() {
  using namespace vfx;
  EmitterDef e;
  e.name = "e";
  e.max_particles = 4000;
  e.rate = 400.f;
  e.shape.type = ShapeType::Cone;
  e.shape.radius = 0.1f;
  e.shape.angle = 30.f;
  e.lifetime = {0.8f, 1.6f};
  e.speed = {2.f, 4.f};
  e.size = {0.04f, 0.08f};
  e.rotation = {0.f, 6.28f};
  e.angular_velocity = {-3.f, 3.f};
  e.random_color = true;
  e.color[0] = 1.f; e.color[1] = 0.8f; e.color[2] = 0.2f; e.color[3] = 1.f;
  e.color_b[0] = 0.2f; e.color_b[1] = 0.6f; e.color_b[2] = 1.f; e.color_b[3] = 1.f;
  e.render.blend = BlendMode::Additive;
  return e;
}

struct GpuCase {
  const char* name;
  vfx::EmitterDef emitter;
  bool moving = false;    // the emitter moves (local_space cases)
};

inline vfx::EffectDef gpu_effect(const vfx::EmitterDef& e, bool gpu) {
  vfx::EffectDef d;
  d.loop = true;
  d.duration = 20.f;
  d.seed = 5;
  d.simulation = gpu ? vfx::Simulation::Gpu : vfx::Simulation::Cpu;
  d.emitters.push_back(e);
  d.finalize();
  return d;
}

inline void check_gpu_particles([[maybe_unused]] ParticleTestScene& scene, const GpuParticleHarness& H) {
  using namespace vfx;
  std::vector<GpuCase> cases;
  {
    GpuCase c{"gravity + drag + curves"};
    c.emitter = gpu_base_emitter();
    c.emitter.gravity[1] = -6.f;
    c.emitter.drag = 0.6f;
    c.emitter.speed_over_life.keys = {{0.f, 1.f}, {0.6f, 0.5f}, {1.f, 1.2f}};
    c.emitter.spin_over_life.keys = {{0.f, 1.f}, {1.f, 3.f}};
    c.emitter.spin_over_life.smooth = true;
    c.emitter.size_over_life.keys = {{0.f, 0.5f}, {0.3f, 1.f}, {1.f, 0.f}};
    c.emitter.color_over_life.keys = {{0.f, {1.f, 1.f, 1.f, 0.f}}, {0.2f, {1.f, 1.f, 1.f, 1.f}}, {1.f, {1.f, 0.4f, 0.4f, 0.f}}};
    cases.push_back(c);
  }
  {
    GpuCase c{"turbulence + attractors"};
    c.emitter = gpu_base_emitter();
    c.emitter.gravity[1] = 0.5f;
    c.emitter.turbulence.strength = 3.f;
    c.emitter.turbulence.frequency = 1.3f;
    c.emitter.turbulence.octaves = 3;
    c.emitter.turbulence.scroll[1] = 0.7f;
    Attractor a;
    a.position[1] = 1.5f;
    a.strength = 6.f;
    a.radius = 4.f;
    a.swirl = 3.f;
    c.emitter.attractors.push_back(a);
    cases.push_back(c);
  }
  {
    GpuCase c{"plane collision"};
    c.emitter = gpu_base_emitter();
    c.emitter.gravity[1] = -9.8f;
    c.emitter.shape.angle = 50.f;
    c.emitter.collision.mode = CollisionMode::Plane;
    c.emitter.collision.offset = -1.f;
    c.emitter.collision.bounce = 0.5f;
    c.emitter.collision.friction = 0.2f;
    c.emitter.collision.lifetime_loss = 0.1f;
    c.emitter.collision.radius = 0.02f;
    c.emitter.collision.max_hits = 4;
    cases.push_back(c);
  }
  {
    GpuCase c{"local space, moving emitter, flipbook"};
    c.emitter = gpu_base_emitter();
    c.emitter.local_space = true;
    c.emitter.gravity[1] = 1.f;
    c.emitter.render.flipbook_columns = c.emitter.render.flipbook_rows = 2;
    c.moving = true;
    cases.push_back(c);
  }

  for (const GpuCase& c : cases) {
    const Mat4 view = Mat4{};
    EffectInstance cpu(std::make_shared<EffectDef>(gpu_effect(c.emitter, false)), 77);
    EffectInstance gpu(std::make_shared<EffectDef>(gpu_effect(c.emitter, true)), 77);
    ParticleBuildOptions opt;
    std::vector<uint8_t> gpu_px;
    const int frames = 100;
    for (int f = 0; f < frames; ++f) {
      const float dt = f % 17 == 5 ? 0.05f : 1.f / 60.f;  // an occasional long step exercises the sub-stepping
      Mat4 m;
      if (c.moving) m.m[12] = 0.4f * std::sin(0.05f * float(f)), m.m[13] = 0.1f * float(f) * 0.01f;
      cpu.update(dt, m);
      gpu.update(dt, m);
      ParticleFrame pf;
      append_particles(gpu, view, opt, &pf);
      CHECK(pf.gpu.size() == 1);
      gpu_px = H.render(pf);
    }
    CHECK(cpu.alive() > 100 && gpu.alive() > 100);
    std::vector<float> words;
    CHECK(H.state(uint64_t(reinterpret_cast<uintptr_t>(&gpu)), 0, &words));
    const uint32_t cap = uint32_t(words.size() / gpu_particles::kStateWords);
    std::map<uint32_t, const float*> by_id;
    size_t gpu_alive = 0;
    for (uint32_t s = 0; s < cap; ++s) {
      const float* p = &words[size_t(s) * gpu_particles::kStateWords];
      if (!(p[3] < p[7])) continue;  // age >= life: free
      uint32_t id;
      std::memcpy(&id, p + 15, 4);
      by_id[id] = p;
      ++gpu_alive;
    }
    size_t matched = 0, close = 0, only_cpu = 0;
    double max_err = 0.0;
    for (const Particle& q : cpu.particles(0)) {
      auto it = by_id.find(q.id);
      if (it == by_id.end()) { ++only_cpu; continue; }
      ++matched;
      const float* g = it->second;
      double err = 0.0;
      for (int k = 0; k < 3; ++k) err = std::max(err, double(std::fabs(g[k] - q.pos[k])));
      for (int k = 0; k < 3; ++k) err = std::max(err, 0.05 * double(std::fabs(g[4 + k] - q.vel[k])));
      err = std::max(err, double(std::fabs(g[3] - q.age)));
      max_err = std::max(max_err, err);
      if (err < 2e-3) ++close;
    }
    std::printf("gpu particles, %s: cpu %zu alive, gpu %zu alive, %zu matched by id (%zu cpu-only), %zu within 2 mm / 2 ms (worst %.4f)\n", c.name,
                cpu.particles(0).size(), gpu_alive, matched, only_cpu, close, max_err);
    CHECK(matched > 100);
    CHECK(only_cpu <= cpu.particles(0).size() / 50 + 2);                   // a handful may sit at the exact moment of death
    const size_t gpu_only = gpu_alive > matched ? gpu_alive - matched : 0;
    CHECK(gpu_only <= gpu_alive / 50 + 2);
    CHECK(close >= matched * 97 / 100);                                      // chaotic bounces may diverge for a few; the rest agree
  }

  // ---- the same effect, drawn from the CPU's instances and from the GPU-built instance buffer ----
  {
    vfx::EmitterDef e = gpu_base_emitter();
    e.gravity[1] = -3.f;
    e.drag = 0.3f;
    e.size_over_life.keys = {{0.f, 1.f}, {1.f, 0.3f}};
    e.color_over_life.keys = {{0.f, {1.f, 1.f, 1.f, 1.f}}, {1.f, {0.5f, 0.5f, 1.f, 0.f}}};
    e.size = {0.1f, 0.15f};
    EffectInstance cpu(std::make_shared<EffectDef>(gpu_effect(e, false)), 9);
    EffectInstance gpu(std::make_shared<EffectDef>(gpu_effect(e, true)), 9);
    cpu.tint[0] = gpu.tint[0] = 0.8f;
    std::vector<uint8_t> a, b;
    for (int f = 0; f < 60; ++f) {
      cpu.update(1.f / 60.f);
      gpu.update(1.f / 60.f);
      ParticleFrame pg;
      ParticleBuildOptions opt;
      append_particles(gpu, Mat4{}, opt, &pg);
      b = H.render(pg);
    }
    ParticleFrame pc;
    ParticleBuildOptions opt;
    append_particles(cpu, Mat4{}, opt, &pc);
    a = H.render(pc);
    CHECK(a.size() == b.size() && !a.empty());
    double sum = 0.0, sum_a = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
      if (i % 4 == 3) continue;
      sum += std::fabs(double(a[i]) - double(b[i]));
      sum_a += std::fabs(double(a[i]) - 12.0);  // distance from (roughly) the background, as a scale
    }
    const double mean = sum / double(a.size() / 4 * 3);
    std::printf("gpu particles, rendered image: mean abs difference CPU vs GPU %.3f/255 (image content %.2f/255)\n", mean, sum_a / double(a.size() / 4 * 3));
    CHECK(mean < 1.0);
  }
}

}  // namespace ignis
