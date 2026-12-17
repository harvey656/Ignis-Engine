// Rigid-body physics: boxes and spheres, impulse-based sequential-impulse solver with warm starting and Coulomb friction.
//
//   Collider   shape + size + local offset. Sizes are in the entity's local units and are multiplied by its Transform scale
//              (box: half extents, so the unit cube primitive is {0.5,0.5,0.5}; sphere: radius in size[0], times the largest
//              scale component; capsule: radius in size[0] (times the larger of the x / z scales) and the half length of its
//              cylindrical part in size[1] (times the y scale), axis = local Y; mesh: a triangle mesh registered with
//              PhysicsWorld::add_mesh, `mesh` = its id, scaled by the full Transform scale; hull: a convex hull registered with
//              PhysicsWorld::add_hull, `mesh` = its id, scaled by the full Transform scale). No RigidBody => a static collider.
//              Mesh colliders are immovable (static); dynamic bodies collide with them but a mesh cannot be dynamic.
//   RigidBody  type (static / dynamic / kinematic), mass, material (restitution, friction), damping, and the velocities.
//
//   Joint      lives on its own entity and ties two bodies (or one body and the world) together: ball-socket, hinge (limits,
//              motor), distance (rigid or spring) and fixed joints, optionally breakable. Both endpoints need Transform + Collider
//              (+ RigidBody); an invalid `a` or `b` means "the world" (anchors / axes are then world-space).
//
// Sleeping: islands of dynamic bodies (linked by contacts and joints) that stay slow for `sleep_time` seconds are frozen and cost
// almost nothing; they wake when an active body touches them, when a partner moves, disappears or is teleported, when you change their
// Transform or velocity, or via PhysicsWorld::wake.
//
// The Transform of a body entity is the single source of truth: PhysicsWorld reads it every update (so teleporting works) and
// writes it back for dynamic and kinematic bodies. Bodies are treated as world-space roots (do not parent them). Kinematic bodies are
// moved by their own velocities (or by you) and push dynamic ones around without being pushed back. Fixed-step simulation with an
// accumulator. Bodies flagged `ccd` cannot tunnel through thin geometry; others can if they move farther than their size in one step.
// Shapes are placed with their centre at the collider offset, which is also the centre of mass.
// (Joint anchors are relative to the entity's origin, in its local axes.)
#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "scene/transform.h"

