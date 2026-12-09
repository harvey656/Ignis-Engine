# Particle VFX

Status: **in progress.** This page documents what exists today; everything below is implemented.

| Part | State |
| --- | --- |
| `.vfx` data model + JSON (`engine/vfx/vfx.h`) | done |
| CPU reference simulation (`engine/vfx/sim.h`) | done |
| `ParticleEmitter` component, `VfxLibrary`, `VfxSystem`, physics collisions (`engine/vfx/vfx_scene.h`) | done |
| Rendering (Vulkan, D3D12), lights, ribbons, mesh particles | done |
| GPU compute simulation (Vulkan GLSL, D3D12 HLSL) | done |
| Audio hooks (`sounds`), script ABI (C / Rust), editor preview + curve editing | done |

## Model

An **effect** (`.vfx`) is a set of **emitters** that share a clock (`duration`, `loop`, `prewarm`). An emitter spawns particles from a **shape** (point, sphere, box, cone, disc, mesh surface), by a **rate**, a **rate over distance** moved, timed **bursts** (count range, cycles, interval, probability), `burst()` calls, or **sub-emitter** triggers (on a particle's birth, death or collision). Particles are moved by gravity, linear drag, turbulence noise and attractors (point attract / repel / swirl / kill radius), and can collide with a plane or, through `PhysicsWorld::raycast`, with the physics colliders (bounce, friction, lifetime loss, kill, max hits). Size, speed and spin are multiplied by **curves over normalised lifetime**; colour by a **gradient**. Every key of the format is documented in the header comment of `engine/vfx/vfx.h`; unknown keys are an error.

Events (birth / death / collision, per emitter `events` mask) are recorded with world position, velocity and impact speed; `VfxSystem::on_event` receives them. Sound hooks (`sounds`) and sub-emitters add the kinds they need to the mask automatically.

## Simulation (CPU reference)

* Deterministic for `(effect, seed, sequence of update(dt))`; `play()` restarts the same sequence.
* **Wind.** An emitter with `"wind": 1` (0..1) and `"drag" > 0` follows the global wind (`terrain/wind.h`): the host sets `EffectInstance::wind` (world m/s at the emitter, `VfxSystem::wind` samples it per instance each update) and the closed-form step gets the extra acceleration `drag * wind * velocity`, so the terminal velocity is the air's. Both the CPU and the GPU simulation use it (the GPU gets it through its gravity parameter).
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

## Rendering

`VfxSystem` runs the simulation; `build_particle_frame()` (engine/vfx/vfx_render.h) turns the live particles into a render-agnostic `ParticleFrame`
(sprite instances + batches, mesh particles, particle lights), which `SceneRenderOptions::particles` hands to either backend. Sprites are drawn in the
forward pass after the blended scene geometry, depth-tested against the opaque depth without writing it. `ParticleBuildOptions` supplies the asset lookups
(`material` for sprite textures, `mesh` for glTF paths) and, for ribbons, a `TrailStore` plus the frame's `dt`; `VfxHost::build(view, assets, dt)` does all of
it for `ignis_run`.

| `render.mode` | drawn as |
|---|---|
| `billboard` | camera-facing quad, rotated by the particle's spin; flipbook with frame blending |
| `stretched` | quad along the velocity: `length = size * length_scale + speed * speed_scale`, width = size, turned towards the camera |
| `mesh` | a scene mesh per particle (`render.mesh`, first mesh of the glTF): scale = size, tumbles around a per-particle axis by the spin angle |
| `ribbon` | a trail behind each particle: `trail.lifetime` seconds of history, `trail.width` x size at the head tapering to nothing, fading out; a point is recorded every `trail.min_distance` metres, at most `trail.max_points`. Trails of dead particles finish fading |
| `none` | not drawn (the emitter can still carry lights, sub-emitters and sounds) |

- **Blend**: `alpha`, `additive`, `premultiplied`; `sort` orders alpha-blended sprites back to front. **Soft particles** (`soft_distance`) fade against the
  depth pre-pass, which is forced on whenever a batch asks for it.
- **Lit sprites** (`render.lit`): the quad is shaded as a camera-facing sphere (wrapped diffuse) by the scene's lights and ambient/environment, the same light
  data as meshes. No specular and no shadows are received.
- **Mesh particles** go through the normal mesh path: lit PBR with the glTF's own materials, culled, depth-written. The particle's colour multiplies the
  material's base colour (each distinct colour, quantised to 1/32, gets a copy of the material in the frame's scene block); an alpha below 1 turns an opaque
  material into an alpha-blended one for that draw. They do not cast shadows and are not in TAA motion vectors.
