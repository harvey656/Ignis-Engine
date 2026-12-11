// Navigation mesh: baked from world geometry, queried for paths, edited at runtime by obstacles. Independent of the ECS (nav_scene.h connects it).
//
// Build: the world is voxelised per tile (cell_size x cell_height columns), floors are kept where the slope is walkable and the clearance covers the
// agent's height, then eroded by the agent radius, and merged into axis-aligned rectangles that each follow a plane (so a gentle slope is one polygon,
// not a staircase). Polygons are linked across edges and tile borders; a link's portal is the shared interval of the two edges.
//
// Areas: every polygon has an area id 0..31 (0 = not walkable). Ground triangles default to kAreaGround; volumes (Volume) repaint everything inside them,
// and area 0 volumes carve holes. A Filter chooses which areas an agent may use and what each costs.
//
// Dynamic obstacles are volumes added at runtime (add_obstacle): the tiles they touch are re-built from cached spans on the next update(), a bounded number per call.
//
// Geometry comes from a GeometrySource callback so the mesh can re-read the world when a tile is rebuilt (terrain edits); a mesh loaded from a file has none
// and keeps its polygons (obstacles then carve only what was cached - nothing).
//
// Conventions: right-handed, +Y up. Everything here is world space.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ignis::nav {

constexpr uint8_t kAreaNone = 0, kAreaGround = 1;
constexpr uint32_t kMaxAreas = 32;
constexpr uint32_t kNoRef = 0;   // PolyRef 0 is never valid

using PolyRef = uint32_t;        // (tile index + 1) << 16 | polygon index

struct Settings {
  float agent_radius = 0.4f;
  float agent_height = 1.8f;
  float max_climb = 0.5f;        // the highest step an agent walks up or down
  float max_slope_deg = 45.f;    // steeper triangles are not walkable
  float cell_size = 0.5f;        // voxel width / depth (metres)
  float cell_height = 0.2f;      // voxel height
  int tile_cells = 32;           // tile width in cells (1..128)
  float plane_tolerance = 0.12f; // how far a cell floor may sit from its polygon's plane
  float bmin[3] = {-50, -10, -50};   // the area to bake
  float bmax[3] = {50, 50, 50};
};

// Triangles for the rasteriser; `areas` has one id per triangle (empty = kAreaGround).
struct Geometry {
  std::vector<float> vertices;   // xyz
  std::vector<uint32_t> indices; // 3 per triangle
  std::vector<uint8_t> areas;
  void clear() { vertices.clear(); indices.clear(); areas.clear(); }
  void add_triangle(const float a[3], const float b[3], const float c[3], uint8_t area = kAreaGround);
  // Boxes (centre, half extents, rotation quaternion xyzw) become 12 triangles; its top is walkable, sides are too if steep slopes allow (they do not).
  void add_box(const float centre[3], const float half[3], const float rot[4], uint8_t area = kAreaGround);
  size_t triangle_count() const { return indices.size() / 3; }
};
using GeometrySource = std::function<void(const float bmin[3], const float bmax[3], Geometry* out)>;   // append triangles that may touch the box

enum class VolumeShape : uint32_t { Box = 0, Cylinder = 1 };
struct Volume {
  VolumeShape shape = VolumeShape::Box;
  float centre[3] = {0, 0, 0};
  float half[3] = {0.5f, 0.5f, 0.5f};   // box: half extents along the local axes; cylinder: half[0] = radius, half[1] = half height
  float rot[4] = {0, 0, 0, 1};          // quaternion xyzw (box: full; cylinder: only its yaw matters, the axis stays vertical)
  uint8_t area = kAreaNone;             // what the cells inside become
  bool contains(const float p[3]) const;
  void bounds(float lo[3], float hi[3]) const;
};

struct Filter {
  uint32_t include = 0xFFFFFFFFu;       // bit per area id
  uint32_t exclude = 0;
  float cost[kMaxAreas];                // multiplier on the distance travelled through each area (>= 1 recommended)
  Filter() { for (float& c : cost) c = 1.f; }
  bool allows(uint8_t area) const { return area != kAreaNone && ((include >> area) & 1u) && !((exclude >> area) & 1u); }
};

struct OffMeshLink {
  float a[3] = {0, 0, 0}, b[3] = {0, 0, 0};
  float radius = 0.6f;            // how far from the points a polygon is searched
  bool bidirectional = true;
  uint8_t area = kAreaGround;     // filters apply to it like to polygons
  float cost = 1.f;               // multiplier on the straight distance a -> b
  uint32_t user = 0;
};

enum PathFlag : uint8_t { kPathWalk = 0, kPathLinkStart = 1, kPathLinkEnd = 2 };
struct PathPoint {
  float p[3];
  uint8_t flag = kPathWalk;
  uint8_t area = kAreaGround;
  PolyRef ref = kNoRef;           // polygon that holds the point (for kPathLinkStart/End: of the link's landing)
  uint32_t link = 0;              // off-mesh link handle on kPathLinkStart/End points
};
struct Path {
  std::vector<PathPoint> points;  // straight path: corner points from start to end
  std::vector<PolyRef> corridor;  // the polygons it runs through
  bool complete = false;          // reaches the requested end (false: it ends at the closest reachable point)
  bool found() const { return !points.empty(); }
  float length() const;
};

