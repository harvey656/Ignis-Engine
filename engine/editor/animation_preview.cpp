#include "editor/animation_preview.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "asset/gltf.h"
#include "asset/import_settings.h"

namespace ignis::editor {

void AnimationPreview::sync() {
  if (started_ && !doc_.locked()) {
    started_ = false;
    playing_ = false;
    animators_.clear();
    clip_ = -1;
    time_ = 0.f;
  }
}

const std::vector<AnimationPreview::Clip>& AnimationPreview::clips() {
  sync();
  std::vector<std::string> paths;
  for (const auto& a : doc_.imported()) paths.push_back(a.path);
  if (paths == clip_paths_) return clips_;
  clip_paths_ = paths;
  clips_.clear();
  anims_.clear();
  for (size_t a = 0; a < doc_.imported().size(); ++a) {
    gltf::Asset ga;
    try {
      ga = load_model(doc_.imported()[a].path);
    } catch (...) {
      continue;
    }
    const std::string stem = std::filesystem::path(doc_.imported()[a].path).stem().string();
    for (size_t i = 0; i < ga.animations.size(); ++i) {
      Clip c;
      c.asset = a;
      c.index = i;
      c.duration = ga.animations[i].duration;
      c.label = stem + ": " + (ga.animations[i].name.empty() ? "Animation " + std::to_string(i) : ga.animations[i].name);
      clips_.push_back(std::move(c));
      anims_.push_back(std::make_shared<const gltf::Animation>(ga.animations[i]));
    }
  }
  return clips_;
}

float AnimationPreview::duration() const { return clip_ >= 0 && size_t(clip_) < clips_.size() ? clips_[size_t(clip_)].duration : 0.f; }

bool AnimationPreview::begin() {
  sync();
  if (!available()) return false;
  if (!started_) {
    doc_.begin_simulation(true);
    started_ = true;
  }
  return true;
}

void AnimationPreview::stop() {
  sync();
  if (!started_) return;
  started_ = false;
  playing_ = false;
  animators_.clear();
  clip_ = -1;
  time_ = 0.f;
  doc_.end_simulation();
}

void AnimationPreview::rebuild() {
  animators_.clear();
  if (clip_ < 0 || size_t(clip_) >= clips_.size()) return;
  const Clip& c = clips_[size_t(clip_)];
  // One node table per instance: the entities of one import hang under one (untagged) parent.
  std::map<uint64_t, std::vector<Entity>> groups;
  World& w = doc_.world;
  w.each<GltfNode>([&](Entity e, GltfNode& g) {
    if (g.asset != c.asset || g.node < 0) return;
    Entity top = e;
    for (;;) {
      const Parent* p = w.get<Parent>(top);
      if (!p || !p->entity.valid() || !w.alive(p->entity)) break;
      top = p->entity;
      if (!w.get<GltfNode>(top)) break;
    }
    auto& v = groups[doc_.uid_of(top)];
    if (v.size() <= size_t(g.node)) v.resize(size_t(g.node) + 1);
    v[size_t(g.node)] = e;
  });
  for (auto& kv : groups) {
    Animator an(anims_[size_t(clip_)], std::move(kv.second));
    an.loop = loop_;
    animators_.push_back(std::move(an));
  }
}

bool AnimationPreview::select(int clip_index) {
  clips();
  if (clip_index < 0 || size_t(clip_index) >= clips_.size() || !begin()) return false;
  clip_ = clip_index;
  time_ = 0.f;
  playing_ = false;
  rebuild();
  apply();
  return true;
}

void AnimationPreview::play(bool on) {
  if (clip_ < 0) return;
  if (on && !loop_ && time_ >= duration()) time_ = 0.f;
  playing_ = on;
}

void AnimationPreview::set_loop(bool on) {
  loop_ = on;
  for (Animator& a : animators_) a.loop = on;
}

void AnimationPreview::apply() {
  for (Animator& a : animators_) {
    a.time = time_;
    a.apply(doc_.world);
  }
  doc_.update();
}

void AnimationPreview::seek(float t) {
  sync();
  if (clip_ < 0 || !started_) return;
  time_ = std::min(std::max(t, 0.f), duration());
  apply();
}

void AnimationPreview::tick(float dt) {
  sync();
  if (!playing_ || clip_ < 0 || !started_) return;
  const float d = duration();
  time_ += dt * speed_;
  if (d <= 0.f) {
    time_ = 0.f;
  } else if (loop_) {
    time_ = std::fmod(time_, d);
    if (time_ < 0.f) time_ += d;
  } else if (time_ >= d) {
    time_ = d;
    playing_ = false;
  } else if (time_ < 0.f) {
    time_ = 0.f;
    playing_ = false;
  }
  apply();
}

bool AnimationPreview::set_morph(uint64_t uid, size_t target, float w) {
  if (!available()) return false;
  const Entity e0 = doc_.find(uid);
  if (!e0.valid()) return false;
  const MorphWeights* mw0 = doc_.world.get<MorphWeights>(e0);
  if (!mw0 || target >= mw0->count || target >= kMaxMorphTargets) return false;
  if (!begin()) return false;
  MorphWeights* m = doc_.world.get<MorphWeights>(doc_.find(uid));
  if (!m) return false;
  m->w[target] = w;
  return true;
}

}  // namespace ignis::editor