- **Particle lights** (`light`): up to `max_lights` of an emitter's particles (a `fraction` of them, picked by particle id) become point lights with
  `intensity * intensity_over_life * particle alpha` (colour from the light or the particle). They join the scene's lights after the world's own, up to the
  renderer's 16-light limit, and cast no shadows.
- **Ribbon implementation note**: each trail segment is a velocity-stretched quad whose length is the segment, so ribbons reuse the sprite pipelines
  (texture, blend, soft particles, lit all work). Corners are not mitred: a sharp turn between two segments leaves a small wedge, and alpha-blended
  segments overlap slightly at joints (additive ribbons do not show it).

**Tests**: `vfx_render` (builder: curves, gradient, tint, flipbook, sorting, trail geometry / taper / fade / expiry, lights, mesh transforms),
`vulkan_particles` / `d3d12_particles` (placement, rotation, flipbook, stretching, blend ordering, soft fade, depth test, lit shading, particle lights on
scene geometry, mesh particles with tint and alpha) sharing `tests/particle_checks.h`, the `vfx` hwcheck golden and the `run_vfx_vulkan` demo (campfire:
lit smoke, flame light, sparks, streak ribbons, mesh chunks).

**Limits**: particles are not in the TAA motion vectors; no shadow receiving on sprites; ribbons have no mitred joins; mesh particles use the first mesh of
the glTF and a tumble axis chosen per particle (no velocity alignment). The D3D12 HLSL particle code is validated by the Windows (WARP) CI job only.

## GPU simulation

`"simulation": "gpu"` (effect level) integrates the particles in compute shaders on both backends (`shaders/particle_sim.comp`, and its HLSL twin `kParticleSimHlsl`
in the D3D12 scene renderer). The design keeps the CPU reference authoritative for everything random:

* The CPU still runs emission: the same RNG, rates, bursts, shapes and sub-frame spawn offsets as the CPU simulation. For every `update(dt)` it records a **step**
  (`dt`, clock, attractor positions) and the **spawns** of that step (slot, advance time, the complete initial particle). Nothing is read back.
* The GPU **replays** each step: kernel 0 advances every live slot by `dt` (closed-form gravity + drag, turbulence, attractors, plane collision, speed / spin
  curves, in sub-steps of at most 1/60 s, a line-by-line port of `EffectInstance::advance`), kernel 1 creates the spawns (advanced by their `adv`), and a final
  kernel writes the `ParticleInstance` records (size curve, colour gradient, tint, flipbook, local-space transform) into a buffer that the draw reads directly as
  its per-instance vertex buffer.
* The CPU chooses the slots (a free slot is one whose age has reached its lifetime; it tracks nominal ages and leaves a one-step cooling period), so the
  kernels never allocate. Per-frame data goes through a ring of upload buffers into one device buffer; all buffers live in the bindless buffer tables.

**Limits** (a `.vfx` that asks for more is rejected when it is loaded, with a message that names the key): no sub-emitters, events or sounds; no collisions with
the physics world (plane collision only); no ribbons, mesh particles or particle lights; no sorting (use additive or premultiplied blending); at most 4
attractors and 8 keys per curve or gradient. A frame that was built but never rendered loses its recorded steps (the emitter is reset when more than 1024
steps pile up); an effect is keyed by its instance, and its GPU buffers are freed after 4 frames without being drawn. The count of live particles is not known on
the CPU, so the draw issues one instance per slot (dead slots are zero-size quads).

**Tests**: `test_gpu_stream` (CPU-only: the recorded stream reproduces the CPU simulation's spawns exactly) in `vfx_render`; `vulkan_gpu_particles` and
`d3d12_gpu_particles` (shared `tests/gpu_particle_checks.h`) run four effects (gravity + drag, turbulence + attractors, plane collision with bounce, local-space
with curves / gradient / flipbook) as CPU and GPU simulations from the same seed, read the GPU's particle state back and compare particle by particle (by id:
>= 97 % within 2 mm / 2 ms, at most 2 % + 2 particles present on only one side, which is the frame a particle dies), then render both with additive blending and
require the images to agree (mean difference < 1/255). On lavapipe the kernels agree with the CPU to float rounding (worst error about 0). A mutation check (1 %
more drag in the shader) fails the test. `samples/assets/fx/swarm_gpu.vfx` is a 20,000-particle sample.

The D3D12 kernels were written without a D3D12 device to hand: the Windows (WARP) CI job is what validates them.

## Sound hooks

