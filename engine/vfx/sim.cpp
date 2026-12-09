#include "vfx/sim.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ignis::vfx {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kDeg = kPi / 180.f;
constexpr float kMaxSub = 1.f / 60.f;

float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float len3(const float* a) { return std::sqrt(dot3(a, a)); }
void norm3(float* a, const float fallback[3]) {
  const float l = len3(a);
  if (l < 1e-12f) {
    for (int i = 0; i < 3; ++i) a[i] = fallback[i];
    return;
  }
  for (int i = 0; i < 3; ++i) a[i] /= l;
}
void cross3(const float* a, const float* b, float* o) {
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}
void xform_point(const Mat4& m, const float* p, float* o) {
  o[0] = m.m[0] * p[0] + m.m[4] * p[1] + m.m[8] * p[2] + m.m[12];
  o[1] = m.m[1] * p[0] + m.m[5] * p[1] + m.m[9] * p[2] + m.m[13];
  o[2] = m.m[2] * p[0] + m.m[6] * p[1] + m.m[10] * p[2] + m.m[14];
}
void xform_dir(const Mat4& m, const float* p, float* o) {
  o[0] = m.m[0] * p[0] + m.m[4] * p[1] + m.m[8] * p[2];
  o[1] = m.m[1] * p[0] + m.m[5] * p[1] + m.m[9] * p[2];
  o[2] = m.m[2] * p[0] + m.m[6] * p[1] + m.m[10] * p[2];
}

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

uint32_t hash3(int x, int y, int z, uint32_t s) {
  uint32_t v = uint32_t(x) * 0x8da6b343u ^ uint32_t(y) * 0xd8163841u ^ uint32_t(z) * 0xcb1ab31fu ^ s * 0x9E3779B9u;
  v ^= v >> 16;
  v *= 0x7feb352du;
  v ^= v >> 15;
  v *= 0x846ca68bu;
  v ^= v >> 16;
  return v;
}
float lattice(int x, int y, int z, uint32_t s) { return float(hash3(x, y, z, s) >> 8) * (2.f / 16777216.f) - 1.f; }
float vnoise(float x, float y, float z, uint32_t s) {
  const float fx = std::floor(x), fy = std::floor(y), fz = std::floor(z);
  const int ix = int(fx), iy = int(fy), iz = int(fz);
  float u = x - fx, v = y - fy, w = z - fz;
  u = u * u * (3.f - 2.f * u);
  v = v * v * (3.f - 2.f * v);
  w = w * w * (3.f - 2.f * w);
  auto l = [&](int dx, int dy, int dz) { return lattice(ix + dx, iy + dy, iz + dz, s); };
  const float x00 = l(0, 0, 0) + (l(1, 0, 0) - l(0, 0, 0)) * u;
  const float x10 = l(0, 1, 0) + (l(1, 1, 0) - l(0, 1, 0)) * u;
  const float x01 = l(0, 0, 1) + (l(1, 0, 1) - l(0, 0, 1)) * u;
  const float x11 = l(0, 1, 1) + (l(1, 1, 1) - l(0, 1, 1)) * u;
  const float y0 = x00 + (x10 - x00) * v, y1 = x01 + (x11 - x01) * v;
  return y0 + (y1 - y0) * w;
}

}  // namespace

void turbulence_accel(const Turbulence& t, const float p[3], float time, float out[3]) {
  out[0] = out[1] = out[2] = 0.f;
  if (t.strength == 0.f) return;
  float amp = 1.f, freq = t.frequency, total = 0.f;
  for (uint32_t o = 0; o < t.octaves; ++o) {
    const float x = (p[0] + t.scroll[0] * time) * freq, y = (p[1] + t.scroll[1] * time) * freq, z = (p[2] + t.scroll[2] * time) * freq;
    out[0] += amp * vnoise(x, y, z, 11u + o);
    out[1] += amp * vnoise(x + 31.4f, y + 17.2f, z + 5.9f, 23u + o);
    out[2] += amp * vnoise(x - 12.7f, y + 44.1f, z + 27.3f, 37u + o);
    total += amp;
    amp *= 0.5f;
    freq *= 2.f;
  }
  for (int i = 0; i < 3; ++i) out[i] *= t.strength / total;
}

