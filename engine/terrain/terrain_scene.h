// Terrain in the ECS: the Terrain component (terrain.h) on any entity with a Transform, and the TerrainSystem that turns it into chunk entities
// (a Transform + MeshRenderer + Parent each, so the ordinary draw-list / shadow / culling code draws them) and keeps their level of detail current.
//
// TerrainSystem::update() runs once per frame, before propagate_transforms(), with the camera: it builds a terrain the first time it is seen (or when its
// parameters change, or `rebuild` is set), creates chunk meshes lazily as the camera needs each level, and points each chunk's MeshRenderer at the level
// that fits. When it returns true, assets were appended: call the renderer's sync().
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "physics/physics.h"
#include "render/scene_assets.h"
#include "scene/scene.h"
#include "terrain/brush.h"
#include "terrain/terrain.h"

namespace ignis::terrain {

// One per chunk entity.
struct TerrainChunk {
  Entity terrain;
  uint32_t cx = 0, cz = 0;
  uint32_t lod = 0;   // the level currently shown
};

struct TerrainComponents { ComponentId terrain, chunk, layers; };
// Registers Terrain and TerrainLayers (with scene schemas) and TerrainChunk (derived data: no schema).
TerrainComponents register_terrain_components(World& world, SceneSchema& schema);

struct TerrainView {
  float position[3] = {0, 0, 0};  // camera, world space
  float fov_y = 1.0471976f;       // radians
  float viewport_height = 1080.f; // pixels
};

struct TerrainStats {
  uint32_t terrains = 0;
  uint32_t chunks = 0;
  uint32_t meshes_built = 0;      // total chunk meshes made so far (rebuilds of evicted ones included)
  uint32_t meshes_evicted = 0;    // total chunk meshes given back by the residency limits
  uint64_t mesh_bytes = 0;        // chunk mesh data resident now (CPU copy = what the renderers hold)
  uint32_t lod_counts[16] = {};   // chunks currently shown at each level
  uint32_t tiles_resident = 0, tiles_total = 0;   // paged terrains (Terrain::height_tiles): heightfield tiles in memory / in the files
};

struct TerrainHit {
  Entity terrain;
  float t = 0;            // distance along the (normalised) ray, world units
  float point[3] = {};    // world space
  float normal[3] = {0, 1, 0};  // world space, facing up
};

class TerrainSystem {
 public:
  // Called (synchronously) when heights change through mark_dirty / mark_modified: the terrain entity and the inclusive rectangle of samples (local grid indices). One listener;
  // the navigation system installs it to re-bake only the tiles under an edit.
  std::function<void(Entity, const DirtyRect&)> on_height_edit;

  // With a PhysicsWorld, terrains with `collide` set get a heightfield Collider on their entity (kept in step with edits and rebuilds; a Collider you
  // added yourself keeps its layer / mask / trigger settings). Pass the same PhysicsWorld every frame.
  bool update(World& world, SceneAssets& assets, const TerrainView& view, PhysicsWorld* physics = nullptr);

  // Ground queries in world space, using each terrain's Transform (translation, rotation, scale). height_at: the surface height above world (x, z) of
  // the first terrain whose footprint contains it (needs WorldMatrix: run propagate_transforms first); `normal` (optional) gets the surface normal.
  bool height_at(World& world, float x, float z, float* y, float* normal = nullptr) const;
  // Nearest terrain surface hit by the ray (direction need not be unit length), up to max_distance.
  bool raycast(World& world, const float origin[3], const float dir[3], float max_distance, TerrainHit* hit) const;
  // Height and surface colour (linear: the layer colours blended by the splat weights, without detail noise) at world (x, z); for Lumina GI's ground.
  bool surface_at(World& world, float x, float z, float* y, float rgb[3]) const;

  // Built data of a terrain entity (null if it has none yet / is not a terrain).
  const TerrainData* data(Entity terrain) const;
  TerrainData* data(Entity terrain);
  // Heights / splat weights of `terrain` were edited (apply_brush, undo, your own writes): the chunk meshes already built that touch the changed samples
  // are regenerated in place (same vertex counts, so renderers just re-upload them), the albedo is re-baked there (texture `revision` bumps) and the
  // collider is refreshed. mark_modified() = everything. Rules-based splat weights follow height edits; painted ones do not.
  void mark_dirty(Entity terrain, const BrushResult& changed);
  void mark_modified(Entity terrain);
  // True when the grid / splat map was edited since the terrain was built or saved (the edits live only in memory).
  bool edited(Entity terrain) const;
  // After writing the heightmap / splatmap files and setting the component's paths: the component's current values become the baseline (no rebuild, the edits
  // count as saved).
  void adopt_params(World& world, Entity terrain);
  // Relative `heightmap` / `splatmap` paths are resolved against this directory (default: the working directory).
  void set_base_dir(const std::string& dir) { base_dir_ = dir; }
  // Reads an image file (TerrainLayers albedo / normal paths, already resolved) as 8-bit RGBA, row 0 at the top; false when it cannot. Without a
  // loader (or when it fails) a layer gets its generated texture.
  using ImageLoader = std::function<bool(const std::string& path, std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height)>;
  void set_image_loader(ImageLoader loader) { image_loader_ = std::move(loader); }

