// The voxel option of the terrain: a block volume (one material id per cell) instead of a heightfield, for caves, overhangs and digging.
// VoxelVolume is plain data + queries; VoxelTerrain / VoxelSystem put one in the ECS the same way Terrain / TerrainSystem do (chunk entities with
// face-culled meshes and one palette material), and edits rebuild only the chunks they touch. Rendering needs nothing new: the output is SceneAssets content.
// Collision: ray queries (VoxelSystem::raycast / height_at) and, with a PhysicsWorld passed to update(), a triangle-mesh Collider per chunk (rebuilt when the chunk is
// re-meshed; the replaced physics meshes are freed with PhysicsWorld::remove_mesh and their ids reused, so heavy editing does not grow the physics world).
#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/scene.h"
#include "physics/physics.h"
#include "terrain/heightfield.h"

namespace ignis::terrain {

enum VoxelMaterial : uint8_t { kVoxelEmpty = 0, kVoxelGrass = 1, kVoxelDirt = 2, kVoxelStone = 3, kVoxelSand = 4, kVoxelSnow = 5, kVoxelWood = 6, kVoxelLeaf = 7, kVoxelMaterials = 8 };

struct VoxelHit {
  int32_t cell[3] = {0, 0, 0};    // the solid cell that was hit
  int32_t before[3] = {0, 0, 0};  // the empty cell in front of the hit face (where a block would be placed)
  float t = 0;                    // distance along the (normalised) ray
  float point[3] = {};
  float normal[3] = {0, 1, 0};    // axis-aligned face normal
  uint8_t material = 0;
};

struct VoxelVolume {
  uint32_t nx = 0, ny = 0, nz = 0;
  float voxel = 1.f;             // cell size in metres; cell (x, y, z) spans [x, x+1) * voxel from the volume's minimum corner
  std::vector<uint8_t> cells;    // x fastest, then z, then y: index (y * nz + z) * nx + x
  uint32_t revision = 0;

  bool valid() const { return nx && ny && nz && cells.size() == size_t(nx) * ny * nz; }
  void resize(uint32_t x, uint32_t y, uint32_t z, float voxel_size) { nx = x; ny = y; nz = z; voxel = voxel_size; cells.assign(size_t(x) * y * z, 0); ++revision; }
  bool inside(int x, int y, int z) const { return x >= 0 && y >= 0 && z >= 0 && uint32_t(x) < nx && uint32_t(y) < ny && uint32_t(z) < nz; }
  uint8_t at(int x, int y, int z) const { return inside(x, y, z) ? cells[(size_t(y) * nz + uint32_t(z)) * nx + uint32_t(x)] : uint8_t(0); }
  // Returns false when out of range. Bumps `revision` when the value changed.
  bool set(int x, int y, int z, uint8_t m);
  size_t solid_count() const;
  // Highest solid cell's top face above column (x, z) in metres (volume space); false if the column is empty or outside.
  bool height_at(float x, float z, float* y) const;
  // Fills the cells within `radius` metres of a volume-space point with `m` (kVoxelEmpty digs). Only cells whose value changes count; the box of changed cells goes to *lo / *hi
  // (cell indices, inclusive; untouched when nothing changed). Returns how many cells changed.
  size_t fill_sphere(const float center[3], float radius, uint8_t m, int32_t lo[3], int32_t hi[3]);
  // 3D grid walk (Amanatides-Woo) in volume space. `dir` need not be unit length; t is in the same units as `dir`'s length-1 distance.
  bool raycast(const float origin[3], const float dir[3], float max_distance, VoxelHit* hit) const;
};

// .vox files: "IVOX", u32 version, u32 nx, ny, nz, f32 voxel size, then the cells run-length coded as (u8 material, u32 run) pairs. Little endian.
bool save_voxel_file(const VoxelVolume& v, const std::string& path, std::string* err);
bool load_voxel_file(VoxelVolume* v, const std::string& path, std::string* err);

// Columns of the volume filled from a noise heightfield: grass on top (sand near the bottom, snow high up), a few cells of dirt, stone below.
void fill_volume_from_noise(VoxelVolume* v, const NoiseParams& noise, float sand_height, float snow_height);

// The mesh of the cells in [c0, c1) (cell indices): only faces between a solid cell and an empty one (or the volume's side / top) are emitted, uv points at the
// material's block of the palette texture. `material` is the SceneAssets material index every submesh uses. Positions are volume space metres.
MeshData make_voxel_mesh(const VoxelVolume& v, const int32_t c0[3], const int32_t c1[3], uint32_t material);
// 64 x 8 sRGB texture, an 8 x 8 block per VoxelMaterial.
TextureData make_voxel_palette();

// ---- ECS ------------------------------------------------------------------------------------------------------------------------------
struct VoxelTerrain {
  uint32_t size_x = 96, size_y = 40, size_z = 96;   // cells
  float voxel = 1.f;                                // metres per cell
  uint32_t chunk = 16;                              // cells per chunk side
  uint32_t seed = 1;
  float frequency = 0.02f;
  uint32_t octaves = 4;
  float amplitude = 10.f;                           // metres
  float offset = 14.f;                              // metres
  float sand_height = 6.f, snow_height = 22.f;      // metres
  char file[128] = {};                              // .vox file of edited cells (see save_voxel_file); when it loads, it replaces the generated volume (size / noise parameters unused)
  uint32_t collide = 1;                             // 1 = chunk meshes get physics colliders (when the system is given a PhysicsWorld)
  uint32_t rebuild = 0;                             // set to 1 to regenerate from the parameters; cleared by the system
  uint32_t chunks = 0, ready = 0;                   // state, written by the system
};
struct VoxelChunk {
  Entity volume;
  int32_t cx = 0, cy = 0, cz = 0;
};
struct VoxelComponents { ComponentId volume, chunk; };
VoxelComponents register_voxel_components(World& world, SceneSchema& schema);

class VoxelSystem {
 public:
  // Builds a volume the first time it is seen (or on `rebuild` / parameter changes, which drops edits) and re-meshes the chunks edits touched. Returns true when
  // assets were appended: call the renderer's sync().
  bool update(World& world, SceneAssets& assets, PhysicsWorld* physics = nullptr);
  // Residency of chunk meshes: with a radius (world metres) > 0 and a camera position (set_camera, every frame before update()), only chunks within `radius` of the camera are
  // meshed; chunks beyond radius * hysteresis give their mesh back (the asset slot is emptied and reused, so renderers free their buffers) and are meshed again when the camera
  // returns. Colliders do not depend on it: they are built from the volume directly, so far chunks stay solid. 0 = every chunk meshed (the default).
  void set_residency(float radius, float hysteresis = 1.25f) { radius_ = radius; hysteresis_ = std::max(hysteresis, 1.f); }
  void set_camera(const float p[3]) { cam_[0] = p[0]; cam_[1] = p[1]; cam_[2] = p[2]; has_cam_ = true; }
  // Optional: the direction the camera looks (world space, any length). Chunks entirely behind the camera plane then use `behind_scale` * radius (default 0.5) instead of the full radius,
  // so a camera looking one way keeps fewer meshes alive. Turning around re-meshes what comes back into view (like moving into it).
  void set_view_direction(const float d[3], float behind_scale = 0.5f) { view_[0] = d[0]; view_[1] = d[1]; view_[2] = d[2]; has_view_ = true; behind_scale_ = std::clamp(behind_scale, 0.05f, 1.f); }
  uint32_t resident_chunks() const;   // chunk meshes alive now (all volumes)
  const VoxelVolume* data(Entity volume) const;
  VoxelVolume* data(Entity volume);
  // Edits in world space (honours the entity's Transform): `radius` metres around `center`; `material` kVoxelEmpty digs. Returns the cells changed.
  size_t edit_sphere(World& world, Entity volume, const float center[3], float radius, uint8_t material);
  // Sets one cell (volume-space indices); marks its chunk (and the neighbours across a chunk border) for re-meshing.
  bool set_cell(Entity volume, int x, int y, int z, uint8_t material);
  // Top surface height above world (x, z) of the first volume covering it (needs WorldMatrix).
  bool height_at(World& world, float x, float z, float* y) const;
  bool raycast(World& world, const float origin[3], const float dir[3], float max_distance, VoxelHit* hit, Entity* volume = nullptr) const;
  bool edited(Entity volume) const;
  void reset() { inst_.clear(); }
  void detach(World& world, SceneAssets& assets);   // see TerrainSystem::detach
  void set_base_dir(const std::string& d) { base_dir_ = d; }   // relative `file` paths resolve against it
  // Accept the entity's current parameters as the ones its built data matches (after the editor saved the file and pointed `file` at it): no rebuild follows.
  void adopt_params(World& world, Entity volume);
  std::string resolve(const std::string& file) const;