void attractor_accel(const std::vector<Attractor>& list, const float* pos, const float p[3], float out[3], bool* kill) {
  out[0] = out[1] = out[2] = 0.f;
  for (size_t i = 0; i < list.size(); ++i) {
    const Attractor& a = list[i];
    const float* c = pos + 3 * i;
    float d[3] = {c[0] - p[0], c[1] - p[1], c[2] - p[2]};
    const float dist = len3(d);
    if (a.kill_radius > 0.f && dist < a.kill_radius) *kill = true;
    const float w = a.radius > 0.f ? std::max(0.f, 1.f - dist / a.radius) : 1.f / (1.f + dist * dist);
    if (w <= 0.f || dist < 1e-6f) continue;
    const float inv = 1.f / dist;
    for (int k = 0; k < 3; ++k) out[k] += a.strength * w * d[k] * inv;
    if (a.swirl != 0.f) {  // tangent around +Y: cross(Y, toward) rotated so positive swirl circles counter-clockwise seen from above
      const float tx = -d[2] * inv, tz = d[0] * inv;
      out[0] += a.swirl * w * tx;
      out[2] += a.swirl * w * tz;
    }
  }
}

EffectInstance::EffectInstance(std::shared_ptr<const EffectDef> def, uint64_t seed, const Mat4& world)
    : def_(std::move(def)), world_(world), prev_world_(world), seed_(seed ? seed : 1) {
  if (!def_) throw std::runtime_error("vfx: EffectInstance needs an effect");
  em_.resize(def_->emitters.size());
  att_pos_.resize(em_.size());
  for (size_t i = 0; i < em_.size(); ++i) {
    for (const auto& s : def_->emitters[i].sub_emitters)
      if (s.target < 0) throw std::runtime_error("vfx: the effect was not finalized (sub-emitter '" + s.emitter + "' is unresolved)");
    const ShapeDef& sh = def_->emitters[i].shape;
    if (sh.type == ShapeType::Mesh) {
      const size_t tris = sh.indices.empty() ? sh.positions.size() / 9 : sh.indices.size() / 3;
      float acc = 0.f;
      for (size_t t = 0; t < tris; ++t) {
        auto vert = [&](size_t k) -> const float* { return &sh.positions[3 * (sh.indices.empty() ? t * 3 + k : sh.indices[t * 3 + k])]; };
        float e1[3], e2[3], c[3];
        for (int k = 0; k < 3; ++k) {
          e1[k] = vert(1)[k] - vert(0)[k];
          e2[k] = vert(2)[k] - vert(0)[k];
        }
        cross3(e1, e2, c);
        acc += 0.5f * len3(c);
        em_[i].area_cdf.push_back(acc);
      }
    }
  }
  play();
}

void EffectInstance::play() {
  time_ = 0.f;
  stopped_ = false;
  events_.clear();
  pending_.clear();
  for (size_t i = 0; i < em_.size(); ++i) {
    Em& e = em_[i];
    e.p.clear();
    e.rate_acc = e.dist_acc = 0.0;
    e.next_id = e.dropped = 0;
    e.fired.assign(def_->emitters[i].bursts.size(), 0);
    if (gpu()) {
      const uint32_t cap = def_->emitters[i].max_particles;
      e.slot_age.assign(cap, 0.f);
      e.slot_life.assign(cap, 0.f);
      e.free_slots.resize(cap);
      for (uint32_t k = 0; k < cap; ++k) e.free_slots[k] = cap - 1 - k;  // pop_back hands out slot 0 first
      e.cooling.clear();
      e.live.clear();
      e.gpu_alive = 0;
      e.steps.clear();
    }
    uint64_t s = seed_ + 0x1234567ull * (i + 1);
    e.rng = splitmix(s) | 1ull;
  }
  gpu_reset_ = gpu();
  prev_world_ = world_;
  emitter_vel_[0] = emitter_vel_[1] = emitter_vel_[2] = 0.f;
  if (def_->loop && def_->prewarm) {
    const float h = 1.f / 30.f;
    for (float t = 0.f; t < def_->duration; t += h) update(h, world_, nullptr);
    clear_events();
  }
}

void EffectInstance::teleport(const Mat4& w) {
  world_ = prev_world_ = w;
  emitter_vel_[0] = emitter_vel_[1] = emitter_vel_[2] = 0.f;
}

