# Ignis architecture (v0.1)

## Layout

```
include/ignis/ignis.h   Stable C ABI (the only thing other languages bind to)
engine/core/            jobs.{h,cpp}  ecs.{h,cpp}
engine/render/          render_graph, backend interface, null backend
engine/render/vulkan/   Vulkan 1.3 backend (context, swapchain, backend)
engine/platform/        SDL3 window layer
shaders/                HLSL, compiled by DXC to embedded SPIR-V at build time
samples/                hello (headless), vk_triangle (Vulkan), common/
engine/abi/             C ABI implementation (exceptions never cross it)
bindings/rust/ignis-rs  Rust wrapper over the ABI
tests/  samples/
```

Each subsystem is its own CMake target (`ignis_core`, `ignis_render`, `ignis`) to keep "pay for what you use" real.

## Decisions made

* **C++23 core, Rust for modules** (netcode, procgen later). Rust talks only through the C ABI, so the same ABI serves C#/Luau/TS later.
* **Targets:** Windows + Linux; Vulkan 1.3 first, D3D12 second. Both implement `IRenderBackend` and consume the render graph's `CompiledGraph`.
* **Scale:** solo/small team; build incrementally with tests.
* **Platform layer:** SDL3 (gamepad, haptics, HiDPI, Android later). Scenes will serialize as deterministic JSON. License: MIT OR Apache-2.0.

## Subsystem notes

**Jobs.** Per-worker deques (LIFO local, FIFO steal) plus a shared queue for external submitters. `wait()` executes jobs rather than blocking, so nested `parallel_for` cannot deadlock (tested with a single worker). It is a thread pool today; *stackful fibers* (suspending a job mid-flight) are a later internal change behind the same API. Queues are mutex-guarded; lock-free Chase-Lev deques are an optimization to do once profiling asks for it.

**ECS.** Archetype per sorted component-id set, one byte column per component (SoA). Components are type-erased (`size`/`align`) so foreign languages can register them. Constraints: trivially copyable, align <= 16, size > 0 (use a 1-byte tag). Structural changes during iteration are asserted against in debug builds; deferred command buffers are the planned fix. The "scene-graph hybrid" from the vision is not started.

**Render graph.** Passes declare reads/writes. `compile()`:
1. builds dependencies (RAW/WAW against the latest earlier writer, declaration order),
2. culls passes not contributing to an imported resource or a `side_effect` pass,
3. emits barriers (flagging cross-queue ones),
4. aliases transient resources by lifetime interval (greedy best-fit),
5. lists graphics/async-compute passes with no dependency path between them (overlap candidates).

Resources are typed (`ImageDesc`, `Usage`); `compile()` also produces per-pass state `transitions` (Undefined -> ColorTarget -> ShaderRead -> Present ...) and a `signature` backends use to cache allocations.

Buffers are first-class (`create_buffer`, usages `StorageRead/Write`, `UniformRead`, `VertexRead`, `IndirectRead`, transfers). Hazard tracking covers RAW, WAW and WAR. **Async compute rules** (validated in `compile()`): a compute pass may only use compute-legal usages and may not touch imported resources. **Aliasing is queue-aware:** two transients share memory only if every use of the first *happens-before* every use of the second, i.e. same queue and earlier in order, or a dependency path that carries a cross-queue semaphore. Order position alone is not enough once two queues run concurrently.

Known gaps: no read-only sharing analysis, no mips/arrays/MSAA/subresource states, no pass merging, imported buffers.

## Vulkan backend

* Vulkan 1.3 required (dynamic rendering + synchronization2); loaded at runtime through volk, so there is no link-time dependency on the loader. Picks the best GPU (discrete > integrated > virtual > CPU) that can present to the window surface.
* Memory via VMA. Transient images of one alias slot are created separately and bound to **one shared allocation**; first use of each is a transition from `UNDEFINED` with a full memory dependency, which also orders it against the previous occupant. Verified on a real device in `test_vulkan_headless` (3 intermediate targets, 2 allocations).
* Frames in flight: 2, each with its own command pool, fence, acquire semaphore and descriptor pool. Present waits on a per-swapchain-image semaphore. Swapchain is recreated on resize / out-of-date / minimize.
* Headless mode renders to an offscreen sRGB image with host readback (used by CI and the PPM screenshot path).
* Validation layers via `IGNIS_VALIDATION=1` or `VulkanBackendDesc::validation`; tests assert zero validation messages (the harness was verified to catch a deliberately illegal draw).

