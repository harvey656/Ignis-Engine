// Navigation in the ECS (docs/NAVIGATION.md): the components, and NavSystem, which bakes a NavMesh from the scene and drives the agents.
//
//   NavMesh      a bake volume (the entity's position is its centre, `size` its extents) with the agent size the mesh is made for. The first enabled
//                one wins. The mesh is made from every Terrain, plus static Colliders (boxes, triangle meshes; spheres / capsules as boxes). With `file` set
//                and present, the baked polygons are loaded from it instead of rasterising the scene.
//   NavAgent     a walker: set `move` = 1 and `destination`; the system plans, walks, avoids other agents and writes the entity's Transform (position, and
//                yaw when face_velocity is on; the entity's -Z axis points along its motion). `state` etc. are outputs.
//   NavObstacle  a box or cylinder (size x the entity's scale) that cuts a hole in the mesh while it exists; moving it re-cuts the tiles under it.
//   NavArea      a box (half extents x scale, oriented by the entity) that repaints the ground inside it with an area id (1..31); NavMesh.area_cost and the
//                agent's area masks decide what that costs.
//   NavLink      an off-mesh link from the entity's position to `end` (jumps, ladders, doors).
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "nav/crowd.h"
#include "nav/nav.h"
#include "physics/physics.h"
#include "render/scene_assets.h"
#include "scene/scene.h"

#include "terrain/terrain.h"
namespace ignis::terrain { class TerrainSystem; }

namespace ignis::nav {

constexpr uint32_t kNamedAreas = 8;   // area ids with a cost slot in the NavMesh component (0 unused)

struct NavMeshVolume {
  float size[3] = {100.f, 40.f, 100.f};   // bake box: extents around the entity's position
  float agent_radius = 0.4f, agent_height = 1.8f, max_climb = 0.5f, max_slope = 45.f;
  float cell_size = 0.5f, cell_height = 0.2f;
  uint32_t tile_cells = 32;
  uint32_t use_terrain = 1, use_colliders = 1;
  uint32_t use_render_meshes = 0;         // 1: the triangles of every MeshRenderer (glTF levels without colliders) count as ground and walls too; needs NavInputs::assets
  uint32_t collider_mask = 0xFFFFFFFFu;   // static colliders whose layer is in this mask are part of the ground / walls
  float area_cost[kNamedAreas] = {1, 1, 1, 1, 1, 1, 1, 1};   // multiplier per area id (index 0 unused)
  char file[128] = {};                    // baked polygons (.ignisnav); empty = bake from the scene at load
  uint32_t enabled = 1;
  uint32_t rebuild = 0;                   // set to 1 to bake again; cleared by the system
  // state
  uint32_t ready = 0, polygons = 0, tiles = 0;
};

struct NavAgent {
  float radius = 0.4f, height = 1.8f;
  float speed = 3.5f, accel = 12.f;
  float stopping_distance = 0.1f;
  uint32_t avoid = 1;
  float priority = 1.f;
  uint32_t area_include = 0xFFFFFFFFu, area_exclude = 0;
  uint32_t face_velocity = 1;
  float turn_speed = 540.f;               // degrees per second
  uint32_t move = 0;                      // 1: go to `destination` (changing it re-plans); 0: stand still
  float destination[3] = {0, 0, 0};
  // outputs
  uint32_t state = 0;                     // AgentState
  float velocity[3] = {0, 0, 0};
  float remaining = 0;
  uint32_t partial = 0;
};

struct NavObstacle {
  uint32_t shape = 0;                     // 0 box (half extents in size), 1 cylinder (size[0] radius, size[1] half height)
  float size[3] = {0.5f, 0.5f, 0.5f};
  uint32_t carve = 1;
  uint32_t area = 0;                      // 0: blocked; else the area the cells inside become
};

struct NavArea {
  float size[3] = {2.f, 1.f, 2.f};        // half extents
  uint32_t area = 2;
};

struct NavLink {
  float end[3] = {0, 0, 0};
  float radius = 0.6f;
  uint32_t bidirectional = 1;
  uint32_t area = 1;
  float cost = 1.f;
};

struct NavComponents { ComponentId mesh, agent, obstacle, area, link; };
NavComponents register_nav_components(World& world, SceneSchema& schema);

struct NavInputs {
  terrain::TerrainSystem* terrain = nullptr;   // terrain heightfields (needs the system's built terrains)
  PhysicsWorld* physics = nullptr;             // triangle meshes of static colliders
  const SceneAssets* assets = nullptr;         // mesh data for NavMesh.use_render_meshes
};

class NavSystem {
 public:
  explicit NavSystem(const NavComponents& c) : comp_(c) { crowd.set_mesh(&mesh); }
  NavMesh mesh;
  Crowd crowd;

  // Once per frame, after propagate_transforms (it reads WorldMatrix) and before the physics step: syncs obstacles / areas / links, rebuilds dirty tiles,
  // advances the agents and writes their Transforms. Bakes the mesh the first time a NavMesh volume is seen (or when its `rebuild` is set).
  void update(World& world, float dt, const NavInputs& in);
  // Bake now (the editor's button). Loads `file` when it exists and `use_file` is set. False with an explanation when nothing walkable was found.
  bool bake(World& world, const NavInputs& in, bool use_file, std::string* error = nullptr);
  // Writes the baked polygons to the volume's `file` (or `path` when given).
  bool save(World& world, const std::string& path, std::string* error = nullptr) const;
  bool ready() const { return mesh.valid(); }
  Entity volume() const { return volume_; }
  const std::string& last_error() const { return error_; }
  // Forget everything tied to a World (call when the scene is replaced).
  void reset();
  // Drop the obstacles / areas / links / agents that came from entities (the baked polygons stay): the editor calls it when a simulation starts or stops.
  void forget_entities();
  // Agent bookkeeping: crowd handle of an entity (0 if none).
  uint32_t agent_of(Entity e) const;
  uint32_t baked_count() const { return baked_; }
  // The filter queries use when none is given: every area, with the volume's area_cost table.
  Filter default_filter() const;

 private:
  struct Tracked { uint32_t handle = 0; Volume v; OffMeshLink l; uint32_t seen = 0; };
  NavComponents comp_;
  Entity volume_;
  std::string error_;
  uint32_t baked_ = 0, frame_ = 0;
  std::unordered_map<uint64_t, Tracked> obstacles_, areas_, links_;
  struct AgentRt { uint32_t id = 0; float written[3] = {}; float dest[3] = {}; bool applied = false; uint32_t seen = 0; float yaw = 0; };
  std::unordered_map<uint64_t, AgentRt> agent_rt_;
  bool bake_failed_ = false;
  uint32_t wait_frames_ = 0;
  struct EditQueue { std::map<uint64_t, terrain::DirtyRect> rects; };   // terrain edits waiting to dirty tiles (shared with the terrain system's listener)
  std::shared_ptr<EditQueue> edits_ = std::make_shared<EditQueue>();
  NavMeshVolume baked_cfg_{};
  struct GeoCache;
  std::shared_ptr<GeoCache> cache_;
  NavInputs inputs_;

  void bind_source(World& world, const NavMeshVolume& cfg, const NavInputs& in);
  void sync_volumes(World& world);
  void sync_agents(World& world, float dt);
};

}  // namespace ignis::nav
