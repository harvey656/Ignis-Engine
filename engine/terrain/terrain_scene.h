// Terrain in the ECS: the Terrain component (terrain.h) on any entity with a Transform, and the TerrainSystem that turns it into chunk entities
// (a Transform + MeshRenderer + Parent each, so the ordinary draw-list / shadow / culling code draws them) and keeps their level of detail current.
//
// TerrainSystem::update() runs once per frame, before propagate_transforms(), with the camera: it builds a terrain the first time it is seen (or when its
// parameters change, or `rebuild` is set), creates chunk meshes lazily as the camera needs each level, and points each chunk's MeshRenderer at the level
// that fits. When it returns true, assets were appended: call the renderer's sync().
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/scene.h"
#include "terrain/terrain.h"

namespace ignis::terrain {

// One per chunk entity.
struct TerrainChunk {
  Entity terrain;
  uint32_t cx = 0, cz = 0;
  uint32_t lod = 0;   // the level currently shown
};

struct TerrainComponents { ComponentId terrain, chunk; };
// Registers Terrain (with a scene schema) and TerrainChunk (derived data: no schema).
TerrainComponents register_terrain_components(World& world, SceneSchema& schema);

struct TerrainView {
  float position[3] = {0, 0, 0};  // camera, world space
  float fov_y = 1.0471976f;       // radians
  float viewport_height = 1080.f; // pixels
};

struct TerrainStats {
  uint32_t terrains = 0;
  uint32_t chunks = 0;
  uint32_t meshes_built = 0;      // total chunk meshes made so far
  uint32_t lod_counts[16] = {};   // chunks currently shown at each level
};

class TerrainSystem {
 public:
  bool update(World& world, SceneAssets& assets, const TerrainView& view);

  // Built data of a terrain entity (null if it has none yet / is not a terrain).
  const TerrainData* data(Entity terrain) const;
  TerrainData* data(Entity terrain);
  // Heights (or the splat map) of `terrain` were edited: chunk meshes already built are regenerated in place and the albedo is baked again.
  void mark_modified(Entity terrain);

  TerrainStats stats() const { return stats_; }
  // Forget everything (chunk entities are left to the world); use when the world is cleared.
  void reset() { inst_.clear(); stats_ = {}; }

  struct Instance {
    Entity entity;
    Terrain params;
    TerrainData data;
    ChunkGrid grid;
    std::vector<ChunkInfo> infos;
    std::vector<Entity> chunks;
    std::vector<int32_t> mesh;     // [chunk * 16 + lod] -> index in assets.meshes (-1 = not built)
    uint32_t material = kNoAsset, texture = kNoAsset;
    uint32_t built_hf_revision = 0, built_splat_revision = 0;
    bool failed = false;
  };

 private:
  void build(World&, SceneAssets&, Instance&, const Terrain&);
  void destroy_chunks(World&, Instance&);
  void rebake(SceneAssets&, Instance&, bool* appended);
  Instance* find(Entity e);
  const Instance* find(Entity e) const;
  std::unordered_map<uint64_t, std::unique_ptr<Instance>> inst_;
  TerrainStats stats_;
};

}  // namespace ignis::terrain