uint32_t EffectInstance::alive() const {
  uint32_t n = 0;
  for (size_t i = 0; i < em_.size(); ++i) n += alive(i);
  return n;
}

GpuStream EffectInstance::take_gpu_stream() {
  GpuStream out;
  out.reset = gpu_reset_;
  gpu_reset_ = false;
  out.emitters.resize(em_.size());
  for (size_t i = 0; i < em_.size(); ++i) out.emitters[i].swap(em_[i].steps);
  return out;
}

void EffectInstance::gpu_step_begin(size_t ei, const Step& s) {
  Em& em = em_[ei];
  if (em.steps.size() >= 1024) {  // nobody is consuming the stream: drop everything rather than grow without bound
    em.steps.clear();
    gpu_reset_ = true;
    for (size_t k = 0; k < em_.size(); ++k) {
      Em& o = em_[k];
      o.free_slots.resize(o.slot_age.size());
      for (size_t j = 0; j < o.free_slots.size(); ++j) o.free_slots[j] = uint32_t(o.free_slots.size() - 1 - j);
      o.cooling.clear();
      o.live.clear();
      o.gpu_alive = 0;
      if (k != ei) o.steps.clear();
    }
  }
  GpuStepRec rec;
  rec.t0 = s.t0;
  rec.dt = s.dt;
  const auto& ap = att_pos_[ei];
  for (size_t i = 0; i < ap.size() && i < 3 * kGpuMaxAttractors; ++i) rec.att[i] = ap[i];
  if (s.dt > 0.f) {
    em.free_slots.insert(em.free_slots.end(), em.cooling.begin(), em.cooling.end());  // died a step ago: safe to reuse
    em.cooling.clear();
    size_t keep = 0;
    for (uint32_t slot : em.live) {
      if (s.dt >= em.slot_life[slot] - em.slot_age[slot]) {
        em.cooling.push_back(slot);
        --em.gpu_alive;
      } else {
        em.slot_age[slot] += s.dt;
        em.live[keep++] = slot;
      }
    }
    em.live.resize(keep);
  }
  em.steps.push_back(std::move(rec));
}

void EffectInstance::gpu_spawn(size_t ei, const Particle& p, float adv, float t_now) {
  Em& em = em_[ei];
  const uint32_t slot = em.free_slots.back();
  em.free_slots.pop_back();
  if (adv >= p.life) {  // dies before the step ends: never reaches the GPU
    em.free_slots.push_back(slot);
    return;
  }
  em.slot_age[slot] = adv;
  em.slot_life[slot] = p.life;
  em.live.push_back(slot);
  ++em.gpu_alive;
  em.steps.back().spawns.push_back(GpuSpawn{slot, adv, t_now, p});
}

bool EffectInstance::finished() const {
  const bool emitting_over = stopped_ || (!def_->loop && time_ >= def_->duration);
  return emitting_over && alive() == 0;
}

float EffectInstance::rnd(size_t ei) {
  uint64_t x = em_[ei].rng;
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  em_[ei].rng = x;
  return float((x * 2685821657736338717ull) >> 40) * (1.f / 16777216.f);
}

Mat4 EffectInstance::matrix_at(float f) const {
  Mat4 m = world_;
  for (int i = 12; i < 15; ++i) m.m[i] = prev_world_.m[i] + (world_.m[i] - prev_world_.m[i]) * f;
  return m;
}

void EffectInstance::to_world(size_t ei, const float p[3], float out[3]) const {
  if (def_->emitters[ei].local_space) xform_point(world_, p, out);
  else {
    out[0] = p[0];
    out[1] = p[1];
    out[2] = p[2];
  }
}