namespace ignis {

enum class BodyType : uint32_t { Static = 0, Dynamic = 1, Kinematic = 2 };
enum class ColliderShape : uint32_t { Box = 0, Sphere = 1, Capsule = 2, Mesh = 3, Hull = 4, Compound = 5 };

struct RigidBody {
  uint32_t type = uint32_t(BodyType::Dynamic);
  float mass = 1.f;  // dynamic only
  float restitution = 0.2f;
  float friction = 0.5f;
  float linear_damping = 0.01f;   // fraction of velocity lost per second
  float angular_damping = 0.05f;
  float rolling_resistance = 0;   // metres: resists rolling / pivoting in contacts with a torque of this times the normal force (0 = free rolling)
  float linear_velocity[3] = {0, 0, 0};
  float angular_velocity[3] = {0, 0, 0};  // radians per second, world axes
  uint32_t keep_awake = 0;  // 1: never goes to sleep
  uint32_t ccd = 0;         // 1: continuous collision detection (a "bullet"): it cannot tunnel through thin geometry at any speed
  uint32_t sleeping = 0;    // state (written by the simulation; clear it to wake the body)
  float sleep_time = 0;     // state: seconds spent slow
};

struct Collider {
  uint32_t shape = uint32_t(ColliderShape::Box);
  float size[3] = {0.5f, 0.5f, 0.5f};
  float offset[3] = {0, 0, 0};  // local, before scale
  uint32_t layer = 1;           // collision filtering: this collider's layer bits ...
  uint32_t mask = 0xFFFFFFFFu;  // ... and the layers it collides with; a pair collides only if each one's layer is in the other's mask
  uint32_t trigger = 0;         // 1: a sensor: nothing collides with it, but PhysicsWorld::trigger_events() reports what enters and leaves it
  uint32_t mesh = 0;            // shape Mesh: id returned by PhysicsWorld::add_mesh; shape Hull: id returned by PhysicsWorld::add_hull; shape Compound: id from add_compound / add_convex_decomposition
};

// Collision built from a render mesh at simulation start (physics/mesh_collider.h, MeshColliderSystem): saved with the scene, unlike Collider::mesh
// ids, which only live as long as their PhysicsWorld. Kinds: Box (the mesh's bounds), Hull (one convex hull of its vertices), Decomposed (a compound of
// up to `max_hulls` convex parts; concave and dynamic), Mesh (the exact triangles; static only: with a dynamic RigidBody it becomes Decomposed).
enum class MeshColliderKind : uint32_t { Box = 0, Hull = 1, Decomposed = 2, Mesh = 3 };
struct MeshCollider {
  uint32_t kind = uint32_t(MeshColliderKind::Hull);
  uint32_t mesh = ~0u;          // SceneAssets mesh index; ~0u: the entity's MeshRenderer mesh
  uint32_t max_hulls = 8;       // Decomposed: at most this many parts (1..32)
  uint32_t layer = 1, mask = 0xFFFFFFFFu, trigger = 0;   // copied to the generated Collider
};

enum class JointType : uint32_t { Ball = 0, Hinge = 1, Distance = 2, Fixed = 3, Slider = 4, Cone = 5, Pulley = 6, Gear = 7, SixDof = 8 };

struct Joint {
  uint32_t type = uint32_t(JointType::Ball);
  Entity a, b;  // invalid (or dead) = the world
  float anchor_a[3] = {0, 0, 0};  // local to the entity (world-space if the endpoint is the world)
  float anchor_b[3] = {0, 0, 0};
  float axis_a[3] = {0, 1, 0};    // hinge axis, local (the engine normalises; zero = +Y). pulley: the WORLD position of the pulley on a's side
  float axis_b[3] = {0, 1, 0};    // (pulley: the world position of the pulley on b's side)
  float limit_min = 0, limit_max = 0;  // hinge: radians of b relative to a about the axis, measured from the initial pose; equal = no limit.
                                       // slider: metres of b relative to a along axis_a from the initial pose; equal = no limit. cone: limit_max = swing half-angle in radians (<= 0: unlimited), limit_min = twist half-angle about the axis in radians, measured from the initial pose (<= 0: unlimited).
                                       // pulley: limit_max = ratio (<= 0 means 1)
                                       // six-dof: axis_a[i] = range of the anchor along a's local axis i, axis_b[i] = rotation range about it (radians, from the initial
                                       //   pose): 0 = locked, > 0 = limited to +-value, < 0 = free. frequency > 0 adds a spring (damping_ratio) pulling every unlocked axis back to the
                                       //   initial pose. motor_torque > 0 drives axis (int)limit_min (0-2 linear, 3-5 angular) at motor_speed (m/s or rad/s) with at most motor_torque
                                       //   (force or torque)
                                       // gear: limit_max = ratio (<= 0 means 1): w_a.axis_a + ratio * w_b.axis_b = 0, (axes local, no anchors needed); the angle error it accumulates is fed back, so the gears stay in mesh
  float motor_speed = 0, motor_torque = 0;  // hinge: target relative angular speed and the most torque to reach it (0 = no motor); slider: speed in m/s and the most force
  float rest_length = 0;                // distance: <= 0 takes the initial distance. pulley: the rope length lenA + ratio * lenB (<= 0 takes the initial one)
  float frequency = 0, damping_ratio = 0;  // distance: frequency > 0 makes it a spring (Hz)
  float break_force = 0;                // > 0: the joint is removed when it needs more force than this
  uint32_t collide_connected = 0;       // 1: the two bodies still collide with each other
  uint32_t ready = 0;                   // internal: reference pose captured (do not set)
  float ref_b[3] = {1, 0, 0};           // internal (hinge angle reference)
  float ref_rot[4] = {0, 0, 0, 1};      // internal (fixed: relative orientation)
};

struct PhysicsSettings {
  float gravity[3] = {0, -9.81f, 0};
  float fixed_dt = 1.f / 120.f;
  int max_steps = 8;     // per update(); the rest of the time is dropped
  int iterations = 12;   // solver iterations per step
  bool allow_sleep = true;
  float sleep_linear = 0.08f;   // m/s and rad/s below which a body counts as resting
  float sleep_angular = 0.12f;
  float sleep_time = 0.5f;      // seconds of resting before an island falls asleep
};

struct ContactEvent {  // one per touching pair and step, strongest contact point
  Entity a, b;
  float point[3];
  float normal[3];  // from a to b
  float depth;
  float impulse;    // accumulated normal impulse of the pair's contacts
};

struct TriggerEvent {  // a body started / stopped overlapping a trigger collider
  Entity trigger, other;
  bool enter;  // false: exit (also reported when `other` or the trigger is destroyed, so the entities may be dead by then)
};

struct ProbeContact {  // PhysicsWorld::probe_contacts
  Entity entity;
  float normal[3] = {0, 1, 0};  // from the obstacle toward the probe
  float depth = 0;              // penetration (> 0 overlapping)
};

struct RayHit {
  Entity entity;
  float distance = 0;
  float point[3] = {0, 0, 0};
  float normal[3] = {0, 0, 0};
};

namespace terrain { class Heightfield; }
struct PhysicsMeshData;  // vertices + BVH, or a heightfield (physics.cpp)
struct HullGeom;         // convex polyhedron (hull.h)
struct CompoundData;     // several hulls forming one rigid shape (physics.cpp)
struct DecomposeSettings;

class PhysicsWorld {
public:
  struct JointImpulses { float p[3] = {0, 0, 0}; float ang[3] = {0, 0, 0}; float lim_lo = 0, lim_hi = 0, motor = 0, dist = 0; float six[6][3] = {}; float gear_c = 0, gear_qa[4] = {0, 0, 0, 0}, gear_qb[4] = {0, 0, 0, 0}; };  // solver warm-start state
  PhysicsSettings settings;

