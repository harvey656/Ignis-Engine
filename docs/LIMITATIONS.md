# Known limitations and what is untested

Kept honest on purpose; update it when something changes. Each area's own document has the details (linked below); this page is the summary.

## Verification

* **No real GPU has run any of this.** Vulkan is verified on Mesa lavapipe with validation and synchronization validation; D3D12 only on WARP in CI. Performance numbers and driver quirks are unknown.
* `ignis_hwcheck` ([docs/HARDWARE.md](HARDWARE.md)) is the one-command hardware validation; until it has been run on a real GPU, everything below stays unverified. A lost device (`VK_ERROR_DEVICE_LOST`, `DXGI_ERROR_DEVICE_REMOVED`) ends the program with an error: there is no recovery path.
* Async compute: only the *shared* single-queue mode has been exercised. The separate-queue and dedicated-family paths (and `CONCURRENT` sharing) are untested on hardware.
* The SDL3 window layer is verified on X11 only.
* CI builds Linux (everything, the Vulkan tests on lavapipe) and Windows three ways: core only, with D3D12 (tests on WARP), and with Vulkan + D3D12 + the window layer. The Windows Vulkan build is compiled and its CPU tests run, but the
  hosted Windows machines have no Vulkan device, so no Vulkan frame has been drawn on Windows. There is no macOS or Android target.
* A sanitizer job (ASan + UBSan, leak checking on) runs every CPU test on Linux. The fuzz tests (`fuzz_files`, `fuzz_json`, `net_fuzz`) are deterministic mutation runs over the sample content and captured traffic, not
  coverage-guided fuzzing; they have found and fixed real bugs, which says there are probably more.
* Nothing has been profiled at scale: no measurements of large worlds, thousands of networked entities or long play sessions.

## Rendering

