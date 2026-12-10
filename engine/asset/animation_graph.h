// Animation blending and state machines on top of glTF clips (asset/animation.h).
//
// PoseBlender mixes any number of weighted clip samples: per node and per channel (translation / rotation / scale) the
// contributions of the clips that animate it are averaged by weight (rotations: sign-aligned weighted nlerp), so a clip that only
// animates some nodes (a waving arm) overrides just those and leaves the rest to the other clips. Channels no clip touches are left
// alone entirely (scripts may move them), and a node that is touched falls back to the rig's rest pose only through the weights.
//
// AnimationController is a small state machine: states play clips, transitions fire on parameter conditions (float / bool /
// trigger) and an optional exit time, and crossfade between the two states over a duration. Graphs load from JSON
// (load_animation_graph) or are built in code.
#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "asset/animation.h"

namespace ignis {

// The entities an animated asset drives, with their rest transforms (the glTF node TRS) for reference.
struct Rig {
  std::vector<Entity> nodes;     // entity per glTF node index (invalid = not instantiated)
  std::vector<Transform> rest;   // rest transform per glTF node index
};
Rig make_rig(const gltf::Asset& asset, const std::vector<Entity>& nodes);

enum PoseMask : uint8_t { kPoseTranslation = 1, kPoseRotation = 2, kPoseScale = 4 };

class PoseBlender {
 public:
  explicit PoseBlender(size_t node_count);
  // Samples `clip` at `time` (seconds) and accumulates it with `weight` (> 0; zero or negative weights are ignored).
  void add(const gltf::Animation& clip, float time, float weight);
  // The blended transform of every node and which channels (PoseMask) were animated by at least one clip.
  void resolve(std::vector<Transform>* pose, std::vector<uint8_t>* mask) const;
  // Writes the animated channels of the resolved pose into the rig's entities.
  void apply(World& world, const Rig& rig) const;

 private:
  struct Acc {
    float tw = 0, rw = 0, sw = 0;
    float t[3] = {0, 0, 0}, r[4] = {0, 0, 0, 0}, s[3] = {0, 0, 0};
  };
  std::vector<Acc> acc_;
};

enum class CondOp : uint8_t { Greater, GreaterEq, Less, LessEq, Equal, NotEqual, IsTrue, IsFalse, Trigger };
struct AnimCondition {
  std::string param;
  CondOp op = CondOp::IsTrue;
  float value = 0.f;  // comparison operand for the numeric ops
};

// A blend tree: the state plays several clips at once, weighted by one or two parameters. Their playback is phase-locked (all clips run through their own length in the
// same time: the state's duration is the weight-averaged clip duration), so walking and running legs stay in step while the speed parameter slides.
struct BlendPoint {
  int clip = -1;
  float pos[2] = {0.f, 0.f};   // where in parameter space the clip is at full weight
};
struct AnimState {
  std::string name;
  int clip = -1;      // index into the controller's clip list (-1 for a blend tree)
  bool loop = true;
  float speed = 1.f;
  // Blend tree (blend_dims 1 or 2): the parameters that position the sample, and the clips. 1D: linear between the two neighbouring points (clamped outside the range).
  // 2D: inverse-distance weights (exactly one clip at a point's position).
  int blend_dims = 0;
  std::string blend_param[2];
  std::vector<BlendPoint> blend;
};

// The weights a blend tree gives its points at parameter value(s) `x` (x[1] ignored for 1D). Weights are >= 0 and sum to 1 (empty for no points).
std::vector<float> blend_tree_weights(int dims, const std::vector<BlendPoint>& points, const float x[2]);

struct AnimTransition {
  int from = -1;         // state index; -1 = from any state
  int to = -1;
  float duration = 0.2f; // crossfade length in seconds (0 = switch immediately)
  bool has_exit_time = false;
  float exit_time = 1.f; // normalised time of the source state (1 = its clip's end) that must have passed
  std::vector<AnimCondition> conditions;  // all must hold (no conditions + no exit time = fires immediately)
};

class AnimationController {
 public:
  AnimationController(Rig rig, std::vector<std::shared_ptr<const gltf::Animation>> clips);

