// Rigid-body physics: boxes and spheres, impulse-based sequential-impulse solver with warm starting and Coulomb friction.
//
//   Collider   shape + size + local offset. Sizes are in the entity's local units and are multiplied by its Transform scale
//              (box: half extents, so the unit cube primitive is {0.5,0.5,0.5}; sphere: radius in size[0], times the largest
//              scale component). No RigidBody => a static collider.
//   RigidBody  type (static / dynamic / kinematic), mass, material (restitution, friction), damping, and the velocities.
//
// The Transform of a body entity is the single source of truth: PhysicsWorld reads it every update (so teleporting works) and
// writes it back for dynamic and kinematic bodies. Bodies are treated as world-space roots (do not parent them). Kinematic bodies are
// moved by their own velocities (or by you) and push dynamic ones around without being pushed back. Fixed-step simulation with an
// accumulator; no sleeping, joints or continuous collision detection (fast thin objects can tunnel).
// Shapes are placed with their centre at the collider offset, which is also the centre of mass.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "scene/transform.h"

namespace ignis {

enum class BodyType : uint32_t { Static = 0, Dynamic = 1, Kinematic = 2 };
enum class ColliderShape : uint32_t { Box = 0, Sphere = 1 };

struct RigidBody {
  uint32_t type = uint32_t(BodyType::Dynamic);
  float mass = 1.f;  // dynamic only
  float restitution = 0.2f;
  float friction = 0.5f;
  float linear_damping = 0.01f;   // fraction of velocity lost per second
  float angular_damping = 0.05f;
  float linear_velocity[3] = {0, 0, 0};
  float angular_velocity[3] = {0, 0, 0};  // radians per second, world axes
};

struct Collider {
  uint32_t shape = uint32_t(ColliderShape::Box);
  float size[3] = {0.5f, 0.5f, 0.5f};
  float offset[3] = {0, 0, 0};  // local, before scale
};

struct PhysicsSettings {
  float gravity[3] = {0, -9.81f, 0};
  float fixed_dt = 1.f / 120.f;
  int max_steps = 8;     // per update(); the rest of the time is dropped
  int iterations = 12;   // solver iterations per step
};

struct ContactEvent {  // one per touching pair and step, strongest contact point
  Entity a, b;
  float point[3];
  float normal[3];  // from a to b
  float depth;
  float impulse;    // accumulated normal impulse of the pair's contacts
};

struct RayHit {
  Entity entity;
  float distance = 0;
  float point[3] = {0, 0, 0};
  float normal[3] = {0, 0, 0};
};

class PhysicsWorld {
public:
  PhysicsSettings settings;

  // Advances the simulation by `dt` seconds of real time (fixed sub-steps).
  void update(World& world, float dt);
  // One fixed step of exactly `dt` seconds (tests and stepping tools).
  void step(World& world, float dt);

  // Contacts of the most recent update().
  const std::vector<ContactEvent>& contacts() const { return events_; }

  // Closest collider hit by a ray (direction need not be normalised). Works on the current Transforms.
  bool raycast(World& world, const float origin[3], const float dir[3], float max_distance, RayHit* hit) const;

private:
  struct PairImpulses { float p[4][3]; float pos[4][3]; int count = 0; };
  std::unordered_map<uint64_t, PairImpulses> prev_;
  std::vector<ContactEvent> events_;
  float accumulator_ = 0;
  void run(World& world, float dt, int steps);  // gathers the bodies once, runs `steps` fixed steps, writes back
};

// Instant velocity change from an impulse (N·s) at the centre of mass; no-op for non-dynamic bodies.
void apply_impulse(World& world, Entity e, const float impulse[3]);

}  // namespace ignis