void EffectInstance::sample_shape(size_t ei, float pos[3], float dir[3]) {
  const EmitterDef& d = def_->emitters[ei];
  const ShapeDef& s = d.shape;
  const float up[3] = {0, 1, 0};
  auto random_dir = [&](float* o) {
    const float z = 2.f * rnd(ei) - 1.f, a = 2.f * kPi * rnd(ei), r = std::sqrt(std::max(0.f, 1.f - z * z));
    o[0] = r * std::cos(a);
    o[1] = z;
    o[2] = r * std::sin(a);
  };
  pos[0] = pos[1] = pos[2] = 0.f;
  dir[0] = 0.f; dir[1] = 1.f; dir[2] = 0.f;
  switch (s.type) {
    case ShapeType::Point: random_dir(dir); break;
    case ShapeType::Sphere: {
      random_dir(dir);
      const float r = s.surface ? s.radius : s.radius * std::cbrt(rnd(ei));
      for (int i = 0; i < 3; ++i) pos[i] = dir[i] * r;
      break;  // direction: outward
    }
    case ShapeType::Box: {
      for (int i = 0; i < 3; ++i) pos[i] = (rnd(ei) - 0.5f) * s.size[i];
      if (s.surface) {
        const float ax = s.size[1] * s.size[2], ay = s.size[0] * s.size[2], az = s.size[0] * s.size[1];
        const float pick = rnd(ei) * (ax + ay + az);
        const int face = pick < ax ? 0 : (pick < ax + ay ? 1 : 2);
        pos[face] = (rnd(ei) < 0.5f ? -0.5f : 0.5f) * s.size[face];
      }
      break;  // direction: up
    }
    case ShapeType::Disc:
    case ShapeType::Cone: {
      const float phi = 2.f * kPi * rnd(ei);
      const float r = s.surface ? s.radius : s.radius * std::sqrt(rnd(ei));
      pos[0] = r * std::cos(phi);
      pos[2] = r * std::sin(phi);
      if (s.type == ShapeType::Cone) {
        float a, ph = phi;
        if (s.radius > 0.f) a = s.angle * kDeg * (r / s.radius);
        else {
          a = s.angle * kDeg * std::sqrt(rnd(ei));
          ph = 2.f * kPi * rnd(ei);
        }
        dir[0] = std::sin(a) * std::cos(ph);
        dir[1] = std::cos(a);
        dir[2] = std::sin(a) * std::sin(ph);
      }
      break;
    }
    case ShapeType::Mesh: {
      const auto& cdf = em_[ei].area_cdf;
      const float total = cdf.empty() ? 0.f : cdf.back();
      size_t tri = 0;
      if (total > 0.f) tri = size_t(std::lower_bound(cdf.begin(), cdf.end(), rnd(ei) * total) - cdf.begin());
      tri = std::min(tri, cdf.size() ? cdf.size() - 1 : 0);
      auto vert = [&](size_t k) -> const float* { return &s.positions[3 * (s.indices.empty() ? tri * 3 + k : s.indices[tri * 3 + k])]; };
      float u = rnd(ei), v = rnd(ei);
      if (u + v > 1.f) { u = 1.f - u; v = 1.f - v; }
      float e1[3], e2[3], n[3];
      for (int i = 0; i < 3; ++i) {
        e1[i] = vert(1)[i] - vert(0)[i];
        e2[i] = vert(2)[i] - vert(0)[i];
        pos[i] = vert(0)[i] + e1[i] * u + e2[i] * v;
      }
      cross3(e1, e2, n);
      norm3(n, up);
      for (int i = 0; i < 3; ++i) dir[i] = n[i];
      break;
    }
  }
  if (s.type == ShapeType::Sphere) { /* dir is already outward */ }
  else if (s.type == ShapeType::Box || s.type == ShapeType::Disc) { dir[0] = 0.f; dir[1] = 1.f; dir[2] = 0.f; }
  switch (s.direction) {
    case Direction::Shape: break;
    case Direction::Up: dir[0] = 0.f; dir[1] = 1.f; dir[2] = 0.f; break;
    case Direction::Outward: {
      float o[3] = {pos[0], pos[1], pos[2]};
      if (len3(o) < 1e-9f) random_dir(o);
      norm3(o, up);
      for (int i = 0; i < 3; ++i) dir[i] = o[i];
      break;
    }
    case Direction::Random: random_dir(dir); break;
  }
  if (s.spread > 0.f) {  // uniform inside a cone of half angle `spread` around dir
    const float cmin = std::cos(std::min(s.spread, 180.f) * kDeg);
    const float c = 1.f - rnd(ei) * (1.f - cmin), sn = std::sqrt(std::max(0.f, 1.f - c * c)), ph = 2.f * kPi * rnd(ei);
    float t1[3], t2[3];
    const float helper[3] = {std::fabs(dir[1]) < 0.99f ? 0.f : 1.f, std::fabs(dir[1]) < 0.99f ? 1.f : 0.f, 0.f};
    cross3(dir, helper, t1);
    norm3(t1, up);
    cross3(dir, t1, t2);
    for (int i = 0; i < 3; ++i) dir[i] = dir[i] * c + (t1[i] * std::cos(ph) + t2[i] * std::sin(ph)) * sn;
  }
}

