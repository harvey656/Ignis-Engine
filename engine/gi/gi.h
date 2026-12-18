// Lumina GI: dynamic diffuse global illumination from a grid of irradiance probes (in the style of DDGI).
//
// Each probe traces rays into the scene (TraceScene: a BVH over world-space triangles, on the CPU), shades what they hit with the
// direct lights, emissive surfaces and the previous probe values (so light bounces on with every update), and lets rays that escape
// see the sky. A probe keeps, per direction (octahedral map), the cosine-weighted average of the incoming light (irradiance / pi, the
// unit envDiffuse uses in mesh.frag) and the mean distance and squared distance to geometry, which hides probes behind walls when
// a surface samples the grid (Chebyshev test). Updates are spread over frames (`budget` probes at a time) and blended over time.
//
// Stage 1 (this file) is the CPU core; the renderers sample the atlases from stage 2 on. See docs/GLOBAL_ILLUMINATION.md.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "scene/transform.h"

namespace ignis {
class JobSystem;
}

namespace ignis::gi {

struct V3 {
  float x = 0, y = 0, z = 0;
};
inline V3 v3(float x, float y, float z) { return {x, y, z}; }
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline V3 operator*(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a);
V3 normalize(V3 a);

// What a surface gives back: diffuse albedo (linear) and emitted radiance.
struct Material {
  V3 albedo{0.8f, 0.8f, 0.8f};
  V3 emissive{};
};

struct Hit {
  float t = 0;
  uint32_t triangle = 0;
  uint32_t material = 0;
  V3 normal;           // geometric, unit, facing the ray's origin side for front hits
  bool front = true;   // false: the ray hit the triangle's back (counter-clockwise front faces)
};

// The scene the probes see: triangles in world space, each with a material; a bounding volume hierarchy over them.
class TraceScene {
public:
  void clear();
  uint32_t add_material(const Material& m);
  // Positions (xyz, `stride` floats apart), a triangle list (CCW front faces), placed by `world`. Two-sided triangles count both
  // sides as front.
  void add_mesh(const float* positions, uint32_t vertex_count, uint32_t stride, const uint32_t* indices, uint32_t index_count, const Mat4& world,
                uint32_t material, bool two_sided = false);
  void add_triangle(V3 a, V3 b, V3 c, uint32_t material, bool two_sided = false);
  void build();   // after adding; trace() needs it

  bool trace(V3 origin, V3 dir, float tmax, Hit* hit) const;   // the closest hit within tmax (dir: unit)
  bool occluded(V3 origin, V3 dir, float tmax) const;           // any hit within tmax
  const Material& material(uint32_t i) const { return materials_[i]; }
  size_t triangle_count() const { return tris_.size(); }
  bool built() const { return built_; }
  void bounds(V3* lo, V3* hi) const;

private:
  struct Tri {
    V3 a, e1, e2;
    uint32_t material;
    bool two_sided;
  };
  struct Node {
    V3 lo, hi;
    uint32_t first;   // leaf: first triangle; inner: right child (left is the next node)
    uint32_t count;   // 0: inner
  };
  uint32_t build_node(uint32_t first, uint32_t count, int depth);
  template <bool AnyHit>
  bool walk(V3 o, V3 d, float tmax, Hit* hit) const;

