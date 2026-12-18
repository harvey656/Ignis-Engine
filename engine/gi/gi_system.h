// Lumina GI in a running scene (docs/GLOBAL_ILLUMINATION.md): finds the first enabled GiVolume, builds the trace scene from the world's meshes
// (rebuilt when they move or change), traces a share of the probes every frame with the scene's lights and sky, and gives the renderers the
// probe atlases (GiFrame, render/scene_view.h).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "core/ecs.h"
#include "gi/gi.h"
#include "render/scene_view.h"

namespace ignis {
class JobSystem;
struct SceneAssets;

// Scalability: scales a volume's work as authored (High) down or up.
//   Low: half the rays and probes per frame, at most 2 levels, no rough reflections (specular occlusion stays).
//   Medium: three quarters of the rays and probes per frame.   High: as authored.   Epic: 1.5 x the rays, twice the probes per frame.
enum class GiQuality : uint32_t { Low = 0, Medium = 1, High = 2, Epic = 3 };
const char* gi_quality_name(GiQuality q);
bool parse_gi_quality(const char* s, GiQuality* out);   // "low", "medium", "high", "epic" (or 0..3)

class GiSystem {
public:
  struct Stats {
    uint32_t probes = 0, active_probes = 0;   // of all levels
    uint32_t levels = 0;
    bool reflections = false;                 // rough reflections from the probes in use
    uint32_t last_probes = 0;                 // traced in the last update
    uint32_t relocated = 0;                   // probes moved since the volume was made
    uint32_t scrolled = 0;                    // probes that came into range as the levels followed the camera
    uint64_t probe_updates = 0;               // since the volume was made
    size_t triangles = 0;                     // in the trace scene
    uint32_t scene_builds = 0, volume_builds = 0;
    float last_ms = 0.f;                      // the last update's time
  };
  // Call once a frame after the render options are set up (lights and the sky are read from `ro`: env, the physical sky's environment).
  // `eye`: the camera position (volumes with follow_camera centre on it; it also centres the region the scene is gathered from).
  void update(World& world, const SceneAssets& assets, const SceneRenderOptions& ro, JobSystem* jobs = nullptr, const float* eye = nullptr);
  // The ground (terrains): height and albedo (linear) at (x, z); false where there is none. With it, the ground under the volume is sampled
  // into the trace scene as a coarse grid, and entities `skip` says yes to (the terrain's own chunk meshes) are left out.
  using Ground = std::function<bool(float x, float z, float* height, float albedo[3])>;
  void set_ground(Ground ground, std::function<bool(Entity)> skip = {}) { ground_ = std::move(ground); skip_ = std::move(skip); scene_hash_ = 0; }
  const GiFrame* frame() const { return volume_ ? &frame_ : nullptr; }   // null without a volume
  void apply(SceneRenderOptions* ro) const { ro->gi = frame(); }
  const gi::ProbeCascades* volume() const { return volume_.get(); }
  // The light the probes give at P on a surface facing N (irradiance / pi times the volume's intensity), and how much they cover P (0: none).
  gi::V3 sample(gi::V3 P, gi::V3 N, float* coverage) const;
  const Stats& stats() const { return stats_; }
  void reset();   // forget the volume and the scene (rebuilt on the next update)
  // Full updates of every probe when a volume is (re)made, so the first frames are already lit (2 by default; 0: build up over frames).
  void set_warm_updates(uint32_t n) { warm_ = n; }
  void set_quality(GiQuality q) { quality_ = q; }
  GiQuality quality() const { return quality_; }

private:
  void build_scene(World& world, const SceneAssets& assets, const float lo[3], const float hi[3]);
  void publish();
  void update_bounds(const SceneAssets& assets);
  bool in_region(uint32_t mesh, const Mat4& m, const float lo[3], const float hi[3]) const;
  std::unique_ptr<gi::ProbeCascades> volume_;
  Ground ground_;
  std::function<bool(Entity)> skip_;
  std::vector<float> mesh_bounds_;   // per mesh: min xyz, max xyz (local)
  std::vector<size_t> mesh_vcount_;  // the vertex count the bounds were made from
  float region_[6] = {};             // the box the trace scene was gathered from
  float ms_per_probe_ = 0.f;
  float ground_step_ = 1.f;
  gi::TraceScene scene_;
  uint64_t scene_hash_ = 0, desc_hash_ = 0;
  GiFrame frame_;
  TextureData irr_tex_, dist_tex_;
  Stats stats_;
  uint32_t warm_ = 2;
  float intensity_ = 1.f;
  GiQuality quality_ = GiQuality::High;
};

}  // namespace ignis