void EffectInstance::record(EventKind k, size_t ei, const Particle& p, float speed) {
  const EmitterDef& d = def_->emitters[ei];
  const bool want_event = (d.event_mask >> uint32_t(k)) & 1u;
  if (!want_event && d.sub_emitters.empty()) return;
  float wpos[3], wvel[3];
  if (d.local_space) {
    xform_point(world_, p.pos, wpos);
    xform_dir(world_, p.vel, wvel);
  } else {
    for (int i = 0; i < 3; ++i) { wpos[i] = p.pos[i]; wvel[i] = p.vel[i]; }
  }
  if (want_event) {
    Event e{k, uint32_t(ei), {wpos[0], wpos[1], wpos[2]}, {wvel[0], wvel[1], wvel[2]}, speed, p.id};
    events_.push_back(e);
  }
  for (const auto& s : d.sub_emitters) {
    if (s.on != k) continue;
    if (s.probability < 1.f && rnd(ei) >= s.probability) continue;
    const uint32_t n = uint32_t(std::max(0.f, std::floor(s.count.pick(rnd(ei)) + 0.5f)));
    if (n == 0) continue;
    SubSpawn ss{s.target, n, {wpos[0], wpos[1], wpos[2]}, {wvel[0] * s.inherit_velocity, wvel[1] * s.inherit_velocity, wvel[2] * s.inherit_velocity}};
    pending_.push_back(ss);
  }
}