  std::vector<Material> materials_;
  std::vector<Tri> tris_;
  std::vector<Node> nodes_;
  bool built_ = false;
};

// The light that reaches what the rays hit.
struct Lights {
  struct Directional {
    V3 direction{0, -1, 0};   // where the light travels (as Light: down its -Z axis)
    V3 color{1, 1, 1};        // colour * intensity (irradiance on a surface facing it)
    bool shadows = true;
  };
  struct Point {
    V3 position;
    V3 color{1, 1, 1};        // colour * intensity
    float range = 10.f;       // 0: no limit (inverse square only)
    V3 direction{0, 0, -1};   // spot lights: where it points
    // Spot cone as the renderers have it (SceneLight): attenuation clamp(cos(angle to direction) * spot_scale + spot_offset, 0, 1)^2. 0, 1: a point light.
    float spot_scale = 0, spot_offset = 1;
    bool shadows = true;
  };
  std::vector<Directional> directional;
  std::vector<Point> points;
  // Radiance of the sky in direction d (rays that leave the scene). Null: black.
  std::function<V3(V3 d)> sky;
};

struct VolumeDesc {
  V3 origin;                       // the first probe
  V3 spacing{2, 2, 2};             // between probes (m)
  uint32_t counts[3] = {8, 4, 8};  // probes along x, y, z
  uint32_t rays = 128;             // per probe update
  float hysteresis = 0.95f;        // how much of the old value an update keeps (0: none)
  float max_distance = 0;          // rays further than this see the sky; 0: 1.5 x the largest spacing x the largest count
  float normal_bias = 0.25f;       // sampling: offsets from the surface, in units of the smallest spacing
  float view_bias = 0.25f;
  float backface_limit = 0.25f;    // a probe whose rays hit back faces more often than this is inside geometry: not used
  uint64_t seed = 1;
};

constexpr int kIrradianceTexels = 6;   // interior of a probe's irradiance tile (the tile has a one-texel border: 8 x 8)
constexpr int kDistanceTexels = 14;    // interior of a probe's distance tile (16 x 16)

struct UpdateStats {
  uint32_t probes = 0;
  uint64_t rays = 0;
  uint32_t inactive = 0;   // probes found inside geometry (of all probes)
};

class ProbeVolume {
public:
  explicit ProbeVolume(const VolumeDesc& desc);
  const VolumeDesc& desc() const { return desc_; }
  uint32_t probe_count() const { return uint32_t(state_.size()); }
  V3 probe_position(uint32_t probe) const;
  bool probe_active(uint32_t probe) const { return state_[probe].active; }
  uint32_t probe_updates(uint32_t probe) const { return state_[probe].updates; }

  // Traces `budget` probes (round robin, all of them with 0) and blends the results in. Probes use the previous values of the other
  // probes for light that bounces, so repeated updates converge to multiple bounces.
  UpdateStats update(const TraceScene& scene, const Lights& lights, uint32_t budget = 0, JobSystem* jobs = nullptr);
  void reset();   // forget everything (after a big change)

  // Irradiance / pi arriving at P on a surface with normal N (unit), seen from `view` (unit, from the eye to P; zero: none), from the
  // probes around P with visibility weighting. *coverage (optional): 1 inside the volume, falling to 0 outside it (blend with
  // another source of ambient light there).
  V3 irradiance(V3 P, V3 N, V3 view = {}, float* coverage = nullptr) const;
  V3 probe_irradiance(uint32_t probe, V3 dir) const;   // one probe's value for direction dir (bilinear on its map)
  V3 probe_distance(uint32_t probe, V3 dir) const;     // (mean, mean of squares, 0)

  // Atlases for the renderers: probe (x, y, z) has tile column x + y * counts[0] and row z. Irradiance: RGBA float (a: 1 for active
  // probes, 0 for inactive), 8 x 8 texels a probe; distance: RG float, 16 x 16 a probe. Borders repeat the opposite edge as octahedral
  // maps need for bilinear filtering. `version` changes with every update.
  uint32_t irradiance_width() const { return tiles_x_ * (kIrradianceTexels + 2); }
  uint32_t irradiance_height() const { return tiles_y_ * (kIrradianceTexels + 2); }
  uint32_t distance_width() const { return tiles_x_ * (kDistanceTexels + 2); }
  uint32_t distance_height() const { return tiles_y_ * (kDistanceTexels + 2); }
  const std::vector<float>& irradiance_atlas() const { return irr_atlas_; }
  const std::vector<float>& distance_atlas() const { return dist_atlas_; }
  uint64_t version() const { return version_; }

private:
  struct Probe {
    std::vector<V3> irr;          // kIrradianceTexels^2
    std::vector<float> d1, d2;    // kDistanceTexels^2
    uint32_t updates = 0;
    bool active = true;
  };
  void write_tiles(uint32_t probe);
  float max_distance() const;

  VolumeDesc desc_;
  std::vector<Probe> state_;
  uint32_t next_ = 0;
  uint64_t frame_ = 0;
  uint64_t version_ = 0;
  uint32_t tiles_x_ = 0, tiles_y_ = 0;
  std::vector<float> irr_atlas_, dist_atlas_;
};

// Octahedral mapping of unit directions to [-1, 1]^2 and back.
void oct_encode(V3 d, float* u, float* v);
V3 oct_decode(float u, float v);

}  // namespace ignis::gi
