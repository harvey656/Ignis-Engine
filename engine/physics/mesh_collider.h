// MeshColliderSystem: turns MeshCollider components (physics/physics.h) into physics shapes. Shapes are registered once per (mesh, kind, parts)
// and PhysicsWorld, and rebuilt when the mesh's revision changes (a reimport).
//
// Placement: physics reads the local Transform and treats bodies as world-space roots, so
//   * an entity with a RigidBody (dynamic or kinematic) gets the Collider itself; keep such entities top-level;
//   * any other entity (static, often a child node of an imported model) gets a hidden static proxy entity (MeshColliderProxy, never saved)
//     placed at the entity's world matrix; the proxy follows the entity when it moves.
// See docs/IMPORTING.md (Collision).
#pragma once
#include <cstdint>
#include <map>
#include <tuple>
#include <unordered_map>

#include "core/ecs.h"
#include "physics/physics.h"
#include "render/scene_assets.h"

namespace ignis {

struct MeshColliderProxy {
  Entity owner;
};

class MeshColliderSystem {
 public:
  // Call before PhysicsWorld::update, after the world matrices are up to date. Cheap when nothing changed.
  void update(World& world, const SceneAssets& assets, PhysicsWorld& physics);
  // Forget the shapes and proxies (a new PhysicsWorld, or the world was replaced). Proxies still in `world` are destroyed when it is given.
  void reset(World* world = nullptr);

  struct Stats {
    uint32_t colliders = 0;   // entities with a working MeshCollider
    uint32_t proxies = 0;     // of them, placed through a proxy
    uint32_t shapes = 0;      // shapes registered with the physics world so far
    uint32_t failed = 0;      // MeshColliders without a usable mesh (no MeshRenderer, empty or flat mesh)
    uint32_t hull_parts = 0;  // convex parts of the Decomposed shapes
  };
  const Stats& stats() const { return stats_; }

 private:
  struct Shape {
    uint64_t revision = 0;
    Collider collider;   // shape, size, offset, mesh id (layer / mask / trigger come from the component)
    bool ok = false, built = false;
    uint64_t gen = 0;    // changes whenever the shape is (re)built
  };
  struct Inst {
    Entity proxy;
    uint64_t gen = 0;    // Shape::gen the entity / proxy was given
  };
  const Shape* shape_for(const MeshData& mesh, uint32_t index, MeshColliderKind kind, uint32_t parts, PhysicsWorld& physics);

  PhysicsWorld* physics_ = nullptr;
  std::map<std::tuple<uint32_t, uint32_t, uint32_t>, Shape> shapes_;   // (mesh, kind, parts)
  std::unordered_map<uint64_t, Inst> inst_;
  Stats stats_;
  uint64_t next_gen_ = 1;
};

}  // namespace ignis