### Async compute

`PassInfo` tells the backend which passes on the other queue a pass must wait for (`wait_on`) and whether others wait for it (`signals`). The backend keeps one open command buffer per logical queue and cuts **batches** (submissions): a batch that must wait is started fresh so earlier work is not delayed; a signalling pass closes its batch and gets a value on one **timeline semaphore**. Submission is in creation order, which is always dependency order. Waits already implied by a higher value already waited on are skipped. The frame fence rides on the last graphics batch, which first joins any outstanding compute work.

The compute queue maps to hardware as: **dedicated** compute-only family (resources used by both queues are created `CONCURRENT`, so no ownership transfers), **separate** second queue in the graphics family, or **shared** single queue (still separate batches and semaphores, so the logic is identical). Cross-queue barriers use an `ALL_COMMANDS` source scope since the producing stage may not exist on the consuming family.

Limitations: only the *shared* mode has been exercised (Mesa llvmpipe exposes one queue), so real concurrency, `CONCURRENT` sharing and the dedicated family are implemented but **untested on hardware**; the shaders are HLSL compiled by DXC (see SHADERS.md); tested on Mesa llvmpipe (software) and, for the D3D12 twin, WARP in CI, **not on real GPU hardware**. Bindless descriptors and the pipeline cache came later: see below. Full list: [LIMITATIONS.md](LIMITATIONS.md).

## Roadmap

Done: async compute, imported buffers, pipeline cache, bindless (Vulkan and D3D12); D3D12 backend; scene graph and transform propagation; deterministic JSON scenes with component schemas; script plugins with hot reload (Rust/C/C++); the editor shell; glTF, skinning, morph targets; physics with joints.

Open, roughly in order:

1. Validate on real hardware (real GPUs, dedicated-queue async compute, D3D12 off WARP).
2. Editor depth: copy/paste, multi-select, prefabs, physics and animation authoring, play-in-editor.
3. Deferred ECS command buffers, a C# host (NativeAOT), `[IgnisExport]`-style reflection.
4. Lumina GI, meshlets, audio, netcode as separate modules.

## Direct3D 12 backend (`engine/render/d3d12`)

Mirrors the Vulkan backend's contract: legacy resource barriers with CPU-tracked state, placed resources in one heap per
alias slot (+ aliasing barriers), a DIRECT and a COMPUTE queue each with its own fence, batches submitted at `end_frame`
in creation order with cross-queue waits, and a universal root signature (4 SRV + 4 UAV table, 4 root constants, static
sampler). Barriers a compute list cannot perform (e.g. RENDER_TARGET -> SRV) are bounced through a graphics batch.

**Verification status (be honest about it):** cross-built with mingw-w64 and run under Wine/vkd3d on Mesa lavapipe
(`cmake/toolchain-mingw-w64.cmake`, `tools/run-wine.sh`). Under Wine, `D3DCompile` cannot build the demo HLSL, so
`test_d3d12` runs a shader-free subset there (clears, copies, state transitions, graphics<->compute queue sync, readback).
The HLSL demo (triangle, tonemap, compute chain, particles) is written but **unexecuted**; it needs a real Windows D3D12
driver. The Microsoft debug layer, MSVC builds, windowed swapchains and real GPUs are untested.

## JSON scenes (`engine/scene`)

`scene.h` saves/loads a `World` as JSON. Components are raw bytes, so each serializable component registers a schema
(`SceneSchema::add`): named, typed fields at byte offsets, with optional fixed-size arrays. Entity fields are stored as
indices into the file's `entities` array and remapped on load (forward references work; `null`/omitted = invalid).
Loading is additive and strict: unknown components/fields, wrong types, out-of-range ints and bad references throw
`SceneError`, and the world is left unchanged. Floats print as their shortest round-tripping decimal. Limits: 64-bit
integers beyond 2^53 are rejected (JSON numbers are doubles); entity names, prefabs and the C ABI/Rust bindings for
schemas: see below; entities are written grouped by archetype, not in creation order.

