#include "asset/animation.h"

#include <algorithm>
#include <cmath>

namespace ignis {

namespace {

void normalize4(float* q) {
  const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  if (n > 1e-12f) for (int i = 0; i < 4; ++i) q[i] /= n;
  else { q[0] = q[1] = q[2] = 0.f; q[3] = 1.f; }
}

void slerp(const float* a, const float* b, float t, float* out) {
  float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  float bb[4] = {b[0], b[1], b[2], b[3]};
  if (d < 0.f) { d = -d; for (float& v : bb) v = -v; }  // shortest arc
  float wa, wb;
  if (d > 0.9995f) { wa = 1.f - t; wb = t; }             // nearly parallel: lerp + normalise
  else {
    const float th = std::acos(d), sn = std::sin(th);
    wa = std::sin((1.f - t) * th) / sn;
    wb = std::sin(t * th) / sn;
  }
  for (int i = 0; i < 4; ++i) out[i] = wa * a[i] + wb * bb[i];
  normalize4(out);
}

}  // namespace

void sample_animation(const gltf::AnimSampler& s, float t, float* out) {
  const int c = s.comps;
  const bool quat = c == 4 && !s.weights;  // only rotations are quaternions (a 4-target weights sampler is four plain numbers)
  const size_t n = s.times.size();
  const bool cubic = s.interp == gltf::AnimInterp::CubicSpline;
  const size_t stride = size_t(c) * (cubic ? 3 : 1);
  auto value = [&](size_t k) { return &s.values[k * stride + (cubic ? size_t(c) : 0)]; };  // the key's value (middle of a cubic triple)
  if (n == 0) { for (int i = 0; i < c; ++i) out[i] = 0.f; if (quat) out[3] = 1.f; return; }
  if (t <= s.times.front() || n == 1) { std::copy(value(0), value(0) + c, out); if (quat) normalize4(out); return; }
  if (t >= s.times.back()) { std::copy(value(n - 1), value(n - 1) + c, out); if (quat) normalize4(out); return; }
  // first key strictly after t
  const size_t hi = size_t(std::upper_bound(s.times.begin(), s.times.end(), t) - s.times.begin());
  const size_t lo = hi - 1;
  const float dt = s.times[hi] - s.times[lo];
  const float u = (t - s.times[lo]) / dt;
  if (s.interp == gltf::AnimInterp::Step) { std::copy(value(lo), value(lo) + c, out); }
  else if (!cubic) {
    if (quat) slerp(value(lo), value(hi), u, out);
    else for (int i = 0; i < c; ++i) out[i] = value(lo)[i] + (value(hi)[i] - value(lo)[i]) * u;
  } else {
    const float* v0 = value(lo);
    const float* b0 = v0 + c;                       // out-tangent of the lower key
    const float* a1 = value(hi) - c;                // in-tangent of the upper key
    const float* v1 = value(hi);
    const float u2 = u * u, u3 = u2 * u;
    const float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
    for (int i = 0; i < c; ++i) out[i] = h00 * v0[i] + h10 * dt * b0[i] + h01 * v1[i] + h11 * dt * a1[i];
  }
  if (quat) normalize4(out);
}

Animator::Animator(std::shared_ptr<const gltf::Animation> clip, std::vector<Entity> nodes) : clip_(std::move(clip)), nodes_(std::move(nodes)) {}

void Animator::update(World& world, float dt) {
  if (!playing) return;
  const float d = clip_->duration;
  time += dt * speed;
  if (d <= 0.f) { time = 0.f; }
  else if (loop) { time = std::fmod(time, d); if (time < 0.f) time += d; }
  else if (time >= d) { time = d; playing = false; }
  else if (time <= 0.f) { time = 0.f; if (speed < 0.f) playing = false; }
  apply(world);
}

void Animator::apply(World& world) const {
  for (const gltf::AnimChannel& ch : clip_->channels) {
    if (ch.node < 0 || size_t(ch.node) >= nodes_.size() || !nodes_[size_t(ch.node)].valid() || !world.alive(nodes_[size_t(ch.node)])) continue;
    Transform* tr = world.get<Transform>(nodes_[size_t(ch.node)]);
    if (!tr) continue;
    if (ch.path == gltf::AnimPath::Weights) {
      MorphWeights* mw = world.get<MorphWeights>(nodes_[size_t(ch.node)]);
      if (!mw) continue;
      const gltf::AnimSampler& sm = clip_->samplers[size_t(ch.sampler)];
      float v[kMaxMorphTargets] = {};
      std::vector<float> big;  // (a sampler with more targets than a MorphWeights holds: the extra ones are dropped)
      const size_t n = std::min<size_t>(size_t(sm.comps), kMaxMorphTargets);
      if (size_t(sm.comps) <= kMaxMorphTargets) sample_animation(sm, time, v);
      else { big.resize(size_t(sm.comps)); sample_animation(sm, time, big.data()); std::copy(big.begin(), big.begin() + std::ptrdiff_t(n), v); }
      mw->count = uint32_t(n);
      std::copy(v, v + n, mw->w);
      continue;
    }
    float v[4];
    sample_animation(clip_->samplers[size_t(ch.sampler)], time, v);
    switch (ch.path) {
      case gltf::AnimPath::Weights: break;
      case gltf::AnimPath::Translation: std::copy(v, v + 3, tr->position); break;
      case gltf::AnimPath::Rotation: std::copy(v, v + 4, tr->rotation); break;
      case gltf::AnimPath::Scale: std::copy(v, v + 3, tr->scale); break;
    }
  }
}

uint32_t AnimationSet::add_asset(const gltf::Asset& asset, const std::vector<Entity>& nodes) {
  const uint32_t first = uint32_t(animators_.size());
  for (const gltf::Animation& a : asset.animations) animators_.emplace_back(std::make_shared<const gltf::Animation>(a), nodes);
  return first;
}

}  // namespace ignis
