# Ignis Engine

Lightweight, data-oriented, polyglot game engine: **C++23 core + Rust modules**, Vulkan 1.3 and DirectX 12 targets (Windows + Linux).

> **Status: v0.1 runtime skeleton.** The architecture's load-bearing pieces exist and are tested. Rendering backends, editor, scripting and everything else in the vision are roadmap, not shipped. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## What works today

| Piece | State |
| --- | --- |
| Job system (work-stealing threads, counter joins, helping waits) | working, TSan-clean. Not yet stackful fibers |
| Archetype ECS (SoA columns, type-erased, parallel `each`) | working; trivially-copyable components only |
| Render graph (culling, ordering, barriers, transient aliasing, async-compute overlap analysis) | working, backend-neutral; headless `null` backend |
| C ABI (`include/ignis/ignis.h`) | jobs + ECS exposed, versioned |
| Rust bindings (`bindings/rust/ignis-rs`) | wrap the ABI, tests pass |
| Vulkan 1.3 / D3D12 backends, window, editor, Lumina GI, scripting | **not started** |

## Build & test

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/hello
```

```bash
# Rust bindings (needs the CMake build above)
cargo test --manifest-path bindings/rust/ignis-rs/Cargo.toml
```

Options: `-DIGNIS_SANITIZE=ON` (ASan/UBSan), `-DIGNIS_SHARED=ON` (shared C ABI library), `-DIGNIS_BUILD_TESTS=OFF`, `-DIGNIS_BUILD_SAMPLES=OFF`.