Bindings (ABI v0.2): `ignis_scene_register` / `ignis_scene_to_json` / `ignis_scene_from_json` / `ignis_scene_save_file` /
`ignis_scene_load_file` / `ignis_last_error` in `include/ignis/ignis.h`; Rust gets `World::register_scene`, `to_json`,
`load_json`, `save_file`, `load_file`, `Field`/`FieldType` and `Entity::NONE` (`Entity` is `repr(transparent)`, so it can sit
inside components as a `FieldType::Entity` field). Errors carry the engine's message (`SceneError`).

## Imported buffers, pipeline cache, bindless (Vulkan)

- **Imported buffers:** `RenderGraph::import_buffer(name, size, initial, final)` declares a persistent buffer the graph does not
  own. Bind it each frame with `VulkanBackend::bind_buffer` (backend-owned storage from `create_device_buffer`). Passes on
  either queue may use it; the graph emits `initial -> ... -> final` transitions, so the buffer is back in `final` when
  the frame ends. If the last user is an async-compute pass, the final transition is recorded on the compute queue
  (`Transition::queue`), so it is ordered after that work. Async compute may still not touch imported *images*.
- **Pipeline cache:** every backend owns a `VkPipelineCache` (`pipeline_cache()`). With `VulkanBackendDesc::pipeline_cache_path`
  it is loaded at startup and written at shutdown. The header (vendor, device, driver UUID) is validated first, and a
  missing, corrupt, truncated or foreign file is ignored, never passed to the driver.
- **Bindless:** one global set with update-after-bind arrays (binding 0 = combined image samplers, binding 1 = storage
  buffers, up to 4096 each, clamped to device limits), indexed by integers from `bindless_add_image/buffer`. Descriptor
  indexing is enabled only when the device supports it (`bindless_supported()`). `bindless_remove_*` defers slot reuse
  until the frames in flight have retired. The graph does not see bindless accesses: declare them as normal reads/writes
  so ordering and layouts are right. Transient images are registered after `realize()` and are valid until the plan changes.

Not done: root-signature-free bindless via SM6.6 resource heaps, bindless
storage images / samplers-as-separate-array, and a Vulkan
pipeline-cache test that proves a *non-empty* cache is reused (llvmpipe stores only the 32-byte header, so only the
load/validate/reject paths are exercised).

## D3D12: windowed path and the Vulkan-parity features

- **Windowed:** `Window::create(..., WindowApi::None)` makes a plain SDL3 window (no Vulkan flag) and `native_handle()`
  returns its `HWND`; pass it as `D3D12BackendDesc::hwnd` with `drawable_size` for a flip-model swapchain that follows
  window resizes. SDL3 now builds independently of Vulkan (`IGNIS_PLATFORM`, `cmake/IgnisPlatformDeps.cmake`).
  `samples/d3d12_triangle` is the windowed demo. `test_d3d12_window` presents 90 frames with two live resizes.
- **Imported buffers:** `create_device_buffer` + `bind_buffer`, same graph semantics as Vulkan, including final transitions
  on the compute queue. Resource state is CPU-tracked per resource across frames.