struct RayResult {
  bool hit = false;               // the segment left the mesh (or met an unwalkable edge) before its end
  float t = 1.f;                  // fraction of the segment walked
  float point[3] = {0, 0, 0};
  float normal[3] = {0, 0, 0};    // of the blocking edge, pointing into the mesh
};

struct Stats {
  uint32_t tiles = 0, polygons = 0, links = 0, rebuilt_tiles = 0;
  uint64_t bytes = 0;
};

class NavMesh {
 public:
  NavMesh();
  ~NavMesh();
  NavMesh(NavMesh&&) noexcept;
  NavMesh& operator=(NavMesh&&) noexcept;

  // Builds every tile that covers settings.bmin..bmax. `source` is kept for later rebuilds (may be empty: then obstacles and area volumes still apply to
  // what was rasterised during this call - the spans are cached - but tiles cannot re-read the world). Returns false for unusable settings or no walkable ground.
  bool build(const Settings& s, GeometrySource source, std::string* error = nullptr);
  bool valid() const;
  const Settings& settings() const;
  Stats stats() const;
  uint32_t revision() const;      // grows whenever polygons change (rebuilt tiles, obstacles): agents re-plan when it differs from the one they planned at

  // Static volumes that repaint areas (applied at build and at every tile rebuild). Handles are non-zero. They mark their tiles dirty.
  uint32_t add_area_volume(const Volume& v);
  bool remove_area_volume(uint32_t handle);
  // Dynamic obstacles: carve like a volume with area 0 (or any area). Cheap to move: only the tiles they touch are rebuilt, on update().
  uint32_t add_obstacle(const Volume& v);
  bool move_obstacle(uint32_t handle, const Volume& v);
  bool remove_obstacle(uint32_t handle);

  uint32_t add_link(const OffMeshLink& l);
  bool remove_link(uint32_t handle);
  const OffMeshLink* link(uint32_t handle) const;

  // The world changed inside the box (terrain edit, moved geometry): its tiles re-read the source on the next update().
  void mark_dirty(const float bmin[3], const float bmax[3]);
  // Rebuilds up to `max_tiles` dirty tiles (0 = all) and relinks; returns how many were rebuilt. Call once per frame.
  uint32_t update(uint32_t max_tiles = 4);
  bool dirty() const;

  // ---- queries (thread-safe against each other, not against update()) ----
  // The polygon nearest to `p` within `extent` (half sizes), preferring ones that contain its xz; `out` is the point on it.
  bool nearest_poly(const float p[3], const float extent[3], const Filter& f, PolyRef* ref, float out[3]) const;
  bool find_path(const float start[3], const float end[3], const Filter& f, Path* path, const float extent[3] = nullptr) const;
  // Walks the segment start -> end over the polygons (xz only; the walk stays on the polygon surface).
  RayResult raycast(const float start[3], const float end[3], const Filter& f) const;
  // Surface height at (x, z) on the given polygon (false if outside it).
  bool height_on(PolyRef ref, float x, float z, float* y) const;
  uint8_t area_of(PolyRef ref) const;
  bool valid_ref(PolyRef ref) const;
  // Slides `to` along the polygon neighbourhood of `from_ref`: the result is the reachable point nearest to `to` (stays on the surface), and the polygon it is in.
  PolyRef move_along_surface(PolyRef from_ref, const float from[3], const float to[3], const Filter& f, float out[3]) const;
  // A random point on the mesh within `radius` of `c` (xz), uniform over the walkable area there; `rng` is an xorshift state (never 0) that is advanced.
  bool random_point(const float c[3], float radius, uint32_t* rng, const Filter& f, PolyRef* ref, float out[3]) const;
  // Nearest point on the mesh boundary (the closest wall) within `radius`; used by steering.
  bool distance_to_wall(PolyRef ref, const float p[3], float radius, float* dist, float normal[3]) const;
  // Straight path from a polygon's surface point to `end` constrained to a known corridor (used by agents to refresh corners without a new search).
  void straighten(const std::vector<PolyRef>& corridor, const float start[3], const float end[3], std::vector<PathPoint>* out) const;

  // ---- persistence ----
  bool save(std::vector<uint8_t>* bytes) const;
  bool load(const uint8_t* data, size_t size, std::string* error = nullptr);   // replaces the mesh; no geometry source (set_source to enable rebuilds)
  void set_source(GeometrySource source);

  // ---- inspection (debug drawing, tests) ----
  struct PolyInfo { float corner[4][3]; uint8_t area; PolyRef ref; };   // corners counter-clockwise from above: (x0,z0) (x0,z1) (x1,z1) (x1,z0)
  void polygons(std::vector<PolyInfo>* out) const;
  size_t polygon_count() const;
  // Portal count of a polygon (diagnostics).
  uint32_t neighbour_count(PolyRef ref) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ignis::nav
