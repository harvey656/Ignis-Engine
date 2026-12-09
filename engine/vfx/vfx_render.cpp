#include "vfx/vfx_render.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace ignis::vfx {

void evaluate_particle(const EmitterDef& d, const Particle& p, const float tint[4], float* size, float color[4]) {
  const float t = std::clamp(p.age / p.life, 0.f, 1.f);
  *size = p.size * d.size_over_life.eval(t);
  float g[4];
  d.color_over_life.eval(t, g);
  for (int i = 0; i < 4; ++i) color[i] = p.color[i] * g[i] * tint[i];
}

namespace {
void to_world(const EffectInstance& fx, const EmitterDef& d, const Particle& p, float pos[3], float vel[3]) {
  const Mat4& m = fx.world();
  if (d.local_space) {
    for (int i = 0; i < 3; ++i) {
      pos[i] = m.m[i] * p.pos[0] + m.m[4 + i] * p.pos[1] + m.m[8 + i] * p.pos[2] + m.m[12 + i];
      vel[i] = m.m[i] * p.vel[0] + m.m[4 + i] * p.vel[1] + m.m[8 + i] * p.vel[2];
    }
  } else {
    for (int i = 0; i < 3; ++i) {
      pos[i] = p.pos[i];
      vel[i] = p.vel[i];
    }
  }
}
std::string resolve_path(const EffectDef& def, const std::string& file) {
  std::filesystem::path tp(file);
  if (tp.is_relative() && !def.dir.empty()) tp = std::filesystem::path(def.dir) / tp;
  return tp.generic_string();
}
float depth_of(const Mat4& view, const float p[3]) { return view.m[2] * p[0] + view.m[6] * p[1] + view.m[10] * p[2] + view.m[14]; }
// A deterministic unit axis per particle (mesh particles tumble around it).
void tumble_axis(uint32_t id, float a[3]) {
  uint32_t h = id * 2654435761u + 0x9E3779B9u;
  for (int i = 0; i < 3; ++i) {
    h ^= h << 13; h ^= h >> 17; h ^= h << 5;
    a[i] = float(h & 0xFFFFu) / 32767.5f - 1.f;
  }
  const float l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  if (l < 1e-3f) { a[0] = 0; a[1] = 1; a[2] = 0; return; }
  for (int i = 0; i < 3; ++i) a[i] /= l;
}
}  // namespace

void TrailStore::begin_frame(float dt) {
  now_ += std::max(dt, 0.f);
  ++stamp_;
  for (auto it = trails_.begin(); it != trails_.end();) {
    Trail& t = it->second;
    while (!t.pts.empty() && now_ - t.pts.front().t > t.ttl) t.pts.pop_front();
    if (t.stamp + 1 < stamp_ && (t.pts.empty() || now_ - t.last_fed > t.ttl + 0.1f)) it = trails_.erase(it);
    else ++it;
  }
}

