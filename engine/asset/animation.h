// glTF animation playback: samples a clip's translation / rotation / scale channels and writes them into the Transform of the
// entities that instantiate() created for the target nodes. Pure CPU, no rendering dependency.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "asset/gltf.h"
#include "scene/transform.h"

namespace ignis {

// Samples one sampler at time t (clamped to its first / last key): LINEAR (rotations: normalised slerp), STEP, CUBICSPLINE
// (Hermite, tangents scaled by the key interval). out receives sampler.comps floats; rotations come out normalised.
void sample_animation(const gltf::AnimSampler& s, float t, float* out);

// One clip bound to the entities of one instantiated asset.
class Animator {
 public:
  // `nodes` is what instantiate() returned (entity per glTF node index; invalid entries are skipped).
  Animator(std::shared_ptr<const gltf::Animation> clip, std::vector<Entity> nodes);

  const gltf::Animation& clip() const { return *clip_; }
  std::shared_ptr<const gltf::Animation> clip_ptr() const { return clip_; }
  float time = 0.f;     // seconds into the clip
  float speed = 1.f;    // playback rate (negative plays backwards)
  bool loop = true;
  bool playing = false;

  // Advances `time` by dt * speed while playing (wrapping when looping, stopping at the end otherwise) and applies the pose.
  void update(World& world, float dt);
  // Writes the pose at the current time into the target entities' Transforms (those without a Transform are skipped).
  void apply(World& world) const;

 private:
  std::shared_ptr<const gltf::Animation> clip_;
  std::vector<Entity> nodes_;
};

// The animators of a running application (one per clip per instantiated asset).
class AnimationSet {
 public:
  // Adds an animator for every clip of `asset` (shared, so the asset need not outlive the set); returns the index of the first.
  uint32_t add_asset(const gltf::Asset& asset, const std::vector<Entity>& nodes);
  size_t size() const { return animators_.size(); }
  Animator* get(uint32_t index) { return index < animators_.size() ? &animators_[index] : nullptr; }
  void update(World& world, float dt) { for (Animator& a : animators_) a.update(world, dt); }

 private:
  std::vector<Animator> animators_;
};

}  // namespace ignis