* Forward renderer only; no deferred path and no global illumination (Lumina is not started).
* Cluster geometry ([docs/CLUSTERS.md](CLUSTERS.md)) is for static, unskinned, unmorphed meshes; seam vertices are never moved, which limits how far heavily split meshes reduce.
* Occlusion culling ([docs/OCCLUSION.md](OCCLUSION.md)) is conservative and one frame late for items without history; whole-item tests cannot hide parts of big meshes (clusters can).
* Streaming ([docs/STREAMING.md](STREAMING.md)) swaps whole mip chains and whole mesh buffers; there are no sparse or partially resident GPU resources.
* The renderers' shaders are one set of HLSL files in `shaders/` (DXC to SPIR-V and DXIL), but the D3D12 path is verified only on WARP in CI. The D3D12 demo and test shaders (`samples/common/demo_d3d12.h`) are still compiled at run time by FXC. D3D12 needs a driver with shader model 6.0.
* Morph targets: tangents are ignored, at most 32 targets per mesh (24 on D3D12, where the weights ride in the 32 root constants; larger meshes fall back to the CPU path). The GPU path widens culling bounds conservatively.
* Editor animation preview: preview only (no clip authoring or timeline). Morph weights are per mesh, not per entity, for imported models, and clips are re-read from the glTF file on disk (a moved or missing file hides its clips).
* `PoseBlender` and the animation graph ignore morph weights channels; play such clips with an `Animator` or set weights from a script.
* Editor workspaces ([docs/EDITOR.md](EDITOR.md#workspaces)): Material Graph, Sequencer and Scripting are previews (a placeholder panel next to the existing tools), and the Layers panel has one Default layer; named layers, node-based materials, timelines, light baking and an in-editor script editor are not there yet.
* Sky and weather ([docs/LIGHTING.md](LIGHTING.md)), 0.1.1: one sky per scene (the first `Sky`, `Clouds` and `Weather` components); the environment map used for ambient light and reflections does not contain the clouds, and nothing above the clouds is drawn from inside or above the deck (cameras are expected below it). Cloud shadows and the dimming of the sun come from the deck directly above a point along the light; there is no rain, snow, fog volume or lightning yet, and weather presets are built in (not editable assets). Light that bounces between surfaces (global illumination) is a later Lumina step.
* Project settings ([docs/PROJECTS.md](PROJECTS.md#project-settings)), 0.1.2: the editor applies the effect switches, Simulate's timing, bus volumes and input actions; the rendering, streaming and window pages only take effect in the game (`ignis_run`). Input actions are keyboard and mouse buttons only (no gamepads, axes or key chords yet).
* Plugins ([docs/PLUGINS.md](PLUGINS.md)), 0.1.2: a first step. Plugins get load, frame, editor panel and unload hooks only; they cannot read or change the scene, assets, renderer or audio yet, and cannot add components, menus or importers. A plugin is native code with full access to the machine (no sandbox); its library is not unloaded and reloaded while it changes on disk (turn it off and on, or press the refresh button in Edit > Plugins).
* Editor thumbnails: rendered with the default sky and the scene's own lights only; terrain, water, scatter and particles do not appear in them (those are built by editor systems the thumbnail document does not run). The custom title bar's resize and snap behaviour depends on the window manager; Preferences can switch back to the system frame.

## Terrain, VFX and UI

* Terrain ([docs/TERRAIN.md](TERRAIN.md)): no geomorphing (a level change pops by at most `lod_error_px` pixels); chunk meshes are append-only on the GPU, so rebuilding a terrain after a parameter change
  keeps the old uploads until the renderer is recreated. Without `TerrainLayers`, ground detail is limited by the one baked splat texture. With it: no height-based blending between layers, layer images are not block-compressed or streamed, and paged (`height_tiles`) terrains ignore `TerrainLayers`.
* VFX ([docs/VFX.md](VFX.md)): particles are not in the TAA motion vectors and receive no shadows; the GPU simulation has no sub-emitters, events, sounds, physics collisions, ribbons, mesh particles or
  sorting. The D3D12 particle code is validated on WARP only.
* Brushes ([docs/BRUSHES.md](BRUSHES.md)): the CSG does not fix T-junctions, so hairline cracks can show along cut edges. Brush colliders follow the entity's local `Transform`, so a parented
  brush collides in the wrong place. Vertex editing keeps brushes convex, and a mesh converted from brushes is not removed on undo. BSP
  visibility only culls in sealed areas (a leaking area sees all of itself) and is rebuilt at load and after every brush change (a script's
  included) on the main thread, not saved: a change stalls a frame for the build (about 70 ms for the Brush Keep sample). There are no detail
  brushes or area portals (doors that close without a rebuild).
* Characters ([docs/CHARACTER.md](CHARACTER.md)): characters do not push dynamic bodies, are not pushed by them and are not carried by moving
  platforms; scattered foliage has no colliders. No crouching, swimming or slope speed change. Worlds use 32-bit floats with no floating origin, so
  keep play areas within about 8 km of the origin; entities are not streamed in and out by world cell.
* UI ([docs/UI.md](UI.md)): left-to-right text only (no shaping, bidi, colour glyphs or ligatures); single-line text fields without IME or undo; vertical scrolling only; world-space panels are drawn after
  tone mapping without a depth test.

## Physics

* Fixed 1/120 s step, 12 sequential-impulse iterations, single-threaded and deterministic. Very large piles are chaotic: the bowl-pile test tolerates up to two escapees (about 5% of random seeds eject a body, with the old code too).
* Joint limits are soft under hard impacts (a 6 m/s hit overshoots a 0.5 rad cone limit to about 0.7).
* 6-DOF: axes are solved one row at a time, so large simultaneous rotations about several limited axes are only approximately respected; one spring setting and one motor per joint, not per axis.
* Gear: needs the two bodies to be hinged separately; the angle error is measured and fed back, but a gear train under heavy load can still lag.
* No joint-only entities without colliders, no dynamic triangle meshes (use compounds), no triggers that are triangle meshes, no per-pair collision callbacks.

## Navigation and AI

* Navigation ([docs/NAVIGATION.md](NAVIGATION.md)): axis-aligned rectangle polygons; one navmesh per world (per-agent-size meshes need separate bakes); erosion is brute force, so large volumes with
  small cells bake slowly; crowd avoidance is 2D.
* AI ([docs/AI.md](AI.md)): decisions are per agent (no shared squad blackboard); sight is one ray to the target's aim point and hearing ignores walls; trees are edited as JSON, with no node graph editor.

## Networking

Details in [docs/NETWORKING.md](NETWORKING.md#limits). In short:

* IPv4 only. Encryption is opt-in; authentication is one shared password plus a pinned server key, with no user accounts or tokens.
* One server process, no clustering; `ignis_relay` is a single process too, and peers behind two symmetric NATs stay on the (bandwidth-limited) relay.
* A replicated entity's records must fit one datagram (about 1.1 kB); at most 31 replicated components of 32 fields each. Physics is simulated on the server only.
* Lockstep: at most 16 players, the simulation must be deterministic across the peers' builds, and there is no protection against a network split into two groups that each carry on.
  A malicious lobby host can feed a joiner anything it likes (the state snapshot is hash-checked against the host's own claim, not against the other peers).
* Real-network behaviour (packet loss, NAT kinds, MTU) is tested on the in-memory simulator and the loopback interface only.

## Audio

Details in [docs/AUDIO.md](AUDIO.md#limits). In short:

* **Nothing audible has been verified**: the tests render offline and assert on samples; the SDL device ran only with the `dummy` driver. How it sounds has not been judged by a person (`ignis_audiocheck`, `ignis_run --audio-out`).
* Binaural mode is a parametric head model, not an HRTF. No device-loss recovery. Streams cannot seek during playback. Occlusion is one all-or-nothing ray per source; reverb zones are placed by hand.
* Scene files start components from their C++ defaults (typed registrations); components registered from the C ABI or Rust by size alone still load omitted fields as zero.

## Engine core and tooling

* Jobs are work-stealing threads, not stackful fibers. ECS components must be trivially copyable.
* The C ABI (`include/ignis/ignis.h`, `script.h`) and the Rust bindings cover jobs, the ECS, scenes, physics and the scripting host API; the renderer, editor and launcher have no C API. There is no C# host.
* Scripts are trusted native code with no sandbox ([docs/SCRIPTING.md](SCRIPTING.md)).
* Joint structs are passed to scripts by pointer without a size, so the layout of `IgnisJointDesc` can never change; new joint features reuse existing fields.
* Importing ([docs/IMPORTING.md](IMPORTING.md)): glTF, FBX and OBJ. FBX blend shape animation, in-between shapes, second skins,
  separate roughness / metalness / opacity maps, texture UV transforms, NURBS, lines and points are not imported; FBX animation is baked to
  linear keys (more keys than the file had). The axis change of a Z-up FBX stays as a rotation on its top-level nodes. A reimport replaces meshes, materials and textures in place but does not
  rebuild an instance's node hierarchy (nodes added to the file appear on the next import), and a model that grew keeps its old slot counts
  unless it is the last import. The editor notices changes by polling modification times about once a second. Images: only the
  first image of a DDS / KTX2 (mip 0, first layer or face) and its own mips are not used; float images used as textures are clamped to 0..1;
  PSD needs the flattened composite (no layers); KTX2 with Basis Universal or Zstandard, ASTC / ETC2 data and multi-part or deep EXR are refused.
* Import processing: flat-shaded meshes get no levels of detail; the simplifier keeps borders and seams exact, so meshes with many seams
  simplify less. Convex decomposition is voxel based (a few percent coarse). `MeshCollider.mesh` is a raw index into the scene's meshes.
  Lightmap UVs are laid flat per facing direction, so curved charts stretch a little and folds within one direction can overlap at
  coarse sizes; there is no lightmap baker. BC7 is slow on large
  textures, and textures whose size is not a multiple of 4 stay uncompressed.
* Asset cache and packaging ([docs/PACKAGING.md](PACKAGING.md)): only models are cooked; images loaded on their own (environment maps,
  UI images, terrain maps) and audio are read and decoded from their source files as before, and go into a package as they are. There is no
  pack file or virtual file system: a packaged game is a folder of loose files. Packaging does not build the Rust script (build it first),
  does not sign or notarise the executable, and makes a package for the platform it runs on only. Textures of a cooked model are left out
  when no other file names them by file name; a texture a script builds a path to at run time must be kept by hand (`--keep-sources`).
  The zip writer has no Zip64 (packages under 4 GiB). The cache checks a model's dependencies by size and time first, so a file rewritten
  with the same size within the file system's time resolution is not noticed.
* Prefabs: an entity remembers at most four removed and four added components relative to its prefab; reparenting inside a prefab file by hand is not picked up by existing instances;
  references from a prefab to entities outside it are cleared; undo after *Apply* restores the instances but not the prefab file; prefab paths are relative to the project, so move them together.
* Launcher ([docs/LAUNCHER.md](LAUNCHER.md)): downloads are checked against the release's SHA-256 manifest, but releases are not signed, so the trust is in the GitHub repository. The installers are not
  code-signed (Windows SmartScreen warns on first run). The self-update has an end-to-end test of both installers in CI, not against a real published release.
