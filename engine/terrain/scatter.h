// Foliage and rocks on a terrain: a Scatter entity places instances of one low-poly kind (conifer, broadleaf tree, rock, bush) by rules (paint layer weight,
// slope, height, a seeded random pattern) and merges the instances of each square cell into one mesh, so thousands of instances are a few draw calls. The cell
// entities are generated children of the terrain (never saved); the palette texture / material are the voxel palette's. Edits to the terrain re-place the
// instances once the sculpting has been quiet for a moment.
#pragma once
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/scene.h"
#include "terrain/terrain_scene.h"

namespace ignis::terrain {

enum class ScatterKind : uint32_t { Conifer = 0, Broadleaf = 1, Rock = 2, Bush = 3 };

struct Scatter {
  Entity terrain;                       // the terrain to cover (invalid = the first one)
  uint32_t kind = 0;                    // ScatterKind
  uint32_t count = 2000;                // candidate positions (the rules below keep some of them)
  uint32_t seed = 1;
  int32_t layer = 0;                    // paint layer (0 ground, 1 rock, 2 sand, 3 snow) that has to weigh at least layer_min; -1 = any
  float layer_min = 0.5f;
  float min_slope = 0.f, max_slope = 30.f;     // degrees
  float min_height = -1e6f, max_height = 1e6f; // terrain-local metres
  float size = 7.f;                     // metres: height of an average instance
  float size_variation = 0.35f;         // +- fraction
  float cell = 48.f;                    // metres: instances inside one cell become one mesh
  float sway = -1.f;                    // wind sway: metres of displacement per m/s of wind at the crown (see terrain/wind.h); < 0 = by kind (rocks do not sway)
  uint32_t clustered = 0;               // 1: each cell mesh gets a cluster hierarchy (docs/CLUSTERS.md): the GPU culls it per cluster and drops detail far away; costs build time when placing
  uint32_t rebuild = 0;
  uint32_t instances = 0, ready = 0;    // state, written by the system
};
struct ScatterCell { Entity scatter; int32_t cx = 0, cz = 0; };
struct ScatterComponents { ComponentId scatter, cell; };
ScatterComponents register_scatter_components(World& world, SceneSchema& schema);

// One instance's geometry appended to `out` (unit size: base at y = 0, about 1 m tall), scaled by `size`, turned by `yaw`, at (x, y, z). uv points at the palette block.
void append_scatter_model(MeshData* out, ScatterKind kind, float x, float y, float z, float size, float yaw, uint32_t seed);

class ScatterSystem {
 public:
  // Call after TerrainSystem::update. Returns true when assets changed (call the renderer's sync()).
  bool update(World& world, SceneAssets& assets, const TerrainSystem* terrain, float dt);
  void reset() { inst_.clear(); }
  void detach(World& world, SceneAssets& assets);
  uint32_t instance_count(Entity scatter) const;

  struct Instance {
    Entity entity;
    Scatter params;
    std::vector<Entity> cells;
    std::vector<uint32_t> meshes;
    uint32_t material = kNoAsset, texture = kNoAsset;
    size_t base_mesh = ~size_t(0), base_material = ~size_t(0), base_texture = ~size_t(0);
    std::vector<uint32_t> terrain_revs;   // (heights, splat) revisions of the terrain the placement used
    float quiet = 0.f;                    // seconds since the terrain last changed
    bool pending = true, detached = false, built = false;
    uint32_t placed = 0;
  };

 private:
  void place(World&, SceneAssets&, const TerrainSystem*, Instance&);
  void clear_cells(World&, SceneAssets&, Instance&);
  std::unordered_map<uint64_t, std::unique_ptr<Instance>> inst_;
};

}  // namespace ignis::terrain
