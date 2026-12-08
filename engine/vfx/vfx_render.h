// Turns live particles into the renderer's ParticleFrame (render/particle_view.h): evaluates the over-lifetime curves and the colour gradient,
// applies the component's tint, converts local-space particles to world space, picks flipbook frames and orders instances when asked.
#pragma once
#include <functional>
#include <string>

#include "render/particle_view.h"
#include "vfx/vfx_scene.h"

namespace ignis::vfx {

struct ParticleBuildOptions {
  // Maps an emitter's `render.texture` path to a SceneAssets material whose base-colour texture is the sprite (kNoAsset: draw the soft dot).
  // Called once per batch per frame: cache the lookups.
  std::function<uint32_t(const std::string& texture)> material;
  uint32_t max_particles = 1u << 20;   // instances beyond this are dropped (newest emitters first lose nothing: batches are cut off in order)
};

// Appends the particles of one running effect. `view` is the camera's view matrix (world -> camera), used for sorting.
void append_particles(const EffectInstance& effect, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out);
// Clears `out`, then appends every instance of the system (components first, then spawned effects).
void build_particle_frame(const VfxSystem& system, const Mat4& view, const ParticleBuildOptions& opt, ParticleFrame* out);

// The colour / size of a particle at its current age (what append_particles writes): exposed for tests and for tools that draw particles themselves.
void evaluate_particle(const EmitterDef& def, const Particle& p, const float tint[4], float* size, float color[4]);

}  // namespace ignis::vfx
