// Particle effects in the ECS: the ParticleEmitter component, the effect library (.vfx cache) and the VfxSystem that runs one EffectInstance per
// emitter entity (plus fire-and-forget effects spawned from code or scripts).
//
// VfxSystem::update(dt) runs once per frame after physics and propagate_transforms(). It creates / restarts / stops instances from the component's
// flags, moves them with the entity's WorldMatrix, feeds world collisions from the PhysicsWorld, and hands the events they recorded to a callback.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include "core/ecs.h"
#include "physics/physics.h"
#include "scene/scene.h"
#include "scene/transform.h"
#include "vfx/sim.h"

namespace ignis::vfx {

// Scene files load omitted fields as the defaults below (typed scene defaults). Flags that the system consumes are cleared by it.
struct ParticleEmitter {
  char effect[128] = {};        // path of a .vfx file
  float time_scale = 1.f;       // 0.5 = slow motion
  float rate_scale = 1.f;       // multiplies every emitter's rate
  float tint[4] = {1.f, 1.f, 1.f, 1.f};  // multiplies the particle colours
  uint32_t seed = 0;            // 0 = derived from the entity
  uint32_t paused = 0;
  uint32_t no_autoplay = 0;     // 1: wait for `play`
  uint32_t play = 0;            // set to 1 to (re)start; cleared by the system
  uint32_t stop = 0;            // set to 1 to stop emitting (live particles finish); cleared by the system
  uint32_t burst = 0;           // set to N to spawn N particles now (from `burst_emitter`, or from every emitter); cleared by the system
  char burst_emitter[24] = {};
  uint32_t playing = 0;         // state: written by the system
  uint32_t alive = 0;           // state: live particles
};

struct VfxComponents { ComponentId emitter; };
VfxComponents register_vfx_components(World& world, SceneSchema& schema);

// Loads and caches `.vfx` files.
class VfxLibrary {
public:
  std::shared_ptr<const EffectDef> get(const std::string& path, std::string* err = nullptr);
  void add(const std::string& name, EffectDef def);   // code-defined effects (finalize()d here)
  void reload() { files_.clear(); }                   // edited files are read again by the next get() (running instances keep what they have)
private:
  std::unordered_map<std::string, std::shared_ptr<const EffectDef>> files_;
};

// World collisions through PhysicsWorld::raycast.
class PhysicsQuery : public CollisionQuery {
public:
  PhysicsQuery(PhysicsWorld& physics, World& world) : physics_(physics), world_(world) {}
  bool raycast(const float origin[3], const float dir[3], float max_distance, uint32_t mask, CollisionHit* hit) const override;
private:
  PhysicsWorld& physics_;
  World& world_;
};

using EffectHandle = uint32_t;  // fire-and-forget effects; 0 = none

class VfxSystem {
public:
  VfxSystem(World& world, VfxLibrary& library, PhysicsWorld* physics = nullptr);
  void update(float dt);

  // A fire-and-forget effect at a world matrix; it is removed once it has finished. Returns 0 (and sets last_error()) if the file cannot be loaded.
  EffectHandle spawn(const std::string& path, const Mat4& world, uint64_t seed = 0);
  EffectHandle spawn(const std::shared_ptr<const EffectDef>& def, const Mat4& world, uint64_t seed = 0);
  void move(EffectHandle h, const Mat4& world);       // moves a spawned effect during the next update() (its emitters inherit the velocity)
  void stop(EffectHandle h);                          // stops its emission; it is removed when the particles are gone
  void burst(EffectHandle h, const std::string& emitter, uint32_t count);
  bool alive(EffectHandle h) const { return oneshots_.count(h) != 0; }
  void clear();                                       // drops every instance (e.g. when the simulation stops)

  struct Item {
    EffectInstance* instance;
    Entity entity;                 // invalid for spawned effects
    EffectHandle handle;           // 0 for components
    const ParticleEmitter* comp;   // nullptr for spawned effects
  };
  void each(const std::function<void(const Item&)>& fn) const;   // every live instance (for rendering)
  EffectInstance* instance_of(Entity e) const;
  size_t instance_count() const { return states_.size() + oneshots_.size(); }
  uint32_t particle_count() const;

  // Called for every event the instances recorded this update (then the lists are cleared).
  std::function<void(const Item&, const Event&)> on_event;
  const std::string& last_error() const { return error_; }
  // World wind (m/s) at a point, for emitters with `wind` > 0; unset = still air. Called once per instance per update.
  std::function<void(const float pos[3], float out[3])> wind;
  bool collide_world = true;   // false: "world" collisions are ignored (no PhysicsWorld, or editing)

private:
  struct State {
    std::unique_ptr<EffectInstance> inst;
    std::string path;
    bool active = false;
    Entity entity;
  };
  struct OneShot {
    std::unique_ptr<EffectInstance> inst;
    Mat4 target;   // where the effect moves to during the next update (move())
  };
  World& world_;
  VfxLibrary& lib_;
  std::unique_ptr<PhysicsQuery> query_;
  std::unordered_map<uint64_t, State> states_;
  std::unordered_map<EffectHandle, OneShot> oneshots_;
  EffectHandle next_handle_ = 1;
  std::string error_;
};

// Plays the `sounds` hooks of the emitters from the events a VfxSystem records. Audio-agnostic: `play` is whatever starts a sound (the script host binds it to the
// audio engine). Install with `system.on_event = [&](auto& i, auto& e) { hooks.handle(i, e); }` and call tick(dt) once per update before the system's.
// A hook plays when its event kind matches, a collision is at least `min_speed` fast, `min_interval` seconds passed since it last played for this emitter of
// this instance, and a deterministic dice roll beats `probability`; at most `max_per_tick` sounds start per tick (a burst of collisions is not a wall of voices).
class SoundHooks {
public:
  std::function<void(const std::string& sound, const float pos[3], float volume_db)> play;
  uint32_t max_per_tick = 8;
  void tick(float dt) { clock_ += double(dt); started_ = 0; if (clock_ > prune_at_) prune(); }
  void handle(const VfxSystem::Item& item, const Event& ev);
  uint32_t played() const { return total_; }   // sounds started so far
private:
  void prune();
  std::unordered_map<uint64_t, double> last_;  // (instance, emitter, hook) -> time it last played
  double clock_ = 0.0, prune_at_ = 30.0;
  uint32_t started_ = 0, total_ = 0;
};

}  // namespace ignis::vfx
