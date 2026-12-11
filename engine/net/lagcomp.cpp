#include "net/lagcomp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

#include "scene/transform.h"

namespace ignis::net {

LagCompensator::LagCompensator(ReplicationServer& server, double history, double max_rewind) : server_(server), history_(history), max_rewind_(max_rewind) {
  shape_of = [](Entity) { return Shape{}; };
}

void LagCompensator::update() {
  const uint32_t tick = server_.tick();
  if (tick == last_tick_) return;
  last_tick_ = tick;
  Frame f;
  f.tick = tick;
  World& W = server_.world();
  W.each<NetIdentity, Transform>([&](Entity e, NetIdentity& id, Transform& t) {
    Sample s;
    s.net_id = id.net_id; s.e = e;
    std::memcpy(s.pos, t.position, 12);
    std::memcpy(s.rot, t.rotation, 16);
    if (id.net_id) f.s.push_back(s);
  });
  frames_.push_back(std::move(f));
  const uint32_t keep = uint32_t(std::ceil(history_ * server_.tick_rate()));
  while (!frames_.empty() && frames_.front().tick + keep < tick) frames_.pop_front();
}

double LagCompensator::clamp_tick(double view) const {
  const double cur = server_.tick();
  return std::clamp(view, cur - max_rewind_ * server_.tick_rate(), cur);
}

std::vector<LagCompensator::Sample> LagCompensator::at(double tick) const {
  if (frames_.empty()) return {};
  if (tick <= frames_.front().tick) return frames_.front().s;
  if (tick >= frames_.back().tick) return frames_.back().s;
  size_t hi = 1;
  while (hi < frames_.size() && frames_[hi].tick < tick) ++hi;
  const Frame& a = frames_[hi - 1];
  const Frame& b = frames_[hi];
  const float k = float((tick - a.tick) / double(b.tick - a.tick));
  std::unordered_map<uint32_t, const Sample*> prev;
  for (const Sample& s : a.s) prev[s.net_id] = &s;
  std::vector<Sample> out = b.s;
  for (Sample& s : out) {
    auto it = prev.find(s.net_id);
    if (it == prev.end()) continue;
    const Sample& p = *it->second;
    for (int i = 0; i < 3; ++i) s.pos[i] = p.pos[i] + (s.pos[i] - p.pos[i]) * k;
    float d = 0;
    for (int i = 0; i < 4; ++i) d += p.rot[i] * s.rot[i];
    const float sg = d < 0 ? -1.f : 1.f;
    float len = 0;
    for (int i = 0; i < 4; ++i) { s.rot[i] = p.rot[i] * (1 - k) + sg * s.rot[i] * k; len += s.rot[i] * s.rot[i]; }
    len = std::sqrt(len);
    if (len > 0) for (float& r : s.rot) r /= len;
  }
  return out;
}

namespace {
// Ray (unit direction) against the capsule with end centres pa, pb and radius r: nearest t >= 0 or -1.
float ray_capsule(const float* ro, const float* rd, const float* pa, const float* pb, float r) {
  auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
  float ba[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]}, oa[3] = {ro[0] - pa[0], ro[1] - pa[1], ro[2] - pa[2]};
  auto sphere = [&](const float* c) {
    const float oc[3] = {ro[0] - c[0], ro[1] - c[1], ro[2] - c[2]};
    const float b = dot(rd, oc), cc = dot(oc, oc) - r * r, h = b * b - cc;
    if (h < 0) return -1.f;
    const float t = -b - std::sqrt(h);
    return t >= 0 ? t : -1.f;
  };
  const float baba = dot(ba, ba), bard = dot(ba, rd), baoa = dot(ba, oa), rdoa = dot(rd, oa), oaoa = dot(oa, oa);
  const float a = baba - bard * bard;
  if (baba < 1e-9f || a < 1e-9f) {   // a sphere, or a ray along the axis
    const float t0 = sphere(pa), t1 = sphere(pb);
    if (t0 < 0) return t1;
    if (t1 < 0) return t0;
    return std::min(t0, t1);
  }
  const float b = baba * rdoa - baoa * bard;
  const float c = baba * oaoa - baoa * baoa - r * r * baba;
  const float h = b * b - a * c;
  if (h >= 0) {
    const float t = (-b - std::sqrt(h)) / a;
    const float y = baoa + t * bard;
    if (t >= 0 && y > 0 && y < baba) return t;
  }
  const float t0 = sphere(pa), t1 = sphere(pb);
  if (t0 < 0) return t1;
  if (t1 < 0) return t0;
  return std::min(t0, t1);
}
}  // namespace

LagCompensator::Hit LagCompensator::raycast(double tick, const float origin[3], const float dir[3], float max_distance, Entity ignore) const {
  Hit best;
  float d[3] = {dir[0], dir[1], dir[2]};
  const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (len < 1e-9f) return best;
  for (float& v : d) v /= len;
  for (const Sample& s : at(tick)) {
    if (s.e == ignore) continue;
    const Shape sh = shape_of ? shape_of(s.e) : Shape{};
    const float half = std::max(0.f, sh.half_height - sh.radius);
    const float pa[3] = {s.pos[0], s.pos[1] - half, s.pos[2]}, pb[3] = {s.pos[0], s.pos[1] + half, s.pos[2]};
    const float t = ray_capsule(origin, d, pa, pb, sh.radius);
    if (t < 0 || t > max_distance) continue;
    if (!best.hit || t < best.distance) {
      best.hit = true; best.net_id = s.net_id; best.entity = s.e; best.distance = t;
      for (int i = 0; i < 3; ++i) best.point[i] = origin[i] + d[i] * t;
    }
  }
  return best;
}

void LagCompensator::with_rewound(double tick, const std::function<void()>& fn) {
  World& W = server_.world();
  struct Saved { Entity e; float pos[3], rot[4]; };
  std::vector<Saved> saved;
  for (const Sample& s : at(tick)) {
    if (!W.alive(s.e)) continue;
    Transform* t = W.get<Transform>(s.e);
    if (!t) continue;
    Saved v{s.e, {}, {}};
    std::memcpy(v.pos, t->position, 12);
    std::memcpy(v.rot, t->rotation, 16);
    saved.push_back(v);
    std::memcpy(t->position, s.pos, 12);
    std::memcpy(t->rotation, s.rot, 16);
  }
  fn();
  for (const Saved& v : saved) {
    if (!W.alive(v.e)) continue;
    if (Transform* t = W.get<Transform>(v.e)) { std::memcpy(t->position, v.pos, 12); std::memcpy(t->rotation, v.rot, 16); }
  }
}

}  // namespace ignis::net