  // Advances the simulation by `dt` seconds of real time (fixed sub-steps).
  void update(World& world, float dt);
  // One fixed step of exactly `dt` seconds (tests and stepping tools).
  void step(World& world, float dt);

  // Registers a triangle mesh (xyz vertices, 3 indices per triangle; counter-clockwise or not, both faces collide) and returns its id for
  // Collider::mesh. Builds a bounding-volume hierarchy; meshes live as long as the PhysicsWorld.
  uint32_t add_mesh(const float* xyz, size_t vertex_count, const uint32_t* indices, size_t triangle_count);
  // Registers (a copy of) a heightfield (terrain/heightfield.h) as a static collider surface and returns its id for Collider::mesh with shape Mesh. It
  // behaves like a triangle mesh (two-sided sheets, immovable, scaled and placed by the entity's Transform, origin at the grid's minimum corner) but
  // needs no BVH: contacts and ray casts walk the grid cells. UINT32_MAX for an invalid grid. Ids share the mesh namespace.
  uint32_t add_heightfield(const terrain::Heightfield& hf);
  // Replaces the heights of a heightfield registered with add_heightfield (sculpting); false for an unknown id or a mesh id. Sleeping bodies wake up
  // at the next step, so they do not hover over ground that was lowered; bodies the ground rose into are pushed out like any sheet penetration.
  bool update_heightfield(uint32_t id, const terrain::Heightfield& hf);
  // Frees a mesh / heightfield id (its geometry is released and the id is handed out again by a later add_mesh / add_heightfield). Colliders that still name it are
  // ignored (no body) until they point elsewhere. False for an unknown or already freed id.
  bool remove_mesh(uint32_t id);
  size_t mesh_count() const { return meshes_.size() - free_meshes_.size(); }  // live meshes
  // Copies the vertices (xyz) and triangle indices (3 per triangle) of a triangle mesh registered with add_mesh; false for an unknown id or a heightfield (read those from the grid).
  bool mesh_triangles(uint32_t id, std::vector<float>* xyz, std::vector<uint32_t>* indices) const;

  // Registers a convex hull of a point cloud (xyz) and returns its id for Collider::mesh (shape Hull); UINT32_MAX if the points are flat or
  // collinear. Unlike meshes, hulls can be dynamic: the centre of mass and inertia come from the hull's volume (the body's mass is spread
  // uniformly). Collision cost grows with vertex count: keep hulls to a few dozen vertices.
  uint32_t add_hull(const float* xyz, size_t vertex_count);
  size_t hull_count() const { return hulls_.size(); }

  // A compound shape: several registered hulls (each at its own centroid, i.e. where its points were) acting as one rigid body, so concave
  // objects can be dynamic. `weights` (optional, default the hull volumes) split the mass between the parts. Returns the id for Collider::mesh
  // with shape Compound, or UINT32_MAX for bad ids.
  uint32_t add_compound(const uint32_t* hull_ids, size_t count, const float* weights = nullptr);
  // Approximate convex decomposition of a closed triangle mesh into a compound (voxel based, accuracy about 1/26 of the longest side by default;
  // see hull.h). `parts` receives the number of hulls. Returns UINT32_MAX on failure.
  uint32_t add_convex_decomposition(const float* xyz, size_t vertex_count, const uint32_t* indices, size_t triangle_count, size_t* parts = nullptr);
  uint32_t add_convex_decomposition(const float* xyz, size_t vertex_count, const uint32_t* indices, size_t triangle_count, const DecomposeSettings& decomposition, size_t* parts = nullptr);
  size_t compound_count() const { return compounds_.size(); }

  // Contacts of the most recent update().
  const std::vector<ContactEvent>& contacts() const { return events_; }
  // Enter / exit events of trigger colliders (Collider::trigger) during the most recent update() that stepped, in order of appearance.
  const std::vector<TriggerEvent>& trigger_events() const { return trig_events_; }
  // The entities currently overlapping the trigger `e`.
  std::vector<Entity> overlapping(Entity e) const;

  // Wakes the body and everything it is resting on / connected to.
  void wake(World& world, Entity e);
  bool is_sleeping(World& world, Entity e) const;