- **Pipeline cache:** `create_graphics_pso` / `create_compute_pso` go through an `ID3D12PipelineLibrary` that is loaded
  from and saved to `pipeline_cache_path`; the runtime rejects foreign/corrupt blobs. (mingw-w64's headers lack the
  interface, so `d3d12_backend.h` declares it from Microsoft's published layout/IID.)
- **Bindless:** one persistent shader-visible heap with an unbounded `Texture2D t[] : register(t0, space0)` table and an
  unbounded `RWByteAddressBuffer b[] : register(u0, space1)` table plus 32 root constants (b0) and three static samplers
  (s0 clamp, s1 repeat, s2 mirror, all trilinear). Needs resource binding tier 3
  (`bindless_supported()`). D3D12 differs from Vulkan here: buffers are UAV views, so passes touching them declare
  `StorageWrite` (UNORDERED_ACCESS state) even when only reading.

**What actually ran (Wine/vkd3d on lavapipe):** windowed swapchain + resize, imported buffers across frames and queues, and
bindless heap/root-signature/descriptor/slot-lifetime plumbing, including recording the bindless bind into compute and
graphics lists. **Not run:** every HLSL path (Wine's d3dcompiler cannot compile SM 5.1 / `RWByteAddressBuffer`), so the
bindless dispatch, the pipeline library (Wine lacks `ID3D12PipelineLibrary`; the test skips itself), the demo, and the
Microsoft debug layer. `samples/d3d12_triangle` and these paths need a real Windows D3D12 driver to verify. The Windows CI
job still builds core only (`-DIGNIS_PLATFORM=OFF`).

`destroy_device_buffer` (both backends) frees a `create_device_buffer` buffer before shutdown. It waits for the GPU to go
idle, so use it at load/unload points; unbind it from graphs and the bindless table first.

Still unverified on D3D12 (needs a real Windows driver or a native `d3dcompiler_47`/DXC toolchain, neither available in
this environment): all HLSL (demo, probe, particles, bindless dispatch), the pipeline library, and the debug layer.

## glTF 2.0 loader (`engine/asset`, option `IGNIS_ASSETS`)

`gltf::load_file` / `gltf::load_memory` parse `.gltf` and `.glb` into a CPU-side `gltf::Asset`
(no GPU or ECS dependency): meshes/primitives as flat float/uint32 arrays (every accessor
type decoded, normalized, strided and sparse data handled; strips/fans become triangle lists;
missing normals are generated and flagged), PBR metallic-roughness materials, textures,
samplers, encoded images, cameras, and the node hierarchy (`world_matrices(scene)`).

- Hostile-input stance: every accessor/bufferView range is overflow-checked, indices are
  bounds-checked, node graphs must be forests, URIs are restricted (data URIs and relative
  paths under `base_dir`; absolute paths, `..`, schemes and encoded escapes are rejected;
  `allow_external_files=false` disables file access). All failures throw `GltfError`.
  `tests/test_gltf.cpp` includes a mutation fuzz pass; run it under ASan for full effect.
- Extensions: KHR_lights_punctual (-> `Light` components), KHR_materials_emissive_strength, KHR_materials_unlit, KHR_texture_transform,
  KHR_mesh_quantization. An unknown `extensionsRequired` entry is an error. Skins, animations
  and morph targets are loaded; non-triangle primitives, morph tangents and a second joint set are skipped with an entry in `Asset::warnings`.
- `decode_image` (stb_image, 16384px cap) turns an embedded/external image into RGBA8.
- GPU upload and drawing live in the scene renderers (see "Renderable scenes" below).

## Core components and transform propagation (`engine/scene/transform.h`)

`Transform` (local TRS), `Parent` (entity link; absent = root), `WorldMatrix` (derived),
`Camera` (perspective/orthographic parameters) and `MeshRenderer` (mesh/material indices into the
application's tables). `register_core_components` registers them with scene schemas, so they save
and load through the JSON scene format; `WorldMatrix` is derived data and has no schema.

- Conventions: right-handed, +Y up, cameras look down -Z, column-major matrices, clip depth [0,1]
  with Y up in NDC (Vulkan flips Y in its viewport).
- The hierarchy is only the `Parent` component, so reparenting is one write and there is no child
  list to keep consistent. `propagate_transforms` finds depths by walking parent links, buckets
  entities per depth, and computes each level in parallel (levels of >=256 entities when a
  `JobSystem` is given). Results are bit-identical to the serial path.
- Robustness: parents may be created after their children; dead parents, parents without a
  Transform and recycled slots (generation mismatch) count as `orphans` and the entity becomes a
  root; each parent cycle (including self-parenting) is broken at one link and counted in `cycles`.
- Every call recomputes every matrix; there is no dirty tracking yet.
- `instantiate(world, gltf_asset)` (`engine/asset/instantiate.h`) turns a glTF scene into entities
  (matrix nodes are decomposed to TRS; shear is discarded).

## Renderable scenes (forward renderer, `engine/render/scene_*`, `*_scene_renderer.*`)

Content path: glTF (`append_gltf`) or procedural code fills a backend-neutral `SceneAssets` (interleaved 32-byte
vertices + uint32 indices per mesh, one `SubMesh` per primitive with bounds and a material; RGBA8 textures with a CPU
mip chain, averaged in linear light for sRGB; base-colour materials). `instantiate()` creates the entities
(`Transform`, `Parent`, `MeshRenderer`, `Camera`), `propagate_transforms()` writes `WorldMatrix`, and each frame
`build_draw_list()` (backend-neutral) frustum-culls submeshes against their world AABBs and splits them into opaque
(grouped by material, front to back) and blended (back to front) lists.

Both renderers consume the same two blocks, so the shared HLSL (`shaders/mesh.*`, `shadow.*`, compiled for both; formerly also embedded in
`d3d12_scene_renderer.cpp`) are line-for-line equivalents:

* `DrawConstants` (96 bytes: 3x4 world matrix, 3x3 normal matrix, material index, shadow tile) as Vulkan push constants /
  D3D12 root constants.
* The per-frame **scene block**, an array of float4 built by `pack_scene_block` (layout documented in `scene_view.h`,
  `namespace sceneblock`): view-projection and its inverse, camera, sky colours, environment-map parameters + 9 SH
  coefficients, shadow tile matrices/parameters, up to 16 lights and the whole material table (factors, flags, bindless slots
  of the five textures). It lives in a ring of 4 host-visible buffers (a storage buffer at set 1 on Vulkan; a root SRV,
  `ByteAddressBuffer` at t0/space1, on D3D12), so a draw is: set constants, bind mesh if changed, `DrawIndexed`. Meshes are
  uploaded once; textures once with all mips and live in the bindless table.

Shading is metallic-roughness PBR (GGX, height-correlated Smith, Schlick Fresnel, Lambert diffuse) with base-colour,
metal/rough, normal (derivative tangent frame, so no tangents are stored), occlusion (ambient only) and emissive maps.
`Light` components (directional / point / spot, glTF `KHR_lights_punctual` semantics: radiance = colour x intensity, point
and spot use inverse-square with a smooth range window, spot cone from inner/outer angle) are gathered from the world;
a scene without lights gets an implicit sun unless `Environment::implicit_sun` is off.

**Shadows.** All shadow maps share one 4096x1536 R32F atlas (+ a D32 depth buffer): row 0 holds 1024^2 tiles, row 1 the six
512^2 faces of a point-light cube. One `shadow` pass loops over the tiles (viewport = the tile's rect from the block,
casters frustum-culled per tile on the CPU):
* the first shadow-casting directional light gets **3 cascades** (practical log/uniform split up to 120 m or the camera far
  plane; each slice is a bounding sphere fitted with a texel-snapped orthographic box reaching back to the nearest caster,
  so maps do not shimmer when the camera moves); the receiver picks the cascade from its view depth;
* the first shadow-casting **spot** light gets a perspective tile (fov from its outer cone, far = range or 60 m);
* the first shadow-casting **point** light gets a cube of six 94-degree perspective faces (+X, -X, +Y, -Y, +Z, -Z); the
  receiver picks the face from the dominant axis of the light-to-surface vector.
Maps store clip depth; receivers convert both depths to linear units (per-tile near/far/perspective in the block) and compare
with a texel-scaled bias plus a normal offset, 3x3 PCF with `texelFetch`. The sun's cascades cross-fade over the last 10% of
each slice. At most one shadowing light of each type.

**Image-based lighting.** `Environment::map` (an `EnvironmentMap`, `render/env_map.h`) replaces the sky gradient: an HDR
equirectangular image (Radiance `.hdr` via stb_image, `load_environment_file`) is prefiltered on the CPU once into an RGBA16F
mip chain (mip m = GGX-convolved at roughness m/(mips-1), importance sampled from the image's own mip chain; mip 0 is the
sharp image, up to 1024x512) plus 9 SH coefficients of cosine-convolved irradiance. The shader reads diffuse from the SH
and glossy reflection from `textureLod` (roughness picks the mip) combined with Karis' analytic environment BRDF;
`rotation` spins it about +Y and `draw_background` paints it (or the gradient) behind the scene with a far-plane fullscreen
triangle drawn after the opaque geometry. GPU copies are cached by `EnvironmentMap::id`.

**Soft shadows (PCSS).** `SceneRenderOptions::shadow_softness` > 0 replaces the 3x3 PCF: 16 blocker-search taps (rotated per pixel
by interleaved gradient noise) give the average blocker depth, the penumbra width follows from it (sun: `softness * 0.1 m` per
metre between blocker and receiver; spot / point: a light radius of `softness * 0.5 m`), then 24 taps filter with that radius
(clamped to 16 texels; a coarse sun cascade is additionally capped at the world-space width 16 texels of cascade 0 would have, so
softness does not grow with distance from the camera). Contact shadows therefore stay sharp and far ones blur.

**Post-processing.** Fullscreen passes use the same pipeline layout as the scene (bindless textures + scene block + the 96
push-constant bytes reinterpreted as `PostConstants`: eight texture slots, sixteen floats), so there is no per-pass descriptor
plumbing; transient images get bindless slots for the frame and are freed after the last pass.
* **SSAO** (`options.ssao`): a clip-depth pre-pass of the opaque geometry (R32F + D32), then `ssao` (12 hemisphere taps around
  the surface point reconstructed from depth with the inverse view-projection, normals from depth differences, range-checked)
  and a depth-aware 5x5 `ssao_blur`. The forward pass multiplies the *ambient* (diffuse + specular IBL) by it; the slot travels
  in `DrawConstants::aux`.
* **Bloom** (`options.bloom`): 4 RGBA16F levels (1/2 .. 1/16), each a 13-tap downsample; level 0 applies a soft-knee threshold.
  The tone-map pass adds the average of the four levels (scaled by `bloom_intensity`) before ACES.
* **Tone controls** (`exposure`, `contrast`, `saturation`, `vignette`): applied in the tone-map pass, each only when it differs from 1 / 0 so the default
  image is unchanged: exposure multiplies the linear HDR (after bloom), then ACES, then saturation (mix with luminance), contrast (`0.18 * (c / 0.18)^k`)
  and a radial vignette.
* **Depth of field** (`options.dof`, `dof_focus` / `dof_range` / `dof_blur`): one `dof` pass between TAA and bloom reading the pre-pass depth. The circle of
  confusion grows linearly from the edge of the sharp band (`|z - focus| - range`) to `dof_blur` pixels; each pixel gathers 32 golden-angle taps over its
  CoC, a tap counting only if its own CoC reaches that far (so a sharp foreground does not smear into a blurred background). Opaque geometry only.

* **TAA** (`options.taa`): the projection gets a Halton(2,3) sub-pixel offset (8 phases; shadows and culling are unaffected). The
  depth pre-pass writes an RGBA32F target: r = clip depth, gb = **motion vector**, the uv-space offset from the pixel to where the
  same surface point was last frame. The vertex stage computes it from the entity's world matrix this frame and last
  (`MotionHistory` remembers matrices per entity; `PrepassConstants` carries both) and the *unjittered* view-projections of both frames
  (scene block `kMotion`), so camera and object motion are both exact. `taa_resolve` takes the vector of the closest surface in the
  3x3 neighbourhood (sharp moving edges), fetches the history there, clamps it to the neighbourhood's colour range and blends 10% of
  the new frame in; background pixels (no geometry, depth 1) reproject with the camera matrix instead. The history is an RGBA16F image
  owned by the renderer, imported into the graph each frame (`bind_image`) and refreshed by a `taa_store` copy pass. Bloom and tone
  mapping read the resolved image. Not covered: skinned or animated vertices (there are none yet) and entities that were not drawn
  last frame (they start with no history).

* **Animation and skinning.** `gltf::Asset` carries `animations` (samplers + channels targeting node T/R/S) and `skins` (joint nodes +
  inverse bind matrices); `instantiate` returns the entity per node and, given `InstantiateOptions::assets`, records each skin as a
  `SkinInstance` (joint entities + inverse binds) and tags skinned mesh nodes with a `SkinRef`. `Animator`/`AnimationSet`
  (`asset/animation.h`) sample a clip at a time and write `Transform`s. For rendering, `build_skin_palette` turns each used skin into 3
  float4 per joint (rows of `jointWorld * inverseBind`); the palette (this frame and, for TAA, last frame's) is appended to the scene block
  after the materials (`kPost.w` / `kPost.x` hold the two bases). Skinned submeshes read a second vertex stream (`SkinVertex`: 4 x u16
  joints + 4 x float weights) through variant vertex stages (`*_skin.vert`, HLSL `*VSSkin`) in the forward, shadow and pre-pass; the
  entity's own matrix is ignored (glTF semantics), skinned geometry is never frustum-culled (bind-pose bounds are meaningless), and the
  per-draw palette offset travels in `DrawConstants.tile` (forward), `.aux` (shadow) or `PrepassConstants.skin`. Not covered: more than 4 influences.
* **Morph targets (blend shapes).** `gltf::Primitive::targets` holds per-vertex POSITION / NORMAL deltas, `Mesh::weights` and `Node::weights` the defaults, and a `weights` animation channel (`AnimPath::Weights`, `AnimSampler::weights`) drives them. `append_gltf` flattens the deltas into `MeshData::morphs` (whole-mesh arrays) with the unmorphed vertices in `MeshData::base`; `instantiate` gives every morphing node its own mesh copy (so two entities sharing a glTF mesh pose independently) plus a `MorphWeights` component (up to 32 targets; JSON-serializable). `update_morphs(world, assets, gpu_max_targets)` (once per frame) handles every mesh whose weights changed and bumps `MeshData::revision`. Pass `renderer.gpu_morph_targets()` (Vulkan 32, D3D12 24 because the weights travel in the 32 root constants): meshes within that budget are not rewritten on the CPU; the submesh bounds are widened conservatively (sum of |w| * the target's largest delta) and `sync()` queues the mesh. The frame's graph then starts with a `morph` compute pass (`shaders/morph.comp` / an HLSL twin in the D3D12 renderer; bindless storage buffers for the base vertices and `[target][vertex]` deltas) that writes straight into the vertex buffer, with barriers around it, so there is no queue wait and no CPU blending. Both scene tests render a morphing mesh both ways and require the same picture (D3D12 checked on WARP in CI). Pass 0 (or a mesh with more targets than the budget, or a D3D12 device whose compute shader did not build) to blend on the CPU instead: `MeshData::vertices` = base + sum(w * delta) (normals renormalised, bounds recomputed) and `sync()` uploads again with a blocking wait. Either way it composes with skinning (morph first, then skin) and needs no shader variants. `PoseBlender` / the animation graph ignore weights channels: play such clips with an `Animator`, or set weights from a script (`set_morph_weights`).
* **Blending and state machines.** `PoseBlender` (`asset/animation_graph.h`) accumulates weighted clip samples per node and channel
  (translation/scale lerp, rotation nlerp with hemisphere correction) and resolves against the rig's rest pose, so channels a clip does not
  animate are left alone. `AnimationController` is a parameterised state machine (states -> clips, transitions with conditions, optional
  exit time and crossfade duration; float/bool/trigger parameters) that evaluates one or two clips into a blender each frame;
  `load_animation_graph` reads the JSON form (see SCRIPTING.md). Not covered: blend trees, layers/masks, root motion.

The graph per frame is `shadow` (optional) -> `ssao_depth` / `ssao` / `ssao_blur` (optional) -> `forward` (RGBA16F colour + D32
depth) -> `taa_resolve` / `taa_store` (optional) -> `dof` (optional) -> `bloom_down` x4 (optional) -> `tonemap` (ACES + bloom) into the target.
Clip space is Y-up on both APIs (the Vulkan viewport has negative height), front faces are CCW, depth is [0,1] with LESS.

Deliberate limits: one shadowing light per type, no screen-space contact shadows (PCSS covers the penumbra); AO is applied to ambient light only, not direct light; the environment is a single equirect map (no cubemaps, no box-projected probes); vertex colours, UV set 1,
KHR_texture_transform and the other KHR_materials_* extensions are parsed but ignored; sampler filters other than
trilinear are ignored (wrap mode follows `wrapS`); no instancing, no GPU-driven culling; no MSAA. The mesh vertex layout is
fixed. The editor shows lights (create menu, inspector, viewport gizmos), a Shadows toggle, and View -> Environment (sky
colours, HDR map loading, rotation, background); the environment, including the map path, is stored in the project file.

Tests: `scene_view` (CPU: culling, sorting, normal matrix, mips, glTF append), `vulkan_scene` and `d3d12_scene` (render
the demo scene and `samples/assets/checker_cubes.gltf` headless and hold both backends to the same pixel probes:
placement, depth occlusion, texturing, blending, culling; validation layers on). The D3D12 renderer's HLSL cannot be
compiled under Wine, so it is only exercised in the `windows-d3d12` CI job (WARP). `samples/fly_camera` is the
interactive sample (`FlyCamera` in `engine/scene/fly_camera.h` is the input-agnostic controller).


## Physics (`engine/physics`)

`Collider` + `RigidBody` components and `PhysicsWorld` (fixed-step sequential-impulse solver, box/sphere, raycasts); lives in `ignis_core`, runs
from `ignis_run` between the animation systems and transform propagation. Details and limits: [PHYSICS.md](PHYSICS.md).

## Editor

`ignis_editor` (target `ignis_editor_app`, option `IGNIS_EDITOR`; Vulkan, and D3D12 on Windows via `--api d3d12`) edits a live `World` in-process.

* **`engine/editor/` (library `ignis_editor`, no UI, no GPU)** - `Document` owns the World, the asset table and the undo
  history. Every entity has a stable `Uid` component; undo/redo ops refer to entities by uid and store components in a
  "portable" form (Entity-typed fields hold uids), so undoing a delete restores references to the recreated entities.
  Edits are transactions (`Create`/`Destroy`/`Set`/`Add`/`Remove`); `begin_edit`/`end_edit` merge a drag into one step;
  `reparent` keeps world transforms and refuses cycles; `duplicate` clones subtrees; projects are
  `{"format":"ignis-project","assets":[glTF paths],"scene":{...}}` written atomically, and a failed load leaves the open
  document untouched. Only components with a scene schema are editable/saved, so the inspector is generated from schemas.
  `picking.h` does CPU ray picking (AABB then exact triangles; proxy sphere for mesh-less entities).
* **`editor/`** - Dear ImGui (docking) + ImGuizmo UI (`editor_ui.cpp`), a small file browser, and a host per backend
  (`main.cpp`: `VulkanHost` / `D3D12Host`; each owns the device, the scene renderer and the ImGui renderer backend). The viewport is rendered through the render graph into a transient RGBA8_SRGB image that the ImGui pass
  samples, so panels dock freely. ImGui colours are converted to linear because the backbuffer is sRGB. Overlays (grid,
  selection boxes, camera frusta) are drawn with `ImDrawList` and clipped against the near plane.
* `ignis_editor --headless-ui out.png [--import F.gltf] [--select NAME] [--click X,Y]` renders the whole editor offscreen
  (used by the `editor_ui` ctest and for visual checks under software Vulkan).

Controls: right mouse in the viewport + WASD/QE (Shift fast, wheel = speed) to fly; W/E/R translate/rotate/scale, X local/world,
F frame selection, Ctrl+Z/Y undo/redo, Ctrl+D duplicate, Del delete, Ctrl+S/O/N project.
On D3D12 the viewport is a transient RGBA8_SRGB image whose SRV is written, per frame, into a slot of the editor's own
shader-visible heap (4 rotating slots; the rest belong to ImGui's allocator callbacks) before the ImGui pass draws. The
D3D12 path is only exercised by the `windows-d3d12` CI job (WARP): it cannot run under Wine here.
