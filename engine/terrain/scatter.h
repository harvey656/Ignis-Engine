// Foliage and rocks on a terrain: a Scatter entity places instances of one low-poly kind (conifer, broadleaf tree, rock, bush) by rules (paint layer weight,
// slope, height, a seeded random pattern) and merges the instances of each square cell into one mesh, so thousands of instances are a few draw calls. The cell
// entities are generated children of the terrain (never saved); the palette texture / material are the voxel palette's. Edits to the terrain re-place the
// instances once the sculpting has been quiet for a moment.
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
#include "terrain/terrain_scene.h"

namespace ignis::terrain {

enum class ScatterKind : uint32_t { Conifer = 0, Broadleaf = 1, Rock = 2, Bush = 3 };

constexpr uint32_t kMaxScatterCount = 1000000;

struct Scatter {
  Entity terrain;                       // the terrain to cover (invalid = the first one)
  uint32_t kind = 0;                    // ScatterKind
  uint32_t count = 2000;                // candidate positions (the rules below keep some of them); at most kMaxScatterCount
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
  char mask[128] = {};                  // optional density mask file (see ScatterMask): the rules above only apply where it is painted; empty = no mask file
  uint32_t use_mask = 0;                // 1: placement follows the density mask (painted in the editor, or loaded from `mask`)
  uint32_t rebuild = 0;
  uint32_t instances = 0, ready = 0;    // state, written by the system
};
// A hand-painted density map over the terrain (terrain-local x / z, 0 = no instances, 1 = the rules decide): candidates are kept with that probability. The editor's scatter
// brush paints it; it is stored as an "ISMK" file (u32 version, u32 nx, u32 nz, f32 extent x, f32 extent z, nx*nz bytes).
struct ScatterMask {
  uint32_t nx = 0, nz = 0;
  float ex = 0, ez = 0;           // terrain extent (metres) the grid covers
  std::vector<uint8_t> v;
  uint32_t revision = 0;
  bool valid() const { return nx >= 2 && nz >= 2 && v.size() == size_t(nx) * nz; }
  void reset(uint32_t w, uint32_t h, float extent_x, float extent_z, bool filled) { nx = w; nz = h; ex = extent_x; ez = extent_z; v.assign(size_t(w) * h, filled ? 255 : 0); ++revision; }
  float sample(float x, float z) const;   // bilinear, 0..1 (1 outside the grid is clamped to the edge)
  // Moves the density inside `radius` metres of (x, z) by `amount` (+ paints, - erases; scaled by the brush weight: full up to hardness * radius, smooth to the rim). True when a cell changed.
  bool paint(float x, float z, float radius, float amount, float hardness);
};
bool save_scatter_mask(const ScatterMask& m, const std::string& path, std::string* err);
bool load_scatter_mask(ScatterMask* m, const std::string& path, std::string* err);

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
  // Residency of cell meshes: the instances are placed once and kept as a few floats each, but a cell's mesh is only baked while the camera (set_camera, every frame before
  // update()) is within `radius` metres of it; cells beyond radius * hysteresis give the mesh back (slot emptied and reused, so renderers free their buffers) and are baked
  // again on return. 0 = every cell baked (the default).
  void set_residency(float radius, float hysteresis = 1.25f) { radius_ = radius; hysteresis_ = std::max(hysteresis, 1.f); }
  void set_camera(const float p[3]) { cam_[0] = p[0]; cam_[1] = p[1]; cam_[2] = p[2]; has_cam_ = true; }
  // Optional: the direction the camera looks (world space). Cells entirely behind the camera (horizontally) use `behind_scale` * radius instead of the full radius.
  void set_view_direction(const float d[3], float behind_scale = 0.5f) { view_[0] = d[0]; view_[1] = d[1]; view_[2] = d[2]; has_view_ = true; behind_scale_ = std::clamp(behind_scale, 0.05f, 1.f); }
  uint32_t resident_cells() const;   // cell meshes alive now (all scatters)
  // Density mask (Scatter::use_mask): relative `Scatter::mask` paths resolve against this directory.
  void set_base_dir(const std::string& d) { base_dir_ = d; }
  // Creates a mask over the scatter's terrain (resolution about 1 m per 4 cells up to 512), all painted or all erased, and turns use_mask on; false without a built terrain.
  bool create_mask(World& world, Entity scatter, const TerrainSystem* terrain, bool filled);
  void remove_mask(World& world, Entity scatter);
  const ScatterMask* mask(Entity scatter) const;
  ScatterMask* mask(Entity scatter);
  // Paints in terrain-local metres; the instances are re-placed once the strokes pause. False without a mask.
  bool paint_mask(Entity scatter, float local_x, float local_z, float radius, float amount, float hardness);
  void mask_changed(Entity scatter);   // after editing mask() directly (undo): re-place
  bool mask_edited(Entity scatter) const;
  bool save_mask(Entity scatter, const std::string& path, std::string* err);   // relative paths resolve against the base dir; clears the edited flag
  void detach(World& world, SceneAssets& assets);
  uint32_t instance_count(Entity scatter) const;

  struct Instance {
    Entity entity;
    Scatter params;
    std::vector<Entity> cells;
    std::vector<uint32_t> meshes;         // per cell: asset slot of its baked mesh (~0u = not baked)
    struct Spot { float x, y, z, size, yaw; uint32_t seed; };
    std::vector<std::vector<Spot>> spots; // per cell: the placed instances (kept so a cell can be baked again)
    std::vector<float> bounds;            // per cell: terrain-local xz rectangle (x0, z0, x1, z1)
    std::vector<uint32_t> free_ids;       // emptied asset slots
    uint32_t material = kNoAsset, texture = kNoAsset;
    size_t base_mesh = ~size_t(0), base_material = ~size_t(0), base_texture = ~size_t(0);
    std::vector<uint32_t> terrain_revs;   // (heights, splat) revisions of the terrain the placement used
    float quiet = 0.f;                    // seconds since the terrain last changed
    bool pending = true, detached = false, built = false;
    uint32_t placed = 0;
    ScatterMask mask;
    std::string mask_loaded;       // the file the mask came from (so a changed `mask` path loads again)
    bool mask_edited = false;
  };

 private:
  void place(World&, SceneAssets&, const TerrainSystem*, Instance&);
  void clear_cells(World&, SceneAssets&, Instance&);
  std::string resolve(const std::string& f) const;
  Instance* find(Entity e) const;
  void bake_cell(World&, SceneAssets&, Instance&, size_t cell);
  void free_cell(World&, SceneAssets&, Instance&, size_t cell);
  std::string base_dir_;
  float radius_ = 0.f, hysteresis_ = 1.25f, cam_[3] = {0, 0, 0};
  bool has_cam_ = false;
  float view_[3] = {0, 0, -1}, behind_scale_ = 0.5f;
  bool has_view_ = false;
  std::unordered_map<uint64_t, std::unique_ptr<Instance>> inst_;
};

}  // namespace ignis::terrain
