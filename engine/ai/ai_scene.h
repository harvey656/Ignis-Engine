// Game AI in the ECS: AIAgent runs a behaviour tree / state machine from an AI document, AIPerception gives it eyes and ears, AITarget marks what can be perceived.
//
//   AIAgent       `file` (.ignisai JSON document) + `tree` (name in it); ticks every `interval` seconds (0 = every frame). Outputs: `status` of the last tick.
//   AIPerception  sight (range, cone angle, eye height, line of sight through physics colliders), a near radius that ignores the cone, hearing (range) and memory (seconds the
//                 last known position is kept). It writes the agent's blackboard every tick: self, self_pos, visible, has_target, target, target_pos, target_dist, since_seen,
//                 heard, heard_pos, nav_state. Only entities with an AITarget are seen; its `team` bit must be in `target_mask`.
//   AITarget      what is perceived: `team` bit, `visibility` (multiplier on sight range, < 1 sneaks), `noise` (hearing radius of its constant noise, 0 = silent), `height`
//                 (aim point above its origin).
//
// Built-in actions for trees (more come from scripts): move_to {key | to, range}, stop, face {key | to, speed, tolerance}, pick_point {key, radius, around}, patrol_next {prefix,
// key}, set_speed {value}, emit_sound {loudness}, log {text}. See docs/AI.md.
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "ai/ai.h"
#include "core/ecs.h"
#include "nav/nav_scene.h"
#include "physics/physics.h"
#include "scene/scene.h"

namespace ignis::ai {

struct AIAgent {
  char file[128] = {};
  char tree[64] = {};
  uint32_t enabled = 1;
  float interval = 0;
  uint32_t seed = 0;
  uint32_t status = 0;        // Status of the last tick (0 failure, 1 success, 2 running)
  uint32_t ticks = 0;
};

struct AIPerception {
  float sight_range = 20.f, sight_angle = 110.f, eye_height = 1.6f, near_range = 1.5f;
  float hearing_range = 20.f, memory = 5.f, hear_hold = 1.f, interval = 0.1f;
  uint32_t target_mask = 0xFFFFFFFFu, occluder_mask = 0xFFFFFFFFu;
  // outputs
  Entity target;
  uint32_t visible = 0, heard = 0;
  float last_seen[3] = {0, 0, 0}, last_heard[3] = {0, 0, 0};
  float since_seen = -1.f, since_heard = -1.f, distance = 0.f;
};

struct AITarget {
  uint32_t team = 1;
  float visibility = 1.f, noise = 0.f, height = 1.f;
};

struct AIComponents { ComponentId agent, perception, target; };
AIComponents register_ai_components(World& world, SceneSchema& schema);

struct AIInputs {
  nav::NavSystem* nav = nullptr;
  PhysicsWorld* physics = nullptr;
};

class AISystem {
 public:
  explicit AISystem(const AIComponents& c);

  // Once per frame after propagate_transforms and before NavSystem::update (the agents' destinations are read by the nav update of the same frame).
  void update(World& world, float dt, const AIInputs& in);

  // Documents: `path` is what AIAgent.file holds. Loaded lazily from `base_dir()/path` (then the path as given); `set_document` installs one without a file.
  bool load_document(const std::string& path, std::string* error = nullptr);
  void set_document(const std::string& path, Document doc);
  Document* document(const std::string& path);
  void set_base_dir(const std::string& dir) { base_dir_ = dir; }
  const std::string& base_dir() const { return base_dir_; }

  ActionRegistry& actions() { return actions_; }
  // Script bridge for actions this system does not know (called with the agent's entity key).
  void set_fallback(ActionFn fn) { actions_.set_fallback(std::move(fn)); }

  // A noise at a place: perceivers within min(loudness, their hearing_range) hear it (the source, if an entity, never hears itself).
  void emit_sound(const float pos[3], float loudness, Entity source = Entity{});

  Blackboard* blackboard(Entity e);
  const Runner* runner(Entity e) const;
  // Drop every runtime state (the editor calls it when a simulation starts or stops).
  void forget();
  std::vector<std::string> log;       // messages of the `log` action and load problems, newest last (capped)
  uint32_t agent_count() const { return uint32_t(rt_.size()); }

  static uint64_t key_of(Entity e) { return (uint64_t(e.index) << 32) | e.generation; }
  static Entity entity_of(uint64_t k) { return Entity{uint32_t(k >> 32), uint32_t(k & 0xFFFFFFFFu)}; }

 private:
  struct AgentRt {
    Runner runner;
    Blackboard bb;
    const Tree* tree = nullptr;
    std::string tree_name, file;
    uint32_t doc_generation = 0;
    float acc = 0, perception_acc = 0;
    uint32_t seen = 0;
    double last_perceive = -1;
  };
  struct Sound { float pos[3]; float loudness; uint64_t source; double time; };
  struct Doc { Document doc; uint32_t generation = 0; bool tried = false; std::string error; };

  AIComponents comp_;
  World* world_ = nullptr;
  AIInputs in_;
  std::string base_dir_;
  std::map<std::string, Doc> docs_;
  std::unordered_map<uint64_t, AgentRt> rt_;
  std::vector<Sound> sounds_;
  ActionRegistry actions_;
  double time_ = 0;
  uint32_t frame_ = 0;

  void install_actions();
  void perceive(World& world, Entity e, AIPerception& p, AgentRt& rt, float dt);
  void note(const std::string& s);
  Doc* doc_for(const std::string& path);
};

}  // namespace ignis::ai
