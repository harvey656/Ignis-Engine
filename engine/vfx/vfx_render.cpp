#include "vfx/vfx_render.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace ignis::vfx {

void evaluate_particle(const EmitterDef& d, const Particle& p, const float tint[4], float* size, float color[4]) {
  const float t = std::clamp(p.age / p.life, 0.f, 1.f);
  *size = p.size * d.size_over_life.eval(t);
  float g[4];
  d.color_over_life.eval(t, g);
  for (int i = 0; i < 4; ++i) color[i] = p.color[i] * g[i] * tint[i];
}

void append_particles(const EffectInstance& fx, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out) {
  const EffectDef& def = fx.def();
  for (size_t ei = 0; ei < def.emitters.size(); ++ei) {
    const EmitterDef& d = def.emitters[ei];
    const RenderDef& r = d.render;
    if (r.mode != RenderMode::Billboard && r.mode != RenderMode::Stretched) continue;  // mesh / ribbon particles are drawn by other paths
    const auto& ps = fx.particles(ei);
    if (ps.empty() || out->instances.size() >= opt.max_particles) continue;
    ParticleBatch b;
    b.first = uint32_t(out->instances.size());
    b.mode = r.mode == RenderMode::Stretched ? ParticleMode::Stretched : ParticleMode::Billboard;
    b.blend = ParticleBlend(uint32_t(r.blend));
    b.columns = r.flipbook_columns;
    b.rows = r.flipbook_rows;
    b.soft_distance = r.soft_distance;
    b.stretch_speed = r.stretch_speed;
    b.stretch_length = r.stretch_length;
    if (!r.texture.empty() && opt.material) {
      std::filesystem::path tp(r.texture);
      if (tp.is_relative() && !def.dir.empty()) tp = std::filesystem::path(def.dir) / tp;
      b.material = opt.material(tp.generic_string());
    }
    const uint32_t frames = b.columns * b.rows;
    const Mat4& m = fx.world();
    for (const Particle& p : ps) {
      if (out->instances.size() >= opt.max_particles) break;
      ParticleInstance in{};
      float size;
      evaluate_particle(d, p, fx.tint, &size, in.color);
      if (size <= 0.f) continue;
      if (b.blend != ParticleBlend::Additive && in.color[3] <= 0.f) continue;
      in.size = size;
      if (d.local_space) {
        for (int i = 0; i < 3; ++i) {
          in.pos[i] = m.m[i] * p.pos[0] + m.m[4 + i] * p.pos[1] + m.m[8 + i] * p.pos[2] + m.m[12 + i];
          in.vel[i] = m.m[i] * p.vel[0] + m.m[4 + i] * p.vel[1] + m.m[8 + i] * p.vel[2];
        }
      } else {
        for (int i = 0; i < 3; ++i) {
          in.pos[i] = p.pos[i];
          in.vel[i] = p.vel[i];
        }
      }
      in.rot = p.rot;
      if (frames > 1) {
        const float t = std::clamp(p.age / p.life, 0.f, 1.f);
        in.frame = r.flipbook_fps > 0.f ? std::fmod(p.age * r.flipbook_fps, float(frames)) : std::min(t * float(frames), float(frames) - 0.001f);
      }
      out->instances.push_back(in);
    }
    b.count = uint32_t(out->instances.size()) - b.first;
    if (b.count == 0) continue;
    if (r.sort && b.blend == ParticleBlend::Alpha) {  // farthest first
      auto depth = [&](const ParticleInstance& i) { return view.m[2] * i.pos[0] + view.m[6] * i.pos[1] + view.m[10] * i.pos[2] + view.m[14]; };
      std::stable_sort(out->instances.begin() + b.first, out->instances.end(), [&](const ParticleInstance& a, const ParticleInstance& c) { return depth(a) < depth(c); });
    }
    out->batches.push_back(b);
  }
}

void build_particle_frame(const VfxSystem& sys, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out) {
  out->clear();
  sys.each([&](const VfxSystem::Item& it) { append_particles(*it.instance, view, opt, out); });
}

}  // namespace ignis::vfx
