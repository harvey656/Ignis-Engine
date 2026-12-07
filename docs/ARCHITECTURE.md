# Ignis architecture (v0.1)

## Layout

```
include/ignis/ignis.h   Stable C ABI (the only thing other languages bind to)
engine/core/            jobs.{h,cpp}  ecs.{h,cpp}
engine/render/          render_graph, backend interface, null backend
engine/abi/             C ABI implementation (exceptions never cross it)
bindings/rust/ignis-rs  Rust wrapper over the ABI
tests/  samples/
```

Each subsystem is its own CMake target (`ignis_core`, `ignis_render`, `ignis`) to keep "pay for what you use" real.

## Decisions made

* **C++23 core, Rust for modules** (netcode, procgen later). Rust talks only through the C ABI, so the same ABI serves C#/Luau/TS later.
* **Targets:** Windows + Linux; Vulkan 1.3 first, D3D12 second. Both implement `IRenderBackend` and consume the render graph's `CompiledGraph`.
* **Scale:** solo/small team; build incrementally with tests.

## Subsystem notes

**Jobs.** Per-worker deques (LIFO local, FIFO steal) plus a shared queue for external submitters. `wait()` executes jobs rather than blocking, so nested `parallel_for` cannot deadlock (tested with a single worker). It is a thread pool today; *stackful fibers* (suspending a job mid-flight) are a later internal change behind the same API. Queues are mutex-guarded; lock-free Chase-Lev deques are an optimization to do once profiling asks for it.

**ECS.** Archetype per sorted component-id set, one byte column per component (SoA). Components are type-erased (`size`/`align`) so foreign languages can register them. Constraints: trivially copyable, align <= 16, size > 0 (use a 1-byte tag). Structural changes during iteration are asserted against in debug builds; deferred command buffers are the planned fix. The "scene-graph hybrid" from the vision is not started.

**Render graph.** Passes declare reads/writes. `compile()`:
1. builds dependencies (RAW/WAW against the latest earlier writer, declaration order),
2. culls passes not contributing to an imported resource or a `side_effect` pass,
3. emits barriers (flagging cross-queue ones),
4. aliases transient resources by lifetime interval (greedy best-fit),
5. lists graphics/async-compute passes with no dependency path between them (overlap candidates).

Known gaps: no write-after-read hazards or read-only sharing analysis, no texture formats/usage flags/subresource states, no pass merging.

## Roadmap (suggested order)

1. Window + Vulkan 1.3 backend: instance/device, swapchain, execute the null-backend demo graph on a real GPU.
2. Resource layer in the render graph (buffers/images, usage, layouts) and real transient heap aliasing.
3. D3D12 backend behind the same interface.
4. Command buffers for deferred ECS structural changes; scene-graph layer.
5. Text-serialized scenes (JSON/YAML), reflection layer, `[IgnisExport]`.
6. Hot reload of C++ modules; Rust module loader; C# host (NativeAOT).
7. Editor shell, then Lumina GI / meshlets / audio / netcode as separate modules.
