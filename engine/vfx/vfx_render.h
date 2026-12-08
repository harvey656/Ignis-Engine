// Turns live particles into the renderer's ParticleFrame (render/particle_view.h): evaluates the over-lifetime curves and the colour gradient,
// applies the component's tint, converts local-space particles to world space, picks flipbook frames and orders instances when asked.
#pragma once
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <tuple>

#include "render/particle_view.h"
#include "vfx/vfx_scene.h"

namespace ignis::vfx {

// Position history of the particles of ribbon emitters (the builder appends to it every frame; keep one per renderer and pass it in the options).
// Trails of particles that died keep fading until their points are older than the emitter's trail lifetime.
class TrailStore {
public:
  void begin_frame(float dt);   // advances the clock by dt, forgets trails nobody has fed for longer than their lifetime
  size_t count() const { return trails_.size(); }
  void clear() { trails_.clear(); }

  struct Point { float pos[3]; float t; };
  struct Trail {
    std::deque<Point> pts;
    float color[4] = {1, 1, 1, 1};
    float size = 1.f, ttl = 0.5f;
    float head[3] = {0, 0, 0};
    float last_fed = 0.f;
    uint64_t stamp = 0;
  };
  using Key = std::tuple<const void*, uint32_t, uint32_t>;  // effect instance, emitter, particle id
  Trail& get(const void* effect, uint32_t emitter, uint32_t id) { return trails_[Key{effect, emitter, id}]; }
  std::map<Key, Trail>& all() { return trails_; }
  float now() const { return now_; }
  uint64_t stamp() const { return stamp_; }

private:
  std::map<Key, Trail> trails_;
  float now_ = 0.f;
  uint64_t stamp_ = 0;
};

struct ParticleBuildOptions {
  // Maps an emitter's `render.texture` path to a SceneAssets material whose base-colour texture is the sprite (kNoAsset: draw the soft dot).
  // Called once per batch per frame: cache the lookups.
  std::function<uint32_t(const std::string& texture)> material;
  // Maps an emitter's `render.mesh` glTF path (mode "mesh") to a SceneAssets mesh index (kNoAsset: skip the emitter). Called once per emitter per frame.
  std::function<uint32_t(const std::string& path)> mesh;
  // Ribbon emitters need the history of their particles: without a store they draw nothing. `dt` is the time since the previous build (advances the store).
  TrailStore* trails = nullptr;
  float dt = 0.f;
  uint32_t max_particles = 1u << 20;   // instances beyond this are dropped (newest emitters first lose nothing: batches are cut off in order)
};

// Appends the particles of one running effect. `view` is the camera's view matrix (world -> camera), used for sorting.
// A GPU-simulated effect (def().simulation == Gpu) contributes a GpuParticleSet instead (taking the instance's recorded steps: a frame that is built but
// never rendered loses them, and the particles just skip that time).
void append_particles(EffectInstance& effect, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out);
// Clears `out`, then appends every instance of the system (components first, then spawned effects).
void build_particle_frame(const VfxSystem& system, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out);

// The colour / size of a particle at its current age (what append_particles writes): exposed for tests and for tools that draw particles themselves.
void evaluate_particle(const EmitterDef& def, const Particle& p, const float tint[4], float* size, float color[4]);

}  // namespace ignis::vfx
