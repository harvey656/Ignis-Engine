# Known limitations and what is untested

Kept honest on purpose; update it when something changes.

## Verification

* **No real GPU has run any of this.** Vulkan is verified on Mesa lavapipe with validation and synchronization validation; D3D12 only on WARP in CI. Performance numbers and driver quirks are unknown.
* `ignis_hwcheck` ([docs/HARDWARE.md](HARDWARE.md)) is the one-command hardware validation; until it has been run on a real GPU, everything below stays unverified. A lost device (`VK_ERROR_DEVICE_LOST`, `DXGI_ERROR_DEVICE_REMOVED`) ends the program with an error: there is no recovery path.
* Async compute: only the *shared* single-queue mode has been exercised. The separate-queue and dedicated-family paths (and `CONCURRENT` sharing) are untested on hardware.
* The SDL3 window layer is verified on X11 only.
* Windows and Linux are built in CI (linux, windows-core, windows-d3d12); there is no macOS or Android target.

## Rendering

* Forward renderer only; no deferred path, no GI (Lumina), no meshlets.
* Shaders are GLSL (compiled to SPIR-V) plus an embedded HLSL twin for D3D12; they are maintained by hand in two places.
* Morph targets: tangents are ignored, at most 32 targets per mesh (24 on D3D12, where the weights ride in the 32 root constants; larger meshes fall back to the CPU path). The GPU path widens culling bounds conservatively.
* Editor animation preview: preview only (no clip authoring or timeline). Morph weights are per mesh, not per entity, for imported models, and clips are re-read from the glTF file on disk (a moved or missing file hides its clips).
* `PoseBlender` and the animation graph ignore morph weights channels; play such clips with an `Animator` or set weights from a script.

## Physics

* Fixed 1/120 s step, 12 sequential-impulse iterations, single-threaded and deterministic. Very large piles are chaotic: the bowl-pile test tolerates up to two escapees (about 5% of random seeds eject a body, with the old code too).
* Joint limits are soft under hard impacts (a 6 m/s hit overshoots a 0.5 rad cone limit to about 0.7).
* 6-DOF: axes are solved one row at a time, so large simultaneous rotations about several limited axes are only approximately respected; one spring setting and one motor per joint, not per axis.
* Gear: needs the two bodies to be hinged separately; the angle error is measured and fed back, but a gear train under heavy load can still lag.
* No joint-only entities without colliders, no dynamic triangle meshes (use compounds), no triggers that are triangle meshes, no per-pair collision callbacks.

## Audio

Details in [docs/AUDIO.md](AUDIO.md#limits). In short:

* **Nothing audible has been verified**: the tests render offline and assert on samples; the SDL device ran only with the `dummy` driver. How it sounds has not been judged by a person (`ignis_audiocheck`, `ignis_run --audio-out`).
* Binaural mode is a parametric head model, not an HRTF. No device-loss recovery. Streams cannot seek during playback. Occlusion is one all-or-nothing ray per source; reverb zones are placed by hand.
* Scene files now start components from their C++ defaults (typed registrations); components registered from the C ABI or Rust by size alone still load omitted fields as zero.

## Engine core and tooling

* Jobs are work-stealing threads, not stackful fibers. ECS components must be trivially copyable.
* The Rust bindings wrap only part of the C ABI (jobs, ECS, core components, scripting, physics, scenes).
* Joint structs are passed to scripts by pointer without a size, so the layout of `IgnisJointDesc` can never change; new joint features reuse existing fields.
* Prefabs: an entity remembers at most four removed and four added components relative to its prefab; reparenting inside a prefab file by hand is not picked up by existing instances;
  references from a prefab to entities outside it are cleared; undo after *Apply* restores the instances but not the prefab file; prefab paths are relative to the project, so move them together.
* Not started: audio, netcode, Lumina GI, a C# host.
