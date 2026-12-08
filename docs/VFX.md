# Particle VFX

Status: **in progress.** This page documents what exists today; sections for rendering, the GPU simulation, the editor and the script ABI are added as those land.

| Part | State |
| --- | --- |
| `.vfx` data model + JSON (`engine/vfx/vfx.h`) | done |
| CPU reference simulation (`engine/vfx/sim.h`) | done |
| `ParticleEmitter` component, `VfxLibrary`, `VfxSystem`, physics collisions (`engine/vfx/vfx_scene.h`) | done |
| Rendering (Vulkan, D3D12), lights, ribbons, mesh particles | not yet |
| GPU compute simulation | not yet |
| Editor preview / curve editing, script ABI (C / Rust), audio hooks | not yet |

## Model

An **effect** (`.vfx`) is a set of **emitters** that share a clock (`duration`, `loop`, `prewarm`). An emitter spawns particles from a **shape** (point, sphere, box, cone, disc, mesh surface), by a **rate**, a **rate over distance** moved, timed **bursts** (count range, cycles, interval, probability), `burst()` calls, or **sub-emitter** triggers (on a particle's birth, death or collision). Particles are moved by gravity, linear drag, turbulence noise and attractors (point attract / repel / swirl / kill radius), and can collide with a plane or, through `PhysicsWorld::raycast`, with the physics colliders (bounce, friction, lifetime loss, kill, max hits). Size, speed and spin are multiplied by **curves over normalised lifetime**; colour by a **gradient**. Every key of the format is documented in the header comment of `engine/vfx/vfx.h`; unknown keys are an error.

Events (birth / death / collision, per emitter `events` mask) are recorded with world position, velocity and impact speed; `VfxSystem::on_event` receives them. Sound hooks (`sounds`) and sub-emitters add the kinds they need to the mask automatically.

## Simulation (CPU reference)

* Deterministic for `(effect, seed, sequence of update(dt))`; `play()` restarts the same sequence.
* Constant acceleration plus linear drag is integrated **in closed form** per step (exact for gravity + drag whatever `dt` is). Turbulence, attractors and collisions use sub-steps of at most 1/60 s.
* Particles spawned inside a step are advanced only for the rest of the step, so the count and positions do not depend on the frame rate (100/s for 2 s gives 199-200 at 30, 60 or 144 Hz).
* `speed_over_life` scales each step's displacement (and is the constant 1 when absent).
* World-space emitters keep particles in world space; `local_space` emitters keep them in the emitter's frame (forces and the collision plane are then in that frame; world collisions are not available there).
* A collision is detected on the step's segment, so a very fast particle cannot tunnel through a collider the ray hits; the impact time is interpolated linearly along the segment (error well under 1 % at 1/120 s steps, checked against the analytic bounce).
* Resting contact (impact speed below about `2 * |a_n| * dt`) is not an impact: no event, no hit count; the particle slides, with `friction * 10` per second of tangential damping.

## ECS

`ParticleEmitter { effect, time_scale, rate_scale, tint, seed, paused, no_autoplay, play, stop, burst, burst_emitter, playing, alive }` (omitted scene fields load as the defaults, e.g. `time_scale` 1). `play`, `stop` and `burst` are flags the system clears. `VfxSystem::update(dt)` runs after physics and `propagate_transforms()`; `spawn(path, matrix)` starts a fire-and-forget effect that removes itself when it has finished.

## Tests

`vfx` (CPU core) checks curves, the file format and its error messages, emission counts at several frame rates, ballistic motion with and without drag against the closed form, shape statistics (sphere radius distribution, box bounds, cone angle, spread cone, mesh area weighting), moving emitters, plane and physics-world bounces against the analytic impact time and speed, sub-emitter chains and determinism. `vfx_scene` covers the component, its flags, the library, one-shot effects, events and collisions against real `PhysicsWorld` colliders.

## Rendering (stage 2)

`VfxSystem::build()` (engine/vfx/vfx_render.h) turns the live particles into a render-agnostic `ParticleFrame` (instances plus one batch per emitter),
which `SceneRenderOptions::particles` hands to either backend. Particles are drawn in the forward pass after the blended scene geometry, depth-tested
against the opaque depth without writing it.

- **Modes**: billboards, stretched billboards (along the velocity), flipbooks with frame blending, `alpha` / `additive` / `premultiplied` blending, optional
  back-to-front sorting. The sprite texture is a SceneAssets material (`add_sprite_material`); no texture draws a soft round dot.
- **Soft particles** (`soft_distance`) fade against the depth pre-pass, which is forced on whenever a batch asks for it.
- **Tests**: `vulkan_particles` / `d3d12_particles` share `tests/particle_checks.h` (placement, rotation, flipbook, stretching, blend ordering, soft fade, depth
  test); the `vfx` hwcheck golden and the `run_vfx_vulkan` demo cover the whole path.
- **Limits so far**: mesh and ribbon modes, lit particles and particle lights are not drawn yet; particles are not in the TAA motion vectors. The D3D12 HLSL
  path is validated only by the Windows (WARP) CI job — it cannot be compiled on Linux.
