// GPU particle simulation: the data a scene renderer needs to integrate particles in compute shaders (render-agnostic; shaders/particle_sim.comp and the HLSL
// twin read exactly these layouts). The CPU spawns (see vfx/sim.h GpuStream); the GPU replays each recorded step: advance every live particle of the emitter
// by dt, then create the spawns. A final kernel turns the state into ParticleInstance records (curves, gradient, tint, flipbook) that the particle draw reads
// as its vertex buffer, so the particles never come back to the CPU.
#pragma once
#include <cstdint>
#include <vector>


namespace ignis {
namespace gpu_particles {

constexpr uint32_t kStateWords = 18;     // one particle (vfx/sim.h Particle, 72 bytes): pos[3] age vel[3] life color[4] size rot angvel id hits rnd
constexpr uint32_t kInstanceWords = 16;  // ParticleInstance
constexpr uint32_t kSpawnWords = 21;     // slot (uint) adv t_now, then the 18 state words
constexpr uint32_t kStepWords = 16;      // dt t0 pad pad, then attractor positions[4][3]
constexpr uint32_t kMaxKeys = 8;         // keys per curve / gradient
constexpr uint32_t kMaxAttractors = 4;
constexpr uint32_t kCurveWords = 2 + 2 * kMaxKeys;      // n (uint), smooth (uint), then (t, v) pairs
constexpr uint32_t kGradientWords = 1 + 5 * kMaxKeys;   // n (uint), then (t, r, g, b, a)

// Emitter parameter block: float offsets (uint fields are stored as raw bits). Mirrored by the `P_*` constants of the shaders.
namespace param {
constexpr uint32_t Gravity = 0;        // xyz
constexpr uint32_t Drag = 3;
constexpr uint32_t TurbStrength = 4, TurbFreq = 5, TurbScroll = 6 /* xyz */, TurbOctaves = 9;
constexpr uint32_t AttCount = 10;
constexpr uint32_t Att = 11;           // 4 x (strength, radius, swirl, kill_radius)
constexpr uint32_t ColMode = 27;       // 0 none, 1 plane
constexpr uint32_t ColNormal = 28;     // xyz
constexpr uint32_t ColOffset = 31, ColBounce = 32, ColFriction = 33, ColLifeLoss = 34, ColRadius = 35, ColKill = 36, ColMaxHits = 37;
constexpr uint32_t SpeedCurve = 38, SpinCurve = 56, SizeCurve = 74;  // kCurveWords each
constexpr uint32_t Gradient = 92;      // kGradientWords
constexpr uint32_t FlipCols = 133, FlipRows = 134, FlipFps = 135;
constexpr uint32_t Local = 136;        // uint: 1 = particles are in the emitter's frame (World applies when building instances)
constexpr uint32_t Tint = 137;         // rgba
constexpr uint32_t World = 141;        // 16 floats, column-major
constexpr uint32_t Words = 160;
static_assert(SpeedCurve + kCurveWords == SpinCurve && SpinCurve + kCurveWords == SizeCurve && SizeCurve + kCurveWords == Gradient);
static_assert(Gradient + kGradientWords == FlipCols && Tint + 4 == World && World + 16 <= Words);
}  // namespace param

}  // namespace gpu_particles

}  // namespace ignis
