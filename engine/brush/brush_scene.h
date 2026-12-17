// Brushes in the scene: the Brush component (brush.h) on an entity, and the BrushSystem that runs the CSG over all of them and keeps a generated surface
// (a child entity with a MeshRenderer, never saved) and a static mesh collider per brush up to date. See docs/BRUSHES.md.
#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "brush/brush.h"
#include "brush/bsp.h"
#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/scene.h"

namespace ignis {
class PhysicsWorld;
}

namespace ignis::brush {

struct BrushSurface { Entity brush; };  // on the generated surface entity
struct BrushComponents { ComponentId brush, surface; };
BrushComponents register_brush_components(World& world, SceneSchema& schema);

// Adds the brushes of `shape` to the world, each a new entity with a Transform at `position`; returns them.
std::vector<Entity> spawn_brushes(World& world, const std::vector<Brush>& shape, const float position[3], const char* name = "brush");

// The visible faces of the brushes `which` (CSG against every brush in the world, in CSG order) as one mesh in the space given by `world_to_mesh`: one
// submesh per material, face materials past `material_count` (and kNoAsset) use `default_material`. Uses WorldMatrix (else the Transform). Empty when
// none of them shows a face. For turning brushes into a static mesh.
MeshData bake_brushes(World& world, const std::vector<Entity>& which, const Mat4& world_to_mesh, uint32_t material_count, uint32_t default_material);

// Builds `tree` (bsp.h) from every brush in the world, in CSG order, placed by WorldMatrix (else the Transform). False when no brush shows a face.
bool build_world_bsp(World& world, BspTree* tree, const BspOptions& opt = {});
// Changes whenever a brush is added, removed, edited or moved: rebuild the BSP when it differs from the one it was built with.
uint64_t brushes_signature(World& world);

class BrushSystem {
 public:
  // Call after the world matrices are up to date. Brushes that were added, removed, moved or edited are rebuilt together with the brushes they touch (before or
  // after the change). Generated surfaces are created this update and get their matrices in the next transform pass. With `physics`, brushes with
  // Brush::collide get a static mesh collider (on the brush entity: keep brushes that collide top-level, as physics places colliders by the local Transform).
  // Returns true when assets changed (call the renderer's sync()).
  bool update(World& world, SceneAssets& assets, PhysicsWorld* physics = nullptr);
  // Forget everything (the assets were replaced, the world emptied); colliders already handed out are left to their PhysicsWorld.
  void reset();
  // Take the generated meshes / material / texture off the end of `assets` and destroy the surfaces (before a save or an import); the next update rebuilds them.
  void detach(World& world, SceneAssets& assets);

  struct Stats {
    uint32_t brushes = 0, rebuilt = 0, surfaces = 0, triangles = 0, colliders = 0;
    CsgStats csg;
  };
  const Stats& stats() const { return stats_; }
  uint32_t default_material() const { return material_; }

 private:
  struct Instance {
    Entity entity, surface;
    Brush snapshot{};
    Mat4 world;
    bool built = false;
    bool have_bounds = false;
    float mn[3] = {}, mx[3] = {};    // world bounds of the snapshot
    uint32_t mesh = kNoAsset;        // slot in SceneAssets::meshes
    uint32_t triangles = 0;
    uint32_t collider = ~0u;         // PhysicsWorld mesh id
    PhysicsWorld* collider_for = nullptr;
  };
  void ensure_material(SceneAssets& assets);
  std::unordered_map<uint64_t, Instance> inst_;
  uint32_t material_ = kNoAsset, texture_ = kNoAsset;
  size_t base_mesh_ = ~size_t(0), base_material_ = ~size_t(0), base_texture_ = ~size_t(0);
  size_t material_count_ = 0;  // SceneAssets::materials.size() at the last build: face materials past it fall back to the default
  Stats stats_;
};

}  // namespace ignis::brush
