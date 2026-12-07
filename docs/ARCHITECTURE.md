# Ignis architecture (v0.1)

## Layout

```
include/ignis/ignis.h   Stable C ABI (the only thing other languages bind to)
engine/core/            jobs.{h,cpp}  ecs.{h,cpp}
engine/render/          render_graph, backend interface, null backend
engine/render/vulkan/   Vulkan 1.3 backend (context, swapchain, backend)
engine/platform/        SDL3 window layer
shaders/                GLSL, compiled to embedded SPIR-V at build time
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

Known gaps: no write-after-read hazards or read-only sharing analysis, images only (no buffers), no mips/arrays/MSAA/subresource states, no pass merging.

## Vulkan backend

* Vulkan 1.3 required (dynamic rendering + synchronization2); loaded at runtime through volk, so there is no link-time dependency on the loader. Picks the best GPU (discrete > integrated > virtual > CPU) that can present to the window surface.
* Memory via VMA. Transient images of one alias slot are created separately and bound to **one shared allocation**; first use of each is a transition from `UNDEFINED` with a full memory dependency, which also orders it against the previous occupant. Verified on a real device in `test_vulkan_headless` (3 intermediate targets, 2 allocations).
* Frames in flight: 2, each with its own command pool, fence, acquire semaphore and descriptor pool. Present waits on a per-swapchain-image semaphore. Swapchain is recreated on resize / out-of-date / minimize.
* Headless mode renders to an offscreen sRGB image with host readback (used by CI and the PPM screenshot path).
* Validation layers via `IGNIS_VALIDATION=1` or `VulkanBackendDesc::validation`; tests assert zero validation messages (the harness was verified to catch a deliberately illegal draw).

Limitations: everything executes on the graphics queue (async-compute overlap is computed but not scheduled onto a compute queue); no buffers or bindless yet; no pipeline cache; the demo shaders are GLSL (Slang is the long-term plan); only tested on Mesa llvmpipe (software) so far, **not on real GPU hardware**, and not on Windows.

## Roadmap (suggested order)

1. Render graph buffers + compute queue scheduling (timeline semaphores) so async compute is real; pipeline cache; bindless descriptors.
2. D3D12 backend behind `IRenderBackend`, then validate on real Windows / GPU hardware.
3. Deferred ECS command buffers; scene-graph layer.
4. JSON scene/prefab serialization (deterministic output), reflection layer, `[IgnisExport]`.
5. Hot reload of C++ modules; Rust module loader; C# host (NativeAOT).
6. Editor shell, then Lumina GI / meshlets / audio / netcode as separate modules.
