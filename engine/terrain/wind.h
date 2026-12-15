// Wind: one global wind field per world (a `Wind` entity) with gusts and turbulence, a coarse 3D flow solve around the terrain that shelters valleys and lee
// slopes, and the pieces that use it: vertex sway for foliage materials (shaders; see WindFrame in render/scene_view.h), bodies with `WindDrag`, and
// anything that calls WindSystem::sample (particles, scripts).
//
// The field (identical in the shaders and in wind_at): with d the unit direction, s the speed, t the time and `shelter` the terrain flow factor at the point,
//   gust  = (0.5 + 0.5 sin(dot(d, p.xz) * gust_scale - t * gust_speed))^2
//   v.xz  = shelter * d * s * (1 + gust_strength * (2 gust - 1)) + turbulence * s * |shelter| * (sin(...), sin(...))
// so the mean is the speed, gusts travel along the wind and turbulence is a swirl that does not travel.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

#include "core/ecs.h"
#include "physics/physics.h"
#include "render/scene_view.h"
#include "scene/scene.h"
#include "terrain/terrain_scene.h"

namespace ignis::terrain {

struct Wind {
  float direction = 0.f;          // degrees: the way the wind blows, 0 = +X, 90 = +Z
  float speed = 6.f;              // m/s
  float gust_strength = 0.5f;     // 0..1 of the speed
  float gust_speed = 1.2f;        // rad/s
  float gust_scale = 0.08f;       // rad/m along the wind (wavelength 2 pi / scale)
  float turbulence = 0.25f;       // 0..1 of the speed
  float turbulence_scale = 0.35f; // rad/m
  uint32_t shelter = 1;           // 1 = solve the flow around the terrain (shelter map); 0 = uniform field
  float shelter_height = 6.f;     // m above the ground the shelter map is taken at
  float grid_cell = 4.f;          // m: resolution of the flow solve
  uint32_t paused = 0;            // 1 = time stands still
  uint32_t ready = 0;             // state (written by the system): the shelter map is current
};
// Bodies with this component are pushed by the wind: velocity relaxes towards the wind at `drag` / mass per second (0 = unaffected).
struct WindDrag { float drag = 1.f; };
struct WindComponents { ComponentId wind, drag; };
WindComponents register_wind_components(World& world, SceneSchema& schema);

// The CPU twin of the shaders' field. `shelter` is the (vector) factor from the shelter map, (d.x, d.z) when there is none. phase decorrelates turbulence per instance.
void wind_field(const Wind& w, float x, float z, float t, const float shelter[2], float phase, float out_xz[2]);

// The first Wind's mean velocity (direction * speed, x and z; zero without one or while paused): what the cloud deck drifts with.
void mean_wind(World& world, float out_xz[2]);
// Sets the speed and gust strength of the first Wind (the weather drives them, sky/weather.h); false when there is none. Ignores
// values that are not finite.
bool set_wind_strength(World& world, float speed, float gust_strength);

// 3D flow around obstacles by pressure projection (potential flow: no viscosity, so no wakes, but valleys and lee sides lose wind and the flow bends around hills).
struct WindGrid {
  uint32_t nx = 0, ny = 0, nz = 0;
  float cell = 4.f;
  float origin[3] = {0, 0, 0};
  std::vector<uint8_t> solid;
  std::vector<float> u, v, w;  // velocity per unit free-stream speed
  size_t index(uint32_t x, uint32_t y, uint32_t z) const { return (size_t(y) * nz + z) * nx + x; }
};
// Sets up the grid over [x0, x1] x [z0, z1] up to y1 (solid below ground(x, z)); `dir` is the unit free-stream direction in x, z.
void wind_grid_build(WindGrid* g, float x0, float z0, float x1, float z1, float y0, float y1, float cell, const std::function<float(float, float)>& ground);
void wind_grid_solve(WindGrid* g, const float dir[2], int iterations);
// Velocity (x, z) per unit free-stream speed at `height` above the ground of each column -> out[(k * nx + i) * 2], nx * nz entries.
void wind_grid_map(const WindGrid& g, float height, const std::function<float(float, float)>& ground, std::vector<float>* out);

class WindSystem {
 public:
  // Advances time, keeps the shelter map up to date (terrain edits / direction changes re-solve after a short quiet time), pushes bodies with WindDrag.
  // `terrain` may be null (no shelter). Returns true when the frame data changed (always while a Wind entity exists).
  bool update(World& world, const TerrainSystem* terrain, float dt);
  const WindFrame* frame() const { return active_ ? &frame_ : nullptr; }   // pass as SceneRenderOptions::wind
  // World wind velocity at a point now (m/s); zero without a Wind entity.
  void sample(float x, float y, float z, float out[3], float phase = 0.f) const;
  bool active() const { return active_; }
  float time() const { return time_; }
  uint32_t solves() const { return solves_; }
  uint32_t shelter_nx() const { return frame_.map_nx; }

 private:
  void solve(World&, const TerrainSystem*, const Wind&);
  bool active_ = false;
  float time_ = 0.f;
  WindFrame frame_;
  Wind params_{};
  float shelter_origin_[2] = {0, 0}, shelter_cell_ = 1.f;
  std::vector<uint32_t> terrain_revs_;
  float quiet_ = 0.f;
  bool dirty_ = true, solved_ = false;
  uint32_t solves_ = 0;
};

}  // namespace ignis::terrain
