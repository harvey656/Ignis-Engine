// Inverse kinematics on entity hierarchies: a two-bone solver (arm / leg: root -> mid -> end reaches a target, the bend steered by a pole point) and a look-at solver (one joint
// turns an axis toward a target). They work in world space on the current WorldMatrix values (run propagate_transforms first) and write the joints' local Transforms; scale is
// assumed uniform along the chain. IkSystem keeps constraints between frames: apply() it after the animation has posed the rig and before rendering, so the IK corrects the pose.
#pragma once
#include <cstdint>
#include <vector>

#include "core/ecs.h"
#include "scene/transform.h"

namespace ignis {

struct TwoBoneIk {
  Entity root, mid, end;        // mid must be a descendant of root and end of mid (the usual parent chain, other joints in between are fine)
  float target[3] = {0, 0, 0};  // world space: where `end` should be
  float pole[3] = {0, 0, 0};    // world space: the mid joint bends toward this point (knee / elbow target); ignored unless use_pole
  bool use_pole = false;        // false: keep the current bend direction
  float weight = 1.f;           // 0 = the animated pose, 1 = solved
};
// Moves `end` onto the target (as near as the bones reach: an out-of-reach target stretches the chain straight toward it). False if the chain is invalid or degenerate.
bool solve_two_bone_ik(World& world, const TwoBoneIk& ik);

struct LookAtIk {
  Entity joint;
  float target[3] = {0, 0, 0};   // world space
  float axis[3] = {0, 0, -1};    // the joint's local axis that should point at the target (-Z is a camera's forward)
  float weight = 1.f;
  float max_angle = 0.f;         // radians: the most the joint is turned away from the animated pose (0 = unlimited)
};
bool solve_look_at_ik(World& world, const LookAtIk& ik);

class IkSystem {
 public:
  // Handles are non-zero and never reused. Entities are checked on every apply: constraints whose entities died are dropped.
  uint32_t add(const TwoBoneIk& ik);
  uint32_t add(const LookAtIk& ik);
  // target (always), pole (nullptr = unchanged, else also switches the pole on) and weight (< 0 = unchanged). False for an unknown handle.
  bool set_target(uint32_t handle, const float target[3], const float* pole = nullptr, float weight = -1.f);
  bool remove(uint32_t handle);
  size_t size() const { return two_.size() + look_.size(); }
  // propagate_transforms, then every constraint in the order added (each followed by a propagation so the next one sees the corrected pose).
  void apply(World& world);
  void clear() { two_.clear(); look_.clear(); }

 private:
  struct Two { uint32_t id; TwoBoneIk ik; };
  struct Look { uint32_t id; LookAtIk ik; };
  std::vector<Two> two_;
  std::vector<Look> look_;
  uint32_t next_ = 1;
};

}  // namespace ignis
