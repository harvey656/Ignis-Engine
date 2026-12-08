// CPU particle simulation: the reference implementation of an EffectDef.
//
// An EffectInstance runs one effect: it owns every emitter's live particles, advances them with update(dt) and records events (births, deaths,
// collisions). The simulation is deterministic for a given (effect, seed, sequence of update calls). Motion under constant acceleration and linear
// drag is integrated in closed form per step (exact for gravity + drag whatever dt is); turbulence, attractors and collisions are evaluated per
// sub-step of at most 1/60 s. Particles spawned inside a step are advanced only for the part of the step after their spawn time, so emission
// is smooth and independent of the frame rate.
//
// Coordinates: particles live in world space, or in the emitter's frame for local_space emitters (forces and the collision plane are then in that
// frame too; world collisions are not available there). Events always carry world-space positions.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "scene/transform.h"
#include "vfx/vfx.h"

namespace ignis::vfx {

struct Particle {
  float pos[3];
  float age;
  float vel[3];
  float life;
  float color[4];   // spawn colour (the colour-over-life gradient multiplies it at draw time)
  float size;       // spawn size
  float rot;        // radians
  float angvel;     // radians / s
  uint32_t id;      // spawn index within the emitter
  uint32_t hits;    // collisions so far
  float rnd;        // stable per-particle random in [0, 1)
};
static_assert(sizeof(Particle) == 72, "Particle layout is shared with the GPU simulation");

struct Event {
  EventKind kind;
  uint32_t emitter;
  float pos[3], vel[3];   // world space
  float speed;            // collisions: speed into the surface
  uint32_t id;            // particle id within its emitter
};

struct CollisionHit {
  float point[3], normal[3];
  float distance;
};
// What world collisions ask: the first surface along a ray (see PhysicsQuery in vfx_scene.h for the PhysicsWorld adapter).
class CollisionQuery {
public:
  virtual ~CollisionQuery() = default;
  virtual bool raycast(const float origin[3], const float dir[3], float max_distance, uint32_t mask, CollisionHit* hit) const = 0;
};

// The turbulence acceleration at world / local position `p` at time `t` (strength included). Exposed for tests and the GPU port.
void turbulence_accel(const Turbulence& turb, const float p[3], float t, float out[3]);
// Acceleration from the emitter's attractors at `p` (attractor positions given in the same space); `kill` is set when p is inside a kill radius.
void attractor_accel(const std::vector<Attractor>& list, const float* attractor_pos /* 3 floats per attractor */, const float p[3], float out[3], bool* kill);

class EffectInstance {
public:
  EffectInstance(std::shared_ptr<const EffectDef> def, uint64_t seed, const Mat4& world = Mat4{});

  // Advances the simulation. The emitter moves from its previous matrix to `world` during the step (spawn positions interpolate; the
  // movement gives emitters inherit_velocity and rate_over_distance). dt <= 0 only teleports.
  void update(float dt, const Mat4& world, const CollisionQuery* world_collisions = nullptr);
  void update(float dt, const CollisionQuery* world_collisions = nullptr) { update(dt, world_, world_collisions); }
  void teleport(const Mat4& world);  // moves without velocity / distance emission

  void play();                       // restart: clears the particles and the clock
  void stop() { stopped_ = true; }   // no more emission (live particles finish)
  bool stopped() const { return stopped_; }
  bool finished() const;             // emission over (stopped, or a non-looping effect past its duration) and no particle alive
  void burst(size_t emitter, uint32_t count);  // spawns now at the emitter's current position

  const EffectDef& def() const { return *def_; }
  const std::shared_ptr<const EffectDef>& def_ptr() const { return def_; }
  size_t emitter_count() const { return em_.size(); }
  const std::vector<Particle>& particles(size_t emitter) const { return em_[emitter].p; }
  uint32_t alive(size_t emitter) const { return uint32_t(em_[emitter].p.size()); }
  uint32_t alive() const;
  uint32_t spawned(size_t emitter) const { return em_[emitter].next_id; }
  uint32_t dropped(size_t emitter) const { return em_[emitter].dropped; }  // spawns refused because the emitter was full
  const Mat4& world() const { return world_; }
  float time() const { return time_; }

  std::vector<Event>& events() { return events_; }   // recorded since the last clear (per emitter's event_mask); the caller clears them
  void clear_events() { events_.clear(); }

  float rate_scale = 1.f;            // multiplies rate / rate_over_distance (the component's rate_scale)
  float tint[4] = {1.f, 1.f, 1.f, 1.f};  // multiplies the colours when drawn (read by the renderer)

private:
  struct Em {
    std::vector<Particle> p;
    uint64_t rng = 1;
    double rate_acc = 0.0, dist_acc = 0.0;
    uint32_t next_id = 0, dropped = 0;
    std::vector<uint32_t> fired;      // burst cycles fired so far
    std::vector<float> area_cdf;      // mesh shape
  };
  struct SubSpawn { int target; uint32_t count; float pos[3], vel[3]; };
  struct Step { float t0, dt, f0, f1; };  // effect time at the start, length, emitter-motion fraction at start / end

  void step(const Step& s, const CollisionQuery* q);
  void emit(size_t ei, const Step& s, const CollisionQuery* q);
  void spawn(size_t ei, const Mat4& m, const float* at_world, const float* extra_vel, float advance, float t_now, const CollisionQuery* q);
  void flush_sub_spawns(const CollisionQuery* q);
  void sample_shape(size_t ei, float pos[3], float dir[3]);
  enum class Fate { Alive, Died };
  Fate advance(size_t ei, Particle& p, float h, float t_now, const CollisionQuery* q);
  void record(EventKind k, size_t ei, const Particle& p, float speed);
  void to_world(size_t ei, const float p[3], float out[3]) const;
  float rnd(size_t ei);
  Mat4 matrix_at(float f) const;

  std::shared_ptr<const EffectDef> def_;
  std::vector<Em> em_;
  std::vector<Event> events_;
  Mat4 world_, prev_world_;
  float emitter_vel_[3] = {0, 0, 0};
  float time_ = 0.f;
  bool stopped_ = false;
  uint64_t seed_;
  uint32_t sub_budget_ = 0;
  std::vector<SubSpawn> pending_;
  std::vector<std::vector<float>> att_pos_;  // per emitter: attractor positions in the simulation space for the current step
};

}  // namespace ignis::vfx
