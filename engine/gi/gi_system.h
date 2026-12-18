// Lumina GI in a running scene (docs/GLOBAL_ILLUMINATION.md): finds the first enabled GiVolume, builds the trace scene from the world's meshes
// (rebuilt when they move or change), traces a share of the probes every frame with the scene's lights and sky, and gives the renderers the
// probe atlases (GiFrame, render/scene_view.h).
#pragma once
#include <cstdint>
#include <memory>

#include "core/ecs.h"
#include "gi/gi.h"
#include "render/scene_view.h"

namespace ignis {
class JobSystem;
struct SceneAssets;

class GiSystem {
public:
  struct Stats {
    uint32_t probes = 0, active_probes = 0;   // of the volume
    uint64_t probe_updates = 0;               // since the volume was made
    size_t triangles = 0;                     // in the trace scene
    uint32_t scene_builds = 0, volume_builds = 0;
    float last_ms = 0.f;                      // the last update's time
  };
  // Call once a frame after the render options are set up (lights and the sky are read from `ro`: env, the physical sky's environment).
  void update(World& world, const SceneAssets& assets, const SceneRenderOptions& ro, JobSystem* jobs = nullptr);
  const GiFrame* frame() const { return volume_ ? &frame_ : nullptr; }   // null without a volume
  void apply(SceneRenderOptions* ro) const { ro->gi = frame(); }
  const gi::ProbeVolume* volume() const { return volume_.get(); }
  const Stats& stats() const { return stats_; }
  void reset();   // forget the volume and the scene (rebuilt on the next update)
  // Full updates of every probe when a volume is (re)made, so the first frames are already lit (2 by default; 0: build up over frames).
  void set_warm_updates(uint32_t n) { warm_ = n; }

private:
  void build_scene(World& world, const SceneAssets& assets);
  void publish();
  std::unique_ptr<gi::ProbeVolume> volume_;
  gi::TraceScene scene_;
  uint64_t scene_hash_ = 0, desc_hash_ = 0;
  GiFrame frame_;
  TextureData irr_tex_, dist_tex_;
  Stats stats_;
  uint32_t warm_ = 2;
};

}  // namespace ignis