EffectInstance::Fate EffectInstance::advance(size_t ei, Particle& p, float h_full, float t_now, const CollisionQuery* q) {
  const EmitterDef& d = def_->emitters[ei];
  const float room = p.life - p.age;
  const bool dies = h_full >= room;
  const float h = dies ? std::max(room, 0.f) : h_full;
  const bool varying = d.turbulence.strength != 0.f || !d.attractors.empty() || d.collision.mode != CollisionMode::None;
  const int n = varying ? std::max(1, int(std::ceil(h / kMaxSub - 1e-4f))) : 1;
  const float hs = h / float(n);
  const bool use_world_hits = d.collision.mode == CollisionMode::World && !d.local_space && q;
  bool dead = false;
  for (int s = 0; s < n && !dead; ++s) {
    const float t0 = p.age / p.life, t1 = (p.age + hs) / p.life;
    float a[3] = {d.gravity[0], d.gravity[1], d.gravity[2]};
    if (d.wind != 0.f && d.drag > 1e-6f)  // the air moves: drag pulls towards its velocity (terminal velocity = wind)
      for (int i = 0; i < 3; ++i) a[i] += d.drag * d.wind * wind[i];
    if (d.turbulence.strength != 0.f) {
      float ta[3];
      turbulence_accel(d.turbulence, p.pos, t_now + float(s) * hs, ta);
      for (int i = 0; i < 3; ++i) a[i] += ta[i];
    }
    if (!d.attractors.empty()) {
      float aa[3];
      bool kill = false;
      attractor_accel(d.attractors, att_pos_[ei].data(), p.pos, aa, &kill);
      for (int i = 0; i < 3; ++i) a[i] += aa[i];
      if (kill) { dead = true; break; }
    }
    float np[3], nv[3];
    if (d.drag > 1e-6f) {
      const float e = std::exp(-d.drag * hs), k = d.drag;
      for (int i = 0; i < 3; ++i) {
        const float vt = a[i] / k;
        np[i] = p.pos[i] + vt * hs + (p.vel[i] - vt) * (1.f - e) / k;
        nv[i] = vt + (p.vel[i] - vt) * e;
      }
    } else {
      for (int i = 0; i < 3; ++i) {
        np[i] = p.pos[i] + p.vel[i] * hs + 0.5f * a[i] * hs * hs;
        nv[i] = p.vel[i] + a[i] * hs;
      }
    }
    if (!d.speed_over_life.empty()) {
      const float sc = 0.5f * (d.speed_over_life.eval(t0) + d.speed_over_life.eval(t1));
      for (int i = 0; i < 3; ++i) np[i] = p.pos[i] + (np[i] - p.pos[i]) * sc;
    }
    // ---- collisions ----
    if (d.collision.mode == CollisionMode::Plane || use_world_hits) {
      const Collision& c = d.collision;
      float n_[3], hit[3];
      float f = -1.f;
      if (c.mode == CollisionMode::Plane) {
        const float d0 = dot3(c.normal, p.pos) - c.offset - c.radius, d1 = dot3(c.normal, np) - c.offset - c.radius;
        if (d0 >= 0.f && d1 < 0.f) {
          f = d0 / (d0 - d1);
          for (int i = 0; i < 3; ++i) n_[i] = c.normal[i];
        }
      } else {
        float seg[3] = {np[0] - p.pos[0], np[1] - p.pos[1], np[2] - p.pos[2]};
        const float L = len3(seg);
        if (L > 1e-9f) {
          for (int i = 0; i < 3; ++i) seg[i] /= L;
          CollisionHit h_;
          if (q->raycast(p.pos, seg, L + c.radius, c.mask, &h_)) {
            f = std::clamp((h_.distance - c.radius) / L, 0.f, 1.f);
            for (int i = 0; i < 3; ++i) n_[i] = h_.normal[i];
          }
        }
      }
      if (f >= 0.f) {
        for (int i = 0; i < 3; ++i) hit[i] = p.pos[i] + (np[i] - p.pos[i]) * f;
        const float vn = dot3(nv, n_);
        if (vn < 0.f) {
          const float an = std::fabs(dot3(a, n_));
          const float rest = 2.f * an * hs + 0.05f;
          const float speed_in = -vn;
          float vt[3] = {nv[0] - n_[0] * vn, nv[1] - n_[1] * vn, nv[2] - n_[2] * vn};
          if (speed_in * (1.f + c.bounce) <= rest || speed_in <= rest) {
            // resting contact: no impact, slide with a little friction, stay on the surface
            const float damp = std::max(0.f, 1.f - c.friction * hs * 10.f);
            for (int i = 0; i < 3; ++i) nv[i] = vt[i] * damp;
          } else {
            const float damp = 1.f - std::clamp(c.friction, 0.f, 1.f);
            for (int i = 0; i < 3; ++i) nv[i] = vt[i] * damp - n_[i] * vn * c.bounce;
            p.hits++;
            p.age += c.lifetime_loss * p.life;
            for (int i = 0; i < 3; ++i) p.pos[i] = hit[i];
            record(EventKind::Collision, ei, p, speed_in);
            if (c.kill || (c.max_hits && p.hits >= c.max_hits)) dead = true;
          }
          const float rem = hs * (1.f - f);
          for (int i = 0; i < 3; ++i) np[i] = hit[i] + nv[i] * rem;
          // never end the step behind the surface
          if (c.mode == CollisionMode::Plane) {
            const float pen = dot3(c.normal, np) - c.offset - c.radius;
            if (pen < 0.f)
              for (int i = 0; i < 3; ++i) np[i] -= c.normal[i] * pen;
          }
        }
      }
    }
    for (int i = 0; i < 3; ++i) { p.pos[i] = np[i]; p.vel[i] = nv[i]; }
    const float spin = d.spin_over_life.empty() ? 1.f : d.spin_over_life.eval(0.5f * (t0 + t1));
    p.rot += p.angvel * spin * hs;
    p.age += hs;
  }
  if (dies || dead) {
    if (dies) p.age = p.life;
    record(EventKind::Death, ei, p, 0.f);
    return Fate::Died;
  }
  return Fate::Alive;
}