namespace {
void put_u(float* d, uint32_t v) { std::memcpy(d, &v, 4); }
void pack_curve(float* d, const Curve& c) {
  put_u(d, uint32_t(c.keys.size()));
  put_u(d + 1, c.smooth ? 1u : 0u);
  for (size_t i = 0; i < c.keys.size() && i < gpu_particles::kMaxKeys; ++i) {
    d[2 + 2 * i] = c.keys[i].t;
    d[3 + 2 * i] = c.keys[i].v;
  }
}

// What the compute kernels need of an effect this frame: parameters, the recorded steps, how each emitter is drawn.
void append_gpu_set(EffectInstance& fx, const ParticleBuildOptions& opt, ParticleFrame* out) {
  using namespace gpu_particles;
  const EffectDef& def = fx.def();
  GpuStream stream = fx.take_gpu_stream();
  GpuParticleSet set;
  set.key = uint64_t(reinterpret_cast<uintptr_t>(&fx));
  set.reset = stream.reset;
  for (size_t ei = 0; ei < def.emitters.size(); ++ei) {
    const EmitterDef& d = def.emitters[ei];
    const RenderDef& r = d.render;
    if (r.mode != RenderMode::Billboard && r.mode != RenderMode::Stretched) continue;
    GpuEmitterRun run;
    run.capacity = d.max_particles;
    ParticleBatch& b = run.batch;
    b.mode = r.mode == RenderMode::Stretched ? ParticleMode::Stretched : ParticleMode::Billboard;
    b.blend = ParticleBlend(uint32_t(r.blend));
    b.columns = r.flipbook_columns;
    b.rows = r.flipbook_rows;
    b.soft_distance = r.soft_distance;
    b.stretch_speed = r.stretch_speed;
    b.stretch_length = r.stretch_length;
    b.lit = r.lit;
    if (!r.texture.empty() && opt.material) b.material = opt.material(resolve_path(def, r.texture));
    run.data.assign(param::Words, 0.f);
    float* P = run.data.data();
    for (int i = 0; i < 3; ++i) P[param::Gravity + i] = d.gravity[i] + (d.wind != 0.f && d.drag > 1e-6f ? d.drag * d.wind * fx.wind[i] : 0.f);
    P[param::Drag] = d.drag;
    P[param::TurbStrength] = d.turbulence.strength;
    P[param::TurbFreq] = d.turbulence.frequency;
    for (int i = 0; i < 3; ++i) P[param::TurbScroll + i] = d.turbulence.scroll[i];
    put_u(P + param::TurbOctaves, d.turbulence.octaves);
    put_u(P + param::AttCount, uint32_t(std::min<size_t>(d.attractors.size(), kMaxAttractors)));
    for (size_t i = 0; i < d.attractors.size() && i < kMaxAttractors; ++i) {
      const Attractor& a = d.attractors[i];
      P[param::Att + 4 * i] = a.strength;
      P[param::Att + 4 * i + 1] = a.radius;
      P[param::Att + 4 * i + 2] = a.swirl;
      P[param::Att + 4 * i + 3] = a.kill_radius;
    }
    const Collision& c = d.collision;
    put_u(P + param::ColMode, c.mode == CollisionMode::Plane ? 1u : 0u);
    for (int i = 0; i < 3; ++i) P[param::ColNormal + i] = c.normal[i];
    P[param::ColOffset] = c.offset;
    P[param::ColBounce] = c.bounce;
    P[param::ColFriction] = c.friction;
    P[param::ColLifeLoss] = c.lifetime_loss;
    P[param::ColRadius] = c.radius;
    put_u(P + param::ColKill, c.kill ? 1u : 0u);
    put_u(P + param::ColMaxHits, c.max_hits);
    pack_curve(P + param::SpeedCurve, d.speed_over_life);
    pack_curve(P + param::SpinCurve, d.spin_over_life);
    pack_curve(P + param::SizeCurve, d.size_over_life);
    put_u(P + param::Gradient, uint32_t(std::min<size_t>(d.color_over_life.keys.size(), kMaxKeys)));
    for (size_t i = 0; i < d.color_over_life.keys.size() && i < kMaxKeys; ++i) {
      const GradientKey& k = d.color_over_life.keys[i];
      float* g = P + param::Gradient + 1 + 5 * i;
      g[0] = k.t;
      for (int j = 0; j < 4; ++j) g[1 + j] = k.c[j];
    }
    put_u(P + param::FlipCols, r.flipbook_columns);
    put_u(P + param::FlipRows, r.flipbook_rows);
    P[param::FlipFps] = r.flipbook_fps;
    put_u(P + param::Local, d.local_space ? 1u : 0u);
    for (int i = 0; i < 4; ++i) P[param::Tint + i] = fx.tint[i];
    std::memcpy(P + param::World, fx.world().m, 16 * sizeof(float));
    if (ei < stream.emitters.size()) {
      for (const GpuStepRec& s : stream.emitters[ei]) {
        GpuEmitterRun::Step info{uint32_t(run.data.size()), uint32_t(s.spawns.size()), s.dt};
        const size_t at = run.data.size();
        run.data.resize(at + kStepWords + s.spawns.size() * kSpawnWords, 0.f);
        float* w = run.data.data() + at;
        w[0] = s.dt;
        w[1] = s.t0;
        std::memcpy(w + 4, s.att, sizeof s.att);
        w += kStepWords;
        for (const GpuSpawn& sp : s.spawns) {
          put_u(w, sp.slot);
          w[1] = sp.adv;
          w[2] = sp.t_now;
          static_assert(sizeof(Particle) == kStateWords * sizeof(float));
          std::memcpy(w + 3, &sp.p, sizeof sp.p);
          w += kSpawnWords;
        }
        run.steps.push_back(info);
      }
    }
    set.emitters.push_back(std::move(run));
  }
  if (!set.emitters.empty()) out->gpu.push_back(std::move(set));
}
}  // namespace