  struct Instance {
    Entity entity;
    VoxelTerrain params;
    VoxelVolume vol;
    uint32_t chunks_x = 0, chunks_y = 0, chunks_z = 0;
    std::vector<Entity> chunks;
    std::vector<int32_t> mesh;      // per chunk: index in assets.meshes (-1 none)
    std::vector<uint8_t> dirty;     // per chunk
    std::vector<uint8_t> cdirty;    // per chunk: collider out of date
    std::vector<uint8_t> stale;     // per chunk: the render mesh is missing or out of date (it is rebuilt when the chunk is wanted)
    std::vector<uint32_t> free_ids; // emptied asset slots
    std::vector<uint32_t> phys;     // per chunk: physics mesh id (~0u none)
    std::vector<uint32_t> stale_phys;  // ids of destroyed chunks, freed at the next sync_collision
    PhysicsWorld* physics_for = nullptr;
    bool collided = false;
    uint32_t material = kNoAsset, texture = kNoAsset;
    size_t base_mesh = ~size_t(0), base_material = ~size_t(0), base_texture = ~size_t(0);
    bool edited = false, detached = false;
  };

 private:
  void build(World&, SceneAssets&, Instance&, const VoxelTerrain&, bool keep_data);
  void destroy_chunks(World&, SceneAssets&, Instance&);
  void remesh(World&, SceneAssets&, Instance&, size_t chunk);
  void mark_cell(Instance&, int x, int y, int z);
  void sync_collision(World&, const SceneAssets&, Instance&, PhysicsWorld*);
  Instance* find(Entity e);
  const Instance* find(Entity e) const;
  std::unordered_map<uint64_t, std::unique_ptr<Instance>> inst_;
  std::string base_dir_;
  float view_[3] = {0, 0, -1}, behind_scale_ = 0.5f;
  bool has_view_ = false;
  float radius_ = 0.f, hysteresis_ = 1.25f, cam_[3] = {0, 0, 0};
  bool has_cam_ = false;
};

}  // namespace ignis::terrain