  // Residency of chunk meshes (they are built lazily per level of detail and, by default, kept for good). With a limit, meshes no chunk shows right now are given back
  // (CPU data emptied, so the renderers free their buffers on sync(); the asset slot is reused by the next build) oldest-first while the resident chunk mesh data
  // exceeds `budget_bytes`, and any not shown for `idle_updates` update() calls (0 = no idle rule). They are rebuilt from the heights when a chunk needs them again.
  // Both 0 = keep everything (the default). update() returns true when it gave meshes back.
  void set_mesh_residency(uint64_t budget_bytes, uint32_t idle_updates = 0) { mesh_budget_ = budget_bytes; mesh_idle_ = idle_updates; }

  // Paged terrains (Terrain::height_tiles): tiles of the heightfield within `radius` world units of the camera are loaded (on a worker thread) and the chunk meshes /
  // albedo over them refreshed as they arrive; at most `max_tiles` stay in memory (0 = no limit), least recently used first. Defaults: 512 units, no limit.
  void set_tile_residency(float radius, uint32_t max_tiles) { tile_radius_ = radius; tile_budget_ = max_tiles; }

  TerrainStats stats() const { return stats_; }
  // Forget everything (chunk entities are left to the world); use when the world is cleared.
  void reset() { inst_.clear(); stats_ = {}; }
  // Takes every terrain's generated entities and assets out of the way: chunk entities are destroyed and the meshes / material / textures the system appended are
  // cut off the end of `assets` (they are always the last ones as long as you call detach() before anything else appends to `assets`, e.g. a glTF import). The
  // heights, splat map and unsaved-edit state are kept; the next update() builds the chunks again from them. Also what to do after the world was rebuilt under the
  // system (a restored simulation): the terrain entities are new, so edits that were not saved are gone.
  void detach(World& world, SceneAssets& assets);

  struct Instance {
    Entity entity;
    Terrain params;
    TerrainData data;
    ChunkGrid grid;
    std::vector<ChunkInfo> infos;
    std::vector<Entity> chunks;
    std::vector<int32_t> mesh;     // [chunk * 16 + lod] -> index in assets.meshes (-1 = not built); with Terrain::clustered level 0 is the cluster mesh
    std::vector<uint64_t> used;    // [chunk * 16 + lod] -> the update() tick that last showed it
    std::vector<uint32_t> free_ids;  // emptied asset slots waiting for the next chunk mesh
    std::vector<double> cl_dirty;  // clustered chunks: when the heights under the chunk last changed (0 = clean); the cluster hierarchy is rebuilt after a quiet moment
    uint32_t material = kNoAsset, texture = kNoAsset, detail_tex = kNoAsset, splat_tex = kNoAsset, splat2_tex = kNoAsset;
    TerrainLayers layers{};        // the TerrainLayers the material was built from (count 0: none)
    bool relayer = false;          // the second splat plane changed size: rebuild the material's textures
    DirtyRect dirty_h, dirty_s;    // samples changed since the meshes / albedo were last refreshed
    bool edited = false;           // unsaved sculpting / painting
    bool splat_painted = false;    // the splat map is no longer just the rules' output (painted or loaded from a file)
    uint32_t built_hf_revision = 0, built_splat_revision = 0;
    bool failed = false;
    bool detached = false;         // chunks / assets were taken away by detach(); the next update() rebuilds them from `data`
    size_t base_mesh = ~size_t(0), base_material = ~size_t(0), base_texture = ~size_t(0);  // sizes of the asset lists before this terrain first added to them
    uint32_t physics_id = ~0u;     // heightfield id in `physics_for`
    PhysicsWorld* physics_for = nullptr;
    bool physics_dirty = true;     // heights changed since the PhysicsWorld last got them
  };

 private:
  void build(World&, SceneAssets&, Instance&, const Terrain&, bool keep_data = false);
  void destroy_chunks(World&, Instance&);
  void rebake(SceneAssets&, Instance&, bool* appended);
  void release(SceneAssets&, Instance&);
  void refresh_dirty(World&, SceneAssets&, Instance&, bool* appended);
  std::string resolve(const char* path) const;
  void apply_layers(SceneAssets&, Instance&, const TerrainLayers* layers);
  std::string base_dir_;
  ImageLoader image_loader_;
  uint64_t mesh_budget_ = 0, tick_ = 0;
  uint32_t mesh_idle_ = 0;
  float tile_radius_ = 512.f;
  uint32_t tile_budget_ = 0;
  void page_tiles(Instance&, const float cp[3], float scale);
  int32_t take_slot(SceneAssets&, Instance&, MeshData&&);
  bool evict_meshes(SceneAssets&, Instance&);
  void sync_physics(World&, Instance&, PhysicsWorld*, bool want);
  Instance* find(Entity e);
  const Instance* find(Entity e) const;
  std::unordered_map<uint64_t, std::unique_ptr<Instance>> inst_;
  TerrainStats stats_;
};

}  // namespace ignis::terrain