  // The entities whose colliders touch (or overlap) a probe shape: `probe` (a sphere / box / capsule Collider; its layer is ignored) posed by `pose`. Only colliders whose layer is
  // in `mask` count; triggers are skipped unless `triggers`. Meshes, hulls and compounds are tested exactly. Each entity once, in no particular order.
  std::vector<Entity> overlap(World& world, const Collider& probe, const Transform& pose, uint32_t mask = 0xFFFFFFFFu, bool triggers = false) const;
  // Like overlap(), but reports how the probe touches each collider: one ProbeContact per touching part (per triangle for meshes and heightfields),
  // with the normal pointing from the obstacle toward the probe and depth > 0 when they interpenetrate (contacts start a hair before touching, with
  // depth slightly below 0). Triggers are skipped; `ignore` (e.g. the probing entity itself) is never reported. Appends to `out`. `only`, when given,
  // limits the test to those entities (e.g. the result of a wider overlap() made once for several probes).
  void probe_contacts(World& world, const Collider& probe, const Transform& pose, uint32_t mask, Entity ignore, std::vector<ProbeContact>* out,
                      const std::vector<Entity>* only = nullptr) const;

  // Closest collider hit by a ray (direction need not be normalised). Works on the current Transforms.
  // Only colliders whose layer is in `mask` count; triggers are never hit.
  bool raycast(World& world, const float origin[3], const float dir[3], float max_distance, RayHit* hit, uint32_t mask = 0xFFFFFFFFu) const;

private:
  struct PairImpulses { float p[4][3]; float pos[4][3]; int count = 0; };
  // Open-addressing table (linear probing, no deletes, cleared wholesale each step): the warm-start cache is rebuilt every step, and a
  // node-based map would allocate one node per touching pair per step.
  struct PairCache {
    std::vector<uint64_t> keys;
    std::vector<PairImpulses> vals;
    std::vector<uint8_t> used;
    size_t count = 0;
    static size_t slot(uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; return size_t(k); }
    void clear() { std::fill(used.begin(), used.end(), uint8_t(0)); count = 0; }
    const PairImpulses* find(uint64_t k) const {
      if (used.empty()) return nullptr;
      const size_t mask = used.size() - 1;
      for (size_t i = slot(k) & mask; used[i]; i = (i + 1) & mask) if (keys[i] == k) return &vals[i];
      return nullptr;
    }
    PairImpulses& put(uint64_t k) {  // the entry for k (inserted if new; the caller overwrites it)
      if ((count + 1) * 2 > used.size()) grow();
      const size_t mask = used.size() - 1;
      size_t i = slot(k) & mask;
      while (used[i] && keys[i] != k) i = (i + 1) & mask;
      if (!used[i]) { used[i] = 1; keys[i] = k; ++count; }
      return vals[i];
    }
    void grow() {
      PairCache bigger;
      const size_t cap = used.empty() ? 256 : used.size() * 2;
      bigger.keys.assign(cap, 0); bigger.vals.assign(cap, PairImpulses{}); bigger.used.assign(cap, 0);
      for (size_t i = 0; i < used.size(); ++i) if (used[i]) bigger.put(keys[i]) = vals[i];
      *this = std::move(bigger);
    }
  };
  struct Sleeper { uint32_t island = 0; std::vector<uint32_t> partners, members; };  // partners: entity indices it rests on / hangs from
  struct Pose { float p[3]; float q[4]; bool valid = false; };
  std::vector<std::shared_ptr<const PhysicsMeshData>> meshes_;  // freed slots are null (see free_meshes_)
  std::vector<uint32_t> free_meshes_;
  uint32_t store_mesh(std::shared_ptr<const PhysicsMeshData> md);
  std::vector<std::shared_ptr<const HullGeom>> hulls_;
  std::vector<std::shared_ptr<const CompoundData>> compounds_;
  std::unordered_map<uint32_t, JointImpulses> jprev_;  // by joint entity index
  std::unordered_map<uint32_t, Sleeper> sleepers_;     // by body entity index
  std::vector<Pose> poses_;                            // by body entity index: where the simulation left each body (to notice teleports)
  uint32_t next_island_ = 1;
  PairCache prev_;
  std::vector<ContactEvent> events_;
  std::vector<TriggerEvent> trig_events_;
  std::shared_ptr<void> bp_;  // broadphase tree of the passive bodies (physics.cpp)
  std::unordered_map<uint64_t, std::pair<Entity, Entity>> trig_prev_;  // overlapping (trigger, other) pairs after the last step
  float accumulator_ = 0;
  bool wake_all_ = false;  // update_heightfield() ran: wake every sleeping body at the next step
  void run(World& world, float dt, int steps);  // gathers the bodies once, runs `steps` fixed steps, writes back
};

// Instant velocity change from an impulse (N·s) at the centre of mass; no-op for non-dynamic bodies.
void apply_impulse(World& world, Entity e, const float impulse[3]);

}  // namespace ignis
