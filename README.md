# Ignis Engine

Lightweight, data-oriented, polyglot game engine: **C++23 core + Rust modules**, Vulkan 1.3 and DirectX 12 targets (Windows + Linux).

> **Status: early but broad.** Jobs, ECS, render graph, Vulkan 1.3 and D3D12 backends, a PBR forward renderer with GPU-driven cluster geometry, occlusion culling and streaming, glTF with skinning and morph targets, physics, terrain, VFX, UI, audio, navigation, game AI, networking (client/server and peer-to-peer lockstep), scripting (Rust/C/C++ with hot reload), an editor and a launcher all work. Everything is verified on software rasterisers only (Mesa lavapipe, WARP); nothing has run on a real GPU yet. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/LIMITATIONS.md](docs/LIMITATIONS.md) and [CHANGELOG.md](CHANGELOG.md).

## Get it

Download the **Ignis launcher** from the [releases](https://github.com/harvey656/ignis-engine/releases) (`launcher-v…`: `ignis-launcher-…-windows-x64-setup.exe`, or the Linux tarball with `install.sh`). It installs engine versions side by side, creates projects from the samples, opens them in the editor or runs them, and updates itself; see [docs/LAUNCHER.md](docs/LAUNCHER.md). The engine archives (`v…` releases: editor, `ignis_run`, `ignis_relay`, assets, sample projects, Rust bindings) can also be unpacked by hand. Or build from source (below).

![the editor's Level Design workspace](docs/images/editor-level-design.png)

![Lumina GI in 0.3.0: the Lumina Room sample, a lamp's light bouncing off red and green walls](docs/images/gi-room.png)

![Open world in 0.1.4: the Open World sample, the third-person player on a lake shore, with layered terrain, forests and clouds](docs/images/open-world.png)

![Brushes in 0.1.3: the Brush Keep sample, a keep carved out of one block](docs/images/brush-keep.png)

![Project Settings in 0.1.2: the Day and Night sample's input actions](docs/images/editor-project-settings.png)

![Lumina's sky: a valley at sunrise, morning, late afternoon and by moonlight, with volumetric clouds](docs/images/lumina-day-night.png)

## What works today

| Piece | State |
| --- | --- |
| Job system (work-stealing threads, counter joins, helping waits) | working, TSan-clean. Not yet stackful fibers |
| Archetype ECS (SoA columns, type-erased, parallel `each`) | working; trivially-copyable components only |
| Render graph (culling, ordering, barriers, transient aliasing, async-compute overlap analysis) | working, backend-neutral; headless `null` backend |
| C ABI (`include/ignis/ignis.h`, `script.h`, `plugin.h`) | jobs, ECS, scenes, physics and the script host API, versioned |
| Rust bindings (`bindings/rust/ignis-rs`) | wrap the ABI (incl. core components), tests pass; `plugin` feature builds script libraries |
| Animation (`engine/asset/animation.*`) | working: glTF node animation (T/R/S; linear, step, cubic spline) and skinning (4 influences per vertex, GPU skinning on both backends, shadows and TAA motion vectors included); animation blending, 1D / 2D blend trees and JSON state machines (scriptable, also from Rust); two-bone and look-at IK; glTF morph targets (blend shapes, weights animation, blended on the GPU on both backends, scriptable weights) |
| Physics (`engine/physics/`) | working: rigid bodies (box, sphere, capsule, convex hull, compound shapes from convex decomposition; static triangle-mesh levels with BVH, e.g. straight from glTF; static / dynamic / kinematic), sequential-impulse solver with warm starting and friction, joints (ball, hinge with limits and motor, distance / spring, fixed, slider, cone with swing and twist limits, pulley, gear, 6-DOF with per-axis lock / limit / free plus spring and motor, breakable), rolling resistance, BVH broadphase, island sleeping, raycasts, optional continuous collision detection for fast bodies, layer / mask filtering and trigger volumes, scene-JSON components (render settings can travel in the scene file too), scriptable (also from Rust), see [docs/PHYSICS.md](docs/PHYSICS.md); a character controller (walking capsule with slopes, steps, jumping and first- / third-person cameras), see [docs/CHARACTER.md](docs/CHARACTER.md) |
| Scripting (`include/ignis/script.h`, `ignis_run`) | working: script plugins in Rust/C/C++ with hot reload, run by `ignis_run` (windowed or headless); see [docs/SCRIPTING.md](docs/SCRIPTING.md) |
| Packaging (`engine/editor/package.h`) | File > Package Project or `ignis_package`: the project becomes a folder (and zip) with the runtime named after the game, the project's files, its models cooked to binary files and their sources left out; the executable runs the game with no arguments; see [docs/PACKAGING.md](docs/PACKAGING.md) |
| Plugins (`include/ignis/plugin.h`) | first step: native plugins (a folder with a `.ignisplugin` manifest and a library speaking a versioned C ABI) found in the engine and the project, turned on per project in the editor's Edit > Plugins, with load / frame / editor panel / unload hooks; see [docs/PLUGINS.md](docs/PLUGINS.md) |
| Vulkan 1.3 backend (`engine/render/vulkan/`) | working: dynamic rendering, sync2, VMA, swapchain + resize, offscreen/readback, graph-driven barriers, transient image **and buffer** aliasing, **async compute** (second queue, timeline-semaphore sync) |
| SDL3 window layer (`engine/platform/`) | working (X11 verified; other platforms untested) |
| D3D12 backend (`engine/render/d3d12/`) | working on Windows: same graph semantics, windowed + headless, pipeline library, bindless. Verified in CI on WARP (software), not on real GPUs |
| JSON scenes + component schemas | working; schemas are registrable from the C ABI and Rust |
| glTF 2.0 loader (`engine/asset/`) | working: `.gltf`/`.glb`, embedded/external buffers and images, sparse accessors, PBR material parameters |
| Transform / Parent / Camera / MeshRenderer + parallel transform propagation | working (`engine/scene/transform.h`) |
| Forward scene renderer (Vulkan and D3D12) | working: indexed meshes, mip-mapped bindless textures, depth, alpha mask/blend, frustum culling, PBR (metal/rough, normal, occlusion, emissive maps), directional/point/spot lights, cascaded sun shadows, spot and point-light shadows, HDR image-based lighting (or procedural sky), soft shadows (PCSS), SSAO, bloom, temporal AA |
| Runtime UI (`engine/ui/`) | working on both backends: TTF text (stb_truetype, glyph atlas), tree layout (free / row / column / grid, fill / fixed / percent / auto), rounded boxes, borders, images (stretch / 9-slice / fit / cover), widgets (button, toggle, slider, text field, scroll view, list) with focus navigation, themes and tweens, JSON `.ui` assets with hot reload, `UiCanvas` ECS component (screen overlays and perspective world-space panels), SDL input in `ignis_run`, script ABI (C / Rust), designer in the editor; see [docs/UI.md](docs/UI.md) |
| Terrain (`engine/terrain/`) | heightfield with exact queries and ray casts, noise / R16 import, chunked LOD meshes with skirts, slope / height splat map baked to one albedo, `Terrain` ECS component, heightfield collision, editor sculpt / paint with undo and saved height / splat files, script ground queries (C / Rust), and a block-voxel option (`VoxelTerrain`: caves, digging); `ignis_run --scene samples/assets/terrain_scene.json`, golden on both backends; see [docs/TERRAIN.md](docs/TERRAIN.md) |
| Brushes (`engine/brush/`) | convex add / subtract brushes for level blockout (box, wedge, cylinder, cone, stairs), ordered CSG that keeps only the visible faces, a mesh and static collider per brush, per-face materials and texture alignment, rebuilt around changes in `ignis_run` and the editor; a BSP tree with portals and PVS culling; script calls (C / Rust) that make brushes, paint faces and ask what can be seen from where; the Brush Keep sample; see [docs/BRUSHES.md](docs/BRUSHES.md) |
| Importing (`engine/asset/`) | glTF 2.0, FBX and OBJ/MTL models (FBX and OBJ through ufbx: skins, blend shapes, animation, materials, embedded or nearby textures, cameras and lights; units and axes converted) with per-file import settings in a `<file>.import.json` sidecar (scale, Z-up, flip V, smooth / flat normals, skip materials, animations, cameras and lights; generated LODs, collision shapes, lightmap UVs, texture size limits and BC1-BC7 compression), used by the editor and scripts alike; textures and environments from PNG, JPEG, TGA, PSD, BMP, GIF, HDR, DDS (BC1-BC7), KTX2 and OpenEXR; the editor reimports changed files in place and takes files dropped from the desktop; processed models are cooked once into a per-project cache; see [docs/IMPORTING.md](docs/IMPORTING.md) |
| Sky and time of day (`engine/sky/`) | Lumina step 1: a `Sky` component with a date, clock and place on Earth; sun, moon and star positions; a physical atmosphere (Rayleigh, Mie, ozone) whose sunlight and ambient light drive the scene's directional light by day and night; drawn on both backends with sun, moon, stars, aerial perspective, auto exposure and wind-driven clouds (flat layer or volumetric, with cloud shadows), weather presets that blend (clear to storm; scripts and the editor's Sky & Weather panel change them), and lighting the scene's ambient and reflections; see [docs/LIGHTING.md](docs/LIGHTING.md) |
| Navigation (`engine/nav/`) | working: tiled navmesh baked from terrain and static colliders (editor bake or at load, `.ignisnav` files, live tile rebuilds for obstacles, area volumes and terrain edits), A* with area costs and off-mesh links, funnel paths, raycast / nearest / random point, `NavAgent` steering with ORCA crowd avoidance, script API (C / Rust), editor panel and overlays; see [docs/NAVIGATION.md](docs/NAVIGATION.md) |
| Networking (`engine/net/`) | working: reliable UDP transport (handshake with challenge, unreliable / sequenced / reliable channels, fragmentation), entity replication with acknowledged delta snapshots, quantisation, interest management, priorities and byte budgets, snapshot interpolation, client-side prediction with reconciliation, lag compensation, RPCs, script API (C / Rust), `ignis_run --serve` / `--connect`, editor multiplayer test with virtual clients and a Network panel, Multiplayer Demo sample, deterministic lockstep and rollback over a peer-to-peer mesh (lobby, desync detection by checksums, agreed removal of dropped players, `DetRng`, script API in C / Rust, `ignis_run --p2p-host` / `--p2p-join`, editor lockstep test with hidden peers and a Lockstep panel, Lockstep Demo sample), then in 0.0.6 an encrypted and authenticated transport (X25519 + XChaCha20-Poly1305, password, pinned server key), NAT traversal through the `ignis_relay` server (hole punching with relay fallback), lockstep host migration and late join with a state snapshot; see [docs/NETWORKING.md](docs/NETWORKING.md) |
| Game AI (`engine/ai/`) | working: blackboard, behaviour trees and state machines from JSON (sequence / selector / parallel / random, decorators, cooldown, reactive aborts, subtrees), perception (sight cone with physics line of sight, near radius, hearing, memory), `AIAgent` / `AIPerception` / `AITarget` components driving `NavAgent`s, built-in actions plus script-implemented actions (C / Rust), blackboard access for scripts, editor panel with live tree status and JSON editing, sight / hearing gizmos; see [docs/AI.md](docs/AI.md) |
| Editor (`ignis_editor`) | working (Vulkan, D3D12 on Windows), redesigned in 0.1.0: workspaces (Level Design, IgnisFX Particle, UI Designer, Terrain, Nav & AI, Networking, Animation, Audio, plus previews), its own title bar, toolbar and status bar, a tool strip (select, transform, box select, measure, terrain and foliage brushes, place, eyedropper, level brushes), outliner with hide / lock, content browser with rendered thumbnails, Lucide icons and a themeable look with rebindable shortcuts, hierarchy, inspector, viewport with gizmos and picking, undo/redo, duplicate, copy/paste (also across scenes), multi-select editing, hierarchy filter, live-linked prefabs with per-field overrides, collider / joint gizmos with draggable handles, physics presets, simulate-in-editor, animation clip / morph preview, audio mixer / audition / source preview, snap steps, view presets, model import (glTF, FBX, OBJ), scene save/load, lights and environment; see [docs/EDITOR.md](docs/EDITOR.md) |
| Audio (`engine/audio/`) | working, **verified by offline rendering only (nothing has been listened to)**: voices with 3D spatialisation (distance models, Doppler, stereo / 5.1 / 7.1 panning, parametric binaural mode, air absorption, raycast occlusion), a DSP node-graph mixer (buses, filters, delay, FDN reverb, side-chain compressor, limiter) with a project `mixer.json`, WAV / OGG / FLAC / MP3 with streaming, `.sound` assets (variations, randomised pitch and volume), `AudioSource` / `AudioListener` / `ReverbZone` / `ImpactSound` components, SDL3 output, scriptable (also from Rust), editor mixer panel and previews, `ignis_run --audio-out` to bounce a scene to a WAV; see [docs/AUDIO.md](docs/AUDIO.md) |
| Cluster geometry, occlusion, streaming | working on both backends: Nanite-style cluster hierarchies culled and LOD-selected on the GPU (meshes, terrain chunks, scatter cells), two-phase Hi-Z occlusion culling (GPU-built pyramid, also for shadow casters), and a streaming manager for textures, mesh LODs, cluster data, audio and terrain tiles with asynchronous uploads; see [docs/CLUSTERS.md](docs/CLUSTERS.md), [docs/OCCLUSION.md](docs/OCCLUSION.md), [docs/STREAMING.md](docs/STREAMING.md) |
| VFX (`engine/vfx/`) | working: `.vfx` particle effects simulated on the CPU (sprites, ribbons, mesh particles, lights, sound hooks) or the GPU (compute, both backends), wind, `ParticleEmitter` component, script API, editor preview and curve editing; see [docs/VFX.md](docs/VFX.md) |
| Launcher (`launcher/`) | working: Rust + egui; engine versions side by side (checked downloads), projects from samples, open / play / build, self-update with its own releases; Windows installer and Linux tarball, both installed, updated and uninstalled in CI; see [docs/LAUNCHER.md](docs/LAUNCHER.md) |
| Lumina GI, C# host | **not started** |

## Build & test

Needs CMake 3.24+, Ninja (recommended), a C++23 compiler, and network access at configure time (SDL3, volk, Vulkan headers and VMA are fetched and pinned). The Vulkan and Direct3D 12 paths also need the DirectX Shader Compiler (`dxc`, from the Vulkan SDK or `-DIGNIS_DXC_DIR=<folder>`; `.github/scripts/fetch-dxc.sh` downloads the pinned one) and SDL3's Linux build dependencies (see `.github/workflows/ci.yml` for the exact apt list). Use `-DIGNIS_VULKAN=OFF` for a core-only build with no downloads.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/hello                                  # headless ECS/jobs/graph smoke demo
./build/vk_triangle                            # windowed Vulkan demo (Esc to quit)
./build/vk_triangle --particles                # + GPU particle sim on the async-compute queue
./build/vk_triangle --headless out.ppm         # offscreen render, no display required
./build/fly_camera                             # fly through the demo scene: hold right mouse + WASD/QE, Shift = fast
./build/fly_camera --gltf samples/assets/checker_cubes.gltf   # any .gltf/.glb, auto-framed
./build/fly_camera --headless out.png          # offscreen frame as PNG; add --api d3d12 on Windows
./build/ignis_editor                              # the editor (Vulkan): hierarchy, inspector, viewport with gizmos, assets
./build/ignis_editor --headless-ui ui.png --import samples/assets/checker_cubes.gltf   # render the editor UI offscreen
./build/ignis_hwcheck --report hwcheck.txt        # hardware validation report (see docs/HARDWARE.md)
```

The Vulkan tests (`vulkan_headless`, `vulkan_async`) run on any Vulkan 1.3 device, including software ones (Mesa lavapipe), with validation layers **and synchronization validation** on, and report SKIP if no device exists. `IGNIS_COMPUTE_MODE=shared|separate|dedicated` forces how async compute maps to queues (for testing). Set `IGNIS_VALIDATION=1` to enable validation in any program.

```bash
# Rust bindings (needs the CMake build above)
cargo test --manifest-path bindings/rust/ignis-rs/Cargo.toml

# Rust script plugin, run by the engine (see docs/SCRIPTING.md)
cargo build --release --manifest-path bindings/rust/examples/spinner/Cargo.toml
build/ignis_run --script bindings/rust/examples/spinner/target/release/libspinner.so
```

Options: `-DIGNIS_VULKAN=OFF`, `-DIGNIS_SANITIZE=ON` (ASan/UBSan), `-DIGNIS_SHARED=ON` (shared C ABI library), `-DIGNIS_BUILD_TESTS=OFF`, `-DIGNIS_BUILD_SAMPLES=OFF`.

## License

Dual-licensed under [MIT](LICENSE-MIT) or [Apache-2.0](LICENSE-APACHE), at your option.