void EffectInstance::spawn(size_t ei, const Mat4& m_in, const float* at_world, const float* extra_vel, float adv, float t_now, const CollisionQuery* q) {
  Em& em = em_[ei];
  const EmitterDef& d = def_->emitters[ei];
  if (gpu() ? em.free_slots.empty() : em.p.size() >= d.max_particles) {
    ++em.dropped;
    return;
  }
  float pl[3], dl[3];
  sample_shape(ei, pl, dl);
  Particle p{};
  p.life = std::max(1e-4f, d.lifetime.pick(rnd(ei)));
  const float speed = d.speed.pick(rnd(ei));
  p.size = d.size.pick(rnd(ei));
  p.rot = d.rotation.pick(rnd(ei));
  p.angvel = d.angular_velocity.pick(rnd(ei));
  const float cu = d.random_color ? rnd(ei) : 0.f;
  for (int i = 0; i < 4; ++i) p.color[i] = d.color[i] + (d.color_b[i] - d.color[i]) * cu;
  p.rnd = rnd(ei);
  p.id = em.next_id++;
  float ev[3] = {extra_vel ? extra_vel[0] : 0.f, extra_vel ? extra_vel[1] : 0.f, extra_vel ? extra_vel[2] : 0.f};
  if (d.local_space) {
    float base[3] = {0, 0, 0};
    if (at_world) {
      const Mat4 inv = affine_inverse(world_);
      xform_point(inv, at_world, base);
    }
    float evl[3];
    xform_dir(affine_inverse(world_), ev, evl);
    for (int i = 0; i < 3; ++i) {
      p.pos[i] = base[i] + pl[i];
      p.vel[i] = dl[i] * speed + evl[i];
    }
  } else {
    Mat4 m = m_in;
    if (at_world)
      for (int i = 0; i < 3; ++i) m.m[12 + i] = at_world[i];
    xform_point(m, pl, p.pos);
    float dw[3];
    xform_dir(m, dl, dw);
    const float fb[3] = {0, 1, 0};
    norm3(dw, fb);
    for (int i = 0; i < 3; ++i) p.vel[i] = dw[i] * speed + emitter_vel_[i] * d.inherit_velocity + ev[i];
  }
  if (gpu()) {
    gpu_spawn(ei, p, adv, t_now);
    return;
  }
  record(EventKind::Birth, ei, p, 0.f);
  if (adv > 0.f && advance(ei, p, adv, t_now, q) == Fate::Died) return;
  em.p.push_back(p);
}

void EffectInstance::emit(size_t ei, const Step& s, const CollisionQuery* q) {
  if (stopped_) return;
  Em& em = em_[ei];
  const EmitterDef& d = def_->emitters[ei];
  const float te0 = s.t0 - d.start_delay, te1 = te0 + s.dt;
  float hi = te1;
  if (!def_->loop) hi = std::min(hi, def_->duration - d.start_delay);
  const float lo = std::max(te0, 0.f);
  const float rate = d.rate * rate_scale;
  if (rate > 0.f && hi > lo) {
    const float a0 = float(em.rate_acc);
    em.rate_acc += double(rate) * double(hi - lo);
    const uint32_t cnt = uint32_t(std::floor(em.rate_acc));
    em.rate_acc -= cnt;
    for (uint32_t j = 1; j <= cnt; ++j) {
      const float off = std::clamp((lo - te0) + (float(j) - a0) / rate, 0.f, s.dt);
      const float f = s.f0 + (s.f1 - s.f0) * (off / s.dt);
      spawn(ei, matrix_at(f), nullptr, nullptr, s.dt - off, s.t0 + off, q);
    }
  }
  const float rod = d.rate_over_distance * rate_scale;
  if (rod > 0.f && hi > lo) {
    float dv[3] = {world_.m[12] - prev_world_.m[12], world_.m[13] - prev_world_.m[13], world_.m[14] - prev_world_.m[14]};
    const float moved = len3(dv) * (s.f1 - s.f0);
    if (moved > 0.f) {
      const float a0 = float(em.dist_acc);
      em.dist_acc += double(moved) * double(rod);
      const uint32_t cnt = uint32_t(std::floor(em.dist_acc));
      em.dist_acc -= cnt;
      for (uint32_t j = 1; j <= cnt; ++j) {
        const float frac = std::clamp((float(j) - a0) / (moved * rod), 0.f, 1.f);
        const float f = s.f0 + (s.f1 - s.f0) * frac;
        spawn(ei, matrix_at(f), nullptr, nullptr, s.dt * (1.f - frac), s.t0 + s.dt * frac, q);
      }
    }
  }
  for (size_t bi = 0; bi < d.bursts.size(); ++bi) {
    const Burst& b = d.bursts[bi];
    for (;;) {
      const uint32_t cycle = em.fired[bi];
      if (b.cycles != 0 && cycle >= b.cycles) break;
      if (b.cycles == 0 && !(b.interval > 0.f) && cycle >= 1) break;
      const float tb = b.time + float(cycle) * b.interval;
      if (tb >= te1) break;
      if (!def_->loop && tb >= def_->duration - d.start_delay) break;
      em.fired[bi]++;
      if (tb < te0) continue;  // already in the past (negative time)
      if (b.probability < 1.f && rnd(ei) >= b.probability) continue;
      const uint32_t cnt = uint32_t(std::max(0.f, std::floor(b.count.pick(rnd(ei)) + 0.5f)));
      const float off = std::clamp(tb - te0, 0.f, s.dt);
      const float f = s.f0 + (s.f1 - s.f0) * (off / s.dt);
      for (uint32_t k = 0; k < cnt; ++k) spawn(ei, matrix_at(f), nullptr, nullptr, s.dt - off, s.t0 + off, q);
    }
  }
}