void append_particles(EffectInstance& fx, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out) {
  if (fx.gpu()) {
    append_gpu_set(fx, opt, out);
    return;
  }
  const EffectDef& def = fx.def();
  for (size_t ei = 0; ei < def.emitters.size(); ++ei) {
    const EmitterDef& d = def.emitters[ei];
    const RenderDef& r = d.render;
    const auto& ps = fx.particles(ei);

    // ---- particle lights (whatever the emitter looks like) ----
    if (d.light.intensity > 0.f && d.light.max_lights > 0) {
      uint32_t made = 0;
      for (const Particle& p : ps) {
        if (made >= d.light.max_lights) break;
        if (std::fmod(float(p.id) * 0.61803398875f, 1.f) >= d.light.fraction) continue;
        float size, col[4], pos[3], vel[3];
        evaluate_particle(d, p, fx.tint, &size, col);
        const float t = std::clamp(p.age / p.life, 0.f, 1.f);
        const float k = d.light.intensity * d.light.intensity_over_life.eval(t) * col[3];
        if (k <= 0.f) continue;
        to_world(fx, d, p, pos, vel);
        ParticleLight l;
        for (int i = 0; i < 3; ++i) {
          l.position[i] = pos[i];
          l.radiance[i] = (d.light.color[0] + d.light.color[1] + d.light.color[2] > 0.f ? d.light.color[i] : col[i]) * k;
        }
        l.range = d.light.range;
        out->lights.push_back(l);
        ++made;
      }
    }

    if (r.mode == RenderMode::None) continue;
    const bool ribbon = r.mode == RenderMode::Ribbon;
    if (ribbon && !opt.trails) continue;
    if (!ribbon && ps.empty()) continue;
    if (out->instances.size() + out->meshes.size() >= opt.max_particles) continue;

    // ---- mesh particles ----
    if (r.mode == RenderMode::Mesh) {
      if (!opt.mesh || r.mesh.empty()) continue;
      const uint32_t mesh = opt.mesh(resolve_path(def, r.mesh));
      if (mesh == kNoAsset) continue;
      for (const Particle& p : ps) {
        if (out->instances.size() + out->meshes.size() >= opt.max_particles) break;
        float size, pos[3], vel[3];
        ParticleMesh pm;
        evaluate_particle(d, p, fx.tint, &size, pm.color);
        if (size <= 0.f || pm.color[3] <= 0.f) continue;
        to_world(fx, d, p, pos, vel);
        float a[3];
        tumble_axis(p.id, a);
        const float c = std::cos(p.rot), s = std::sin(p.rot), omc = 1.f - c;
        const float R[3][3] = {{c + a[0] * a[0] * omc, a[0] * a[1] * omc - a[2] * s, a[0] * a[2] * omc + a[1] * s},
                               {a[1] * a[0] * omc + a[2] * s, c + a[1] * a[1] * omc, a[1] * a[2] * omc - a[0] * s},
                               {a[2] * a[0] * omc - a[1] * s, a[2] * a[1] * omc + a[0] * s, c + a[2] * a[2] * omc}};
        pm.mesh = mesh;
        pm.material = kNoAsset;
        for (int col = 0; col < 3; ++col)
          for (int row = 0; row < 3; ++row) pm.model[col * 4 + row] = R[row][col] * size;
        for (int row = 0; row < 3; ++row) pm.model[12 + row] = pos[row];
        pm.model[3] = pm.model[7] = pm.model[11] = 0.f;
        pm.model[15] = 1.f;
        out->meshes.push_back(pm);
      }
      continue;
    }

    // ---- sprites and ribbons ----
    ParticleBatch b;
    b.first = uint32_t(out->instances.size());
    b.mode = r.mode == RenderMode::Billboard ? ParticleMode::Billboard : ParticleMode::Stretched;
    b.blend = ParticleBlend(uint32_t(r.blend));
    b.columns = r.flipbook_columns;
    b.rows = r.flipbook_rows;
    b.soft_distance = r.soft_distance;
    b.stretch_speed = r.stretch_speed;
    b.stretch_length = r.stretch_length;
    b.lit = r.lit;
    if (!r.texture.empty() && opt.material) b.material = opt.material(resolve_path(def, r.texture));
    const uint32_t frames = b.columns * b.rows;

    if (ribbon) {  // every trail segment is a velocity-stretched quad whose length is exactly the segment: length = |vel| * 1 + size * 0
      b.stretch_speed = 1.f;
      b.stretch_length = 0.f;
      b.ribbon = true;
      TrailStore& ts = *opt.trails;
      const float now = ts.now();
      for (const Particle& p : ps) {
        float size, pos[3], vel[3], col[4];
        evaluate_particle(d, p, fx.tint, &size, col);
        to_world(fx, d, p, pos, vel);
        TrailStore::Trail& tr = ts.get(&fx, uint32_t(ei), p.id);
        tr.stamp = ts.stamp();
        tr.last_fed = now;
        tr.ttl = std::max(r.trail_lifetime, 1e-3f);
        tr.size = size;
        std::copy(col, col + 4, tr.color);
        std::copy(pos, pos + 3, tr.head);
        const bool far = tr.pts.empty();
        float moved = 1e30f;
        if (!far) {
          const float* q = tr.pts.back().pos;
          moved = std::sqrt((q[0] - pos[0]) * (q[0] - pos[0]) + (q[1] - pos[1]) * (q[1] - pos[1]) + (q[2] - pos[2]) * (q[2] - pos[2]));
        }
        if (far || moved >= r.trail_min_distance) {
          TrailStore::Point pt;
          std::copy(pos, pos + 3, pt.pos);
          pt.t = now;
          tr.pts.push_back(pt);
          while (tr.pts.size() > std::max<uint32_t>(r.trail_max_points, 2u)) tr.pts.pop_front();
        }
      }
      auto& all = ts.all();
      for (auto it = all.lower_bound({&fx, uint32_t(ei), 0u}); it != all.end() && std::get<0>(it->first) == &fx && std::get<1>(it->first) == ei; ++it) {
        TrailStore::Trail& tr = it->second;
        const bool alive = tr.stamp == ts.stamp();
        const size_t n = tr.pts.size() + (alive ? 1 : 0);  // points including the head
        for (size_t i = 0; i + 1 < n; ++i) {
          if (out->instances.size() + out->meshes.size() >= opt.max_particles) break;
          const TrailStore::Point& a = tr.pts[i];
          const float* pb = i + 1 < tr.pts.size() ? tr.pts[i + 1].pos : tr.head;
          const float tb = i + 1 < tr.pts.size() ? tr.pts[i + 1].t : now;
          const float f = std::clamp((now - 0.5f * (a.t + tb)) / tr.ttl, 0.f, 1.f);
          if (f >= 1.f) continue;
          ParticleInstance in{};
          for (int k = 0; k < 3; ++k) {
            in.pos[k] = 0.5f * (a.pos[k] + pb[k]);
            in.vel[k] = pb[k] - a.pos[k];
          }
          if (in.vel[0] * in.vel[0] + in.vel[1] * in.vel[1] + in.vel[2] * in.vel[2] < 1e-12f) continue;
          in.size = tr.size * r.trail_width * (1.f - f);
          if (in.size <= 0.f) continue;
          std::copy(tr.color, tr.color + 4, in.color);
          in.color[3] *= 1.f - f;
          if (b.blend != ParticleBlend::Additive && in.color[3] <= 0.f) continue;
          out->instances.push_back(in);
        }
      }
    } else {
      for (const Particle& p : ps) {
        if (out->instances.size() + out->meshes.size() >= opt.max_particles) break;
        ParticleInstance in{};
        float size;
        evaluate_particle(d, p, fx.tint, &size, in.color);
        if (size <= 0.f) continue;
        if (b.blend != ParticleBlend::Additive && in.color[3] <= 0.f) continue;
        in.size = size;
        to_world(fx, d, p, in.pos, in.vel);
        in.rot = p.rot;
        if (frames > 1) {
          const float t = std::clamp(p.age / p.life, 0.f, 1.f);
          in.frame = r.flipbook_fps > 0.f ? std::fmod(p.age * r.flipbook_fps, float(frames)) : std::min(t * float(frames), float(frames) - 0.001f);
        }
        out->instances.push_back(in);
      }
    }
    b.count = uint32_t(out->instances.size()) - b.first;
    if (b.count == 0) continue;
    if (r.sort && b.blend == ParticleBlend::Alpha) {  // farthest first
      std::stable_sort(out->instances.begin() + b.first, out->instances.end(),
                       [&](const ParticleInstance& a, const ParticleInstance& c) { return depth_of(view, a.pos) < depth_of(view, c.pos); });
    }
    out->batches.push_back(b);
  }
}

void build_particle_frame(const VfxSystem& sys, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out) {
  out->clear();
  if (opt.trails) opt.trails->begin_frame(opt.dt);
  sys.each([&](const VfxSystem::Item& it) { append_particles(*it.instance, view, opt, out); });
}

}  // namespace ignis::vfx
