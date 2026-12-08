// Renderer-facing particle data: what the particle system hands to a scene renderer each frame (render-agnostic; no dependency on engine/vfx).
//
// A ParticleFrame is a flat list of instances (one per live particle, already evaluated: curves, gradient, tint, world space) and the batches that
// partition it (one per emitter: they share a sprite, blend mode and flipbook). The renderer draws every batch as camera-facing quads
// (billboards) or velocity-aligned quads (stretched billboards) inside the forward pass after the opaque and alpha-blended meshes, depth-tested
// against the scene but not writing depth; batches are drawn in order, instances within a batch in order (the builder sorts when asked).
#pragma once
#include <cstdint>
#include <vector>

#include "render/particle_gpu.h"
#include "render/scene_assets.h"

namespace ignis {

// 64 bytes: one vertex-buffer element per particle (per-instance vertex input on both backends).
struct ParticleInstance {
  float pos[3];
  float size;        // quad edge length in metres
  float color[4];    // linear RGBA (values above 1 are HDR intensity); premultiplied alpha is the batch's blend choice, not baked here
  float vel[3];      // world velocity: orients and lengthens stretched billboards
  float rot;         // radians (billboards)
  float frame;       // flipbook frame (fractional part blends with the next frame)
  float pad[3];
};
static_assert(sizeof(ParticleInstance) == 64);

enum class ParticleBlend : uint32_t { Alpha = 0, Additive = 1, Premultiplied = 2 };
enum class ParticleMode : uint32_t { Billboard = 0, Stretched = 1 };

struct ParticleBatch {
  uint32_t first = 0, count = 0;           // instance range
  uint32_t material = kNoAsset;            // SceneAssets::materials index whose base-colour texture is the sprite (kNoAsset: a soft round dot)
  ParticleMode mode = ParticleMode::Billboard;
  ParticleBlend blend = ParticleBlend::Alpha;
  uint32_t columns = 1, rows = 1;          // flipbook grid
  float soft_distance = 0.f;               // metres over which the sprite fades out against opaque geometry behind it (0 = hard edge)
  float stretch_speed = 0.05f, stretch_length = 1.f;  // stretched: quad length = size * stretch_length + |velocity| * stretch_speed
  bool ribbon = false;                     // quads are trail segments: the untextured soft dot fades across the width only, so segments join seamlessly
  bool lit = false;                        // shaded by the scene's lights (a sphere-shaped normal over the quad) instead of drawn emissive
};

// A particle drawn as a mesh: a regular scene draw (lit by the scene's lights, shadow-free, not a caster) with the particle's colour multiplied into
// the material's base colour. A colour alpha below 1 turns an opaque material into an alpha-blended one for that draw.
struct ParticleMesh {
  uint32_t mesh = kNoAsset;      // SceneAssets::meshes index
  uint32_t material = kNoAsset;  // kNoAsset: each submesh's own material
  float model[16];               // column-major world matrix
  float color[4];                // linear RGBA multiplied into the base colour
};

// A light a particle carries (a point light, added to the scene's lights after the world's own; at most sceneblock::kMaxLights in total).
struct ParticleLight {
  float position[3];
  float range;                   // metres (0 = unbounded inverse-square)
  float radiance[3];             // colour * intensity
};

// One emitter's work for this frame.
struct GpuEmitterRun {
  uint32_t capacity = 0;             // slots (the emitter's max_particles)
  ParticleBatch batch;               // how it is drawn (first / count are filled in by the renderer: the whole instance buffer)
  // [gpu_particles::param::Words floats of parameters][for each step: kStepWords floats, then its spawns, kSpawnWords floats each]
  std::vector<float> data;
  struct Step { uint32_t offset; uint32_t spawns; float dt; };   // offset: floats from the start of `data`
  std::vector<Step> steps;
};

// One effect instance (key identifies it across frames; the renderer keeps its state buffers while the key keeps appearing).
struct GpuParticleSet {
  uint64_t key = 0;
  bool reset = false;                // clear every particle before the steps
  std::vector<GpuEmitterRun> emitters;
};

struct ParticleFrame {
  std::vector<ParticleInstance> instances;
  std::vector<ParticleBatch> batches;
  std::vector<ParticleMesh> meshes;
  std::vector<ParticleLight> lights;
  std::vector<GpuParticleSet> gpu;   // GPU-simulated effects (see render/particle_gpu.h)
  void clear() { instances.clear(); batches.clear(); meshes.clear(); lights.clear(); gpu.clear(); }
  bool empty() const { return instances.empty() || batches.empty(); }  // no sprite quads (meshes and lights are separate)
  bool any_soft() const {
    for (const auto& b : batches)
      if (b.count && b.soft_distance > 0.f) return true;
    for (const auto& set : gpu)
      for (const auto& e : set.emitters)
        if (e.batch.soft_distance > 0.f) return true;
    return false;
  }
};

// Push / root constants of a particle draw (96 bytes on both backends).
struct ParticleConstants {
  float right[3];
  float near_plane;
  float up[3];
  float far_plane;
  uint32_t texture;      // bindless slot of the sprite (~0 = soft dot)
  uint32_t depth;        // bindless slot of the scene depth image (r = clip depth), ~0 = none
  uint32_t columns, rows;
  float soft_distance, stretch_speed, stretch_length;
  uint32_t flags;        // kParticleOrtho | kParticlePremultiplied | kParticleStretched | kParticleLit | kParticleRibbon
  float pad[8];
};
static_assert(sizeof(ParticleConstants) == 96);
constexpr uint32_t kParticleOrtho = 1, kParticlePremultiplied = 2, kParticleStretched = 4, kParticleLit = 8, kParticleRibbon = 16;

// Near / far of a perspective or orthographic projection with clip depth 0..1 (false if neither).
inline bool particle_near_far(const float* proj /* column-major */, float* n, float* f, bool* ortho) {
  const float a = proj[10], b = proj[14];
  if (a > -1e-12f && a < 1e-12f) return false;
  if (proj[11] < -0.5f) {  // perspective: w = -z
    if (a + 1.f > -1e-12f && a + 1.f < 1e-12f) return false;
    *n = b / a;
    *f = b / (a + 1.f);
    *ortho = false;
  } else {                 // orthographic: z' = a z + b, a = -1 / (f - n), b = -n / (f - n)
    *n = b / a;
    *f = *n - 1.f / a;
    *ortho = true;
  }
  return *n >= 0.f && *f > *n;
}

}  // namespace ignis