void EffectInstance::flush_sub_spawns(const CollisionQuery* q) {
  for (int depth = 0; depth < 4 && !pending_.empty(); ++depth) {
    std::vector<SubSpawn> take;
    take.swap(pending_);
    for (const auto& ss : take)
      for (uint32_t k = 0; k < ss.count && sub_budget_ > 0; ++k, --sub_budget_) spawn(size_t(ss.target), world_, ss.pos, ss.vel, 0.f, time_, q);
  }
  pending_.clear();
}

void EffectInstance::step(const Step& s, const CollisionQuery* q) {
  for (size_t ei = 0; ei < em_.size(); ++ei) {
    const EmitterDef& d = def_->emitters[ei];
    auto& ap = att_pos_[ei];
    ap.resize(d.attractors.size() * 3);
    for (size_t i = 0; i < d.attractors.size(); ++i) {
      if (d.local_space) for (int k = 0; k < 3; ++k) ap[3 * i + size_t(k)] = d.attractors[i].position[k];
      else xform_point(world_, d.attractors[i].position, &ap[3 * i]);
    }
    if (gpu()) {
      gpu_step_begin(ei, s);
      continue;
    }
    auto& v = em_[ei].p;
    for (size_t i = 0; i < v.size();) {
      if (advance(ei, v[i], s.dt, s.t0, q) == Fate::Died) {
        v[i] = v.back();
        v.pop_back();
      } else ++i;
    }
  }
  for (size_t ei = 0; ei < em_.size(); ++ei) emit(ei, s, q);
  flush_sub_spawns(q);
}

void EffectInstance::update(float dt, const Mat4& world, const CollisionQuery* q) {
  if (!(dt > 0.f)) {
    teleport(world);
    return;
  }
  prev_world_ = world_;
  world_ = world;
  for (int i = 0; i < 3; ++i) emitter_vel_[i] = (world_.m[12 + i] - prev_world_.m[12 + i]) / dt;
  sub_budget_ = 4096;
  float done = 0.f;
  const float eps = 1e-7f;
  int guard = 0;
  while (done < dt - eps && guard++ < 64) {
    if (def_->loop && time_ >= def_->duration - eps) {
      time_ = 0.f;
      for (auto& e : em_) std::fill(e.fired.begin(), e.fired.end(), 0u);
    }
    float seg = dt - done;
    if (def_->loop) seg = std::min(seg, def_->duration - time_);
    Step s{time_, seg, done / dt, (done + seg) / dt};
    step(s, q);
    time_ += seg;
    done += seg;
  }
}

void EffectInstance::burst(size_t emitter, uint32_t count) {
  if (emitter >= em_.size()) return;
  sub_budget_ = 4096;
  if (gpu()) {  // a zero-length step carries the spawns
    auto& ap = att_pos_[emitter];
    const EmitterDef& d = def_->emitters[emitter];
    ap.resize(d.attractors.size() * 3);
    for (size_t i = 0; i < d.attractors.size(); ++i) {
      if (d.local_space) for (int k = 0; k < 3; ++k) ap[3 * i + size_t(k)] = d.attractors[i].position[k];
      else xform_point(world_, d.attractors[i].position, &ap[3 * i]);
    }
    gpu_step_begin(emitter, Step{time_, 0.f, 1.f, 1.f});
  }
  for (uint32_t i = 0; i < count; ++i) spawn(emitter, world_, nullptr, nullptr, 0.f, time_, nullptr);
  flush_sub_spawns(nullptr);
}

}  // namespace ignis::vfx