  // ---- definition ----
  int add_state(const std::string& name, int clip, bool loop = true, float speed = 1.f);  // returns the state index
  // A blend-tree state (see BlendPoint): `dims` 1 or 2 with the parameter names; returns the state index, or -1 for no points / bad clip indices.
  int add_blend_state(const std::string& name, int dims, const std::string& param_x, const std::string& param_y, std::vector<BlendPoint> points, bool loop = true, float speed = 1.f);
  void add_transition(AnimTransition t);
  int state_index(const std::string& name) const;   // -1 if unknown
  int clip_index(const std::string& name) const;    // by clip name, -1 if unknown
  size_t state_count() const { return states_.size(); }
  const AnimState& state(int i) const { return states_[size_t(i)]; }
  size_t clip_count() const { return clips_.size(); }
  const gltf::Animation& clip(int i) const { return *clips_[size_t(i)]; }
  void declare_parameter(const std::string& name, float initial = 0.f);  // parameters may also be created implicitly by set_*

  // ---- parameters (floats; bools are 0 / 1; triggers stay set until a transition consumes them) ----
  void set_float(const std::string& name, float v);
  void set_bool(const std::string& name, bool v) { set_float(name, v ? 1.f : 0.f); }
  void trigger(const std::string& name) { set_float(name, 1.f); }
  float get_float(const std::string& name) const;

  // ---- playback ----
  void start(int state);                     // enter `state` immediately (no fade), time 0; no-op for a bad index
  bool crossfade(int state, float duration); // fade to `state` now (an ongoing fade is completed first); false for a bad index
  int current_state() const { return current_; }          // -1 before start()
  int next_state() const { return next_; }                // the state being faded to, or -1
  float fade_progress() const { return next_ < 0 ? 0.f : (fade_len_ > 0.f ? fade_t_ / fade_len_ : 1.f); }
  float state_time() const { return current_ >= 0 && states_[size_t(current_)].blend_dims > 0 ? cur_time_ * duration_of(current_) : cur_time_; }   // seconds in the current state (looping states wrap)
  bool enabled = true;                       // false: update() does nothing

  // Advances time, evaluates transitions, blends and writes the pose into the rig's entities.
  void update(World& world, float dt);
  // The blend that update() would apply, without advancing (for tests and tools).
  void evaluate(PoseBlender* out) const;

 private:
  bool conditions_hold(const AnimTransition& t) const;
  void consume_triggers(const AnimTransition& t);
  void advance(int state, float* time, float* elapsed, float dt) const;
  float duration_of(int state) const;
  float start_time_of(int state) const;

  Rig rig_;
  std::vector<std::shared_ptr<const gltf::Animation>> clips_;
  std::vector<AnimState> states_;
  std::vector<AnimTransition> transitions_;
  std::unordered_map<std::string, float> params_;
  int current_ = -1, next_ = -1;
  float cur_time_ = 0.f, cur_elapsed_ = 0.f;  // time wraps for looping states; elapsed does not (exit times)
  float next_time_ = 0.f, next_elapsed_ = 0.f;
  float fade_t_ = 0.f, fade_len_ = 0.f;
};

// Loads states, transitions and parameters from JSON into `ctl` (which may already hold states; indices continue). Format:
//   { "parameters": {"speed": 0, "grounded": true},
//     "states": [ {"name": "idle", "clip": "Idle" | 0, "loop": true, "speed": 1.0}, ... ],
//     "default": "idle",
//     "transitions": [ {"from": "idle" | "*", "to": "run", "duration": 0.25, "exit_time": 0.9,
//   A state may be a blend tree instead of a single clip:  {"name": "move", "blend": {"param": "speed", "points": [{"clip": "idle", "at": 0}, {"clip": "walk", "at": 1.5}, {"clip": "run", "at": 4}]}}
//   or 2D: {"blend": {"params": ["x", "z"], "points": [{"clip": "fwd", "at": [0, 1]}, {"clip": "left", "at": [-1, 0]}, ...]}}.
//                       "conditions": [ {"param": "speed", "greater": 0.1}, {"param": "jump", "trigger": true},
//                                       {"param": "grounded", "is": true} ]} ] }
// Numeric condition keys: greater, greater_equal, less, less_equal, equal, not_equal. Clips are named by the glTF animation name or
// index. Throws std::runtime_error with a readable message on any problem (the controller may be partially filled then).
void load_animation_graph(AnimationController& ctl, const std::string& json_text);

}  // namespace ignis