An emitter's `sounds` (`on`: birth / death / collision, `sound`, `volume_db`, `min_interval`, `min_speed`, `probability`) play when the matching event is recorded
(`vfx::SoundHooks`, engine/vfx/vfx_scene.h). A hook starts a sound when the event kind matches, a collision is at least `min_speed` fast, `min_interval` seconds
have passed since it last played for that emitter of that instance, and a deterministic roll (from the particle's id and the clock) beats `probability`; at most
8 sounds start per update, so a burst of collisions is not a wall of voices. The sound is a `.sound` asset or a clip, played positioned at the event, with
`volume_db` on top of its own settings. `ignis_run`, scripts' host and the editor bind the hooks to the audio engine (`HostState::vfx->sounds.play`); with no audio
enabled the events are still recorded and nothing plays. Sound hooks are CPU-simulation only (a GPU effect has no events).

## Script ABI

`IgnisHost` gained `vfx_spawn(effect, world_matrix | NULL, seed)` -> handle, `vfx_move`, `vfx_burst(handle, emitter | NULL, count)`, `vfx_stop` and `vfx_is_alive`
(present when `host->size` covers `vfx_is_alive`; see include/ignis/script.h). They start fire-and-forget effects that remove themselves once the particles are
gone; the matrix is 16 floats, column-major. Emitters placed in a scene (`ParticleEmitter`) need no calls: scripts set their fields (`play`, `stop`, `burst`,
`tint`, ...) through the component API. Rust: `Context::spawn_effect`, `move_effect`, `burst_effect`, `stop_effect`, `effect_alive` (`bindings/rust/examples/sparks`
drifts a campfire around, throws bursts of sparks and restarts it; CI runs it under `ignis_run` with validation on). Tested by `vfx_host` (ABI, bursts, the sound
hook reaching the audio capture).

## Editor

* `ParticleEmitter` is a normal component (Add Component, inspector, undo, scene files).
* **Particles panel** (bottom dock): *Start preview* plays every emitter of the scene in the viewport without physics or scripts; *Pause / Resume*, *Restart*,
  *Restart selected*, *Burst 30*, *Stop emitting*, a speed slider, live counters. Like the animation preview it locks the document and *Stop preview* restores the
  scene exactly (no emitter state leaks into the saved scene, nothing enters the undo history). Sound hooks play through the editor's audio engine. **Simulate**
  also plays the emitters (and the preview ends when it starts).
* **Effect editor** (same panel): selecting an entity with a `ParticleEmitter` opens its `.vfx` (or *Open effect...* / *New effect...* with nothing selected). Effect
  settings (duration, loop, prewarm, seed, GPU simulation); the emitter list with add, duplicate, delete, reorder and rename (sub-emitter references follow a
  rename and go with a deleted emitter); and per emitter, in collapsible sections: **Emission** (max particles, rate, rate per metre, start delay, local space,
  inherited velocity, bursts), **Shape** (point / sphere / box / cone / disc, radius, size, angle, surface, direction, spread; mesh shapes are shown, not edited),
  **Particle** (lifetime / speed / size / rotation / spin ranges, colours), **Forces** (gravity, drag, turbulence, attractors), **Collision**, **Events**
  (sub-emitters, sound hooks with file pickers), **Render** (mode, blend, texture / mesh pickers, flipbook, soft distance, lit, sort, stretch, trail), **Light**
  (with its intensity curve) and **Over lifetime** (size / speed / spin **curves**: drag keys, double-click adds, right-click removes, smooth toggle; the colour
  **gradient**: drag stops, double-click to add, colour + alpha editor). Paths chosen with the pickers are stored relative to the effect's directory.
  *Undo / Redo* step through edit sessions of the effect (a drag is one step; 64 deep). The panel shows what `finalize()` thinks of the current edit as you type
  ("Save would be refused: ..."), e.g. a GPU-unsupported setting; *Save* validates before touching the file and restarts the running preview; *Revert* reloads.
  The whole definition round-trips (tested on the samples), but the file is rewritten as JSON, so comments are not preserved.
* Headless: `ignis_editor --headless-ui out.png --vfx-demo --focus Particles` (the `editor_vfx_*` tests), `test_editor` covers the preview lifecycle.

**Editor limits**: mesh emitter shapes are not editable (the editor keeps them); no timeline scrubbing or per-emitter solo / mute in the preview (restart and burst
are there); the preview has no world collisions (they need the physics colliders: use Simulate); effect undo is separate from the scene's undo and is cleared when
another file is opened. The effect editor's widgets are checked by drawing every section of every emitter of the campfire (`editor_vfx_all*`), not by scripted
clicks.
