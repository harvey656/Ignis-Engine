# Scripting

A script is a **shared library** (`.dll` / `.so` / `.dylib`) loaded by the `ignis_run` runtime (or any host built on
`engine/script`). It can be written in anything that exports C functions; Rust has first-class support.

```
ignis_run --script PLUGIN [--scene FILE.json] [--gltf FILE] [--hdr FILE.hdr] [--fly] [--api vulkan|d3d12]
          [--headless OUT.png --frames N] [--validation] [--no-hot-reload]
```

Windowed, the plugin file is polled; rebuild it while the window is open and the runtime calls `ignis_script_stop`, loads
the new library (from a temp copy, so the linker can overwrite the original on Windows) and calls `ignis_script_start`
again. The **world survives** a reload (entities and components stay); plugin-global state does not, so a script that
spawns in `start` should clean up in `stop` or tolerate duplicates. `--headless` runs a fixed 1/60 s step for N frames and
writes the last frame as a PNG (used by CI).

## The ABI (`include/ignis/script.h`)

A plugin exports four functions:

| function | when |
|---|---|
| `uint32_t ignis_script_abi(void)` | returns `IGNIS_SCRIPT_ABI_VERSION` (1); a mismatch refuses the load |
| `int ignis_script_start(IgnisScriptContext*)` | after load / reload; nonzero aborts the host |
| `void ignis_script_update(IgnisScriptContext*)` | once per frame, main thread |
| `void ignis_script_stop(IgnisScriptContext*)` | before unload and at exit |

`IgnisScriptContext` carries the world, `IgnisCore` (ids of the engine's own components: Transform, Parent, WorldMatrix,
Camera, MeshRenderer, Name, Light), the camera entity, `time`/`dt`/`frame`, `IgnisInput` (key down/pressed, mouse delta
while the right button is held), `IgnisRenderSettings` (shadows, soft shadows, SSAO, bloom, TAA, sky, ... read by the host
every frame, so scripts may change them), an `IgnisHost` (built-in primitives, materials, glTF loading, quit, log) and an
`IgnisApi`: a table of the Core ABI functions, so **a plugin has no link-time dependency on the engine**.

Conventions are the engine's: right-handed, +Y up, cameras and lights look down -Z, quaternions are (x, y, z, w), matrices
are column-major, angles in radians. The host calls `ignis_propagate_transforms` after each `update`, so scripts only
write `Transform`. A mesh entity needs `Transform`, `WorldMatrix` (derived, add it zeroed) and `MeshRenderer`.

## Animation

`load_gltf` registers one animation entry per clip of the file (indices are global, in load order). A script lists and drives
them through the host table (`animation_count`, `animation_name`, `animation_duration`, `animation_play(index, loop, speed)`,
`animation_stop`); the host advances every playing clip each frame and writes the pose into the entities' `Transform`s, after the
script's `update` and before transform propagation. From Rust: `ctx.animation_count()`, `ctx.play_animation(i, true, 1.0)`, ... Without a
script, `ignis_run --gltf model.gltf --play` loops all clips. Skinned meshes (glTF skins) follow their joint entities automatically.
`samples/assets/wave_column.gltf` is a small skinned, animated model (`tools/make_sample_skinned.py` regenerates it).

## Rust

`bindings/rust/ignis-rs` with the `plugin` feature links nothing from the engine and routes every call through the
`IgnisApi` table instead:

```toml
[lib]
crate-type = ["cdylib"]
[dependencies]
ignis-rs = { path = "...", features = ["plugin"] }
```

```rust
use ignis_rs::{export_script, Context, Script};
struct MyScript;
impl Script for MyScript {
    fn start(ctx: &mut Context) -> Self { /* spawn entities */ MyScript }
    fn update(&mut self, ctx: &mut Context) { /* per frame */ }
}
export_script!(MyScript);
```

Panics are caught at the boundary (the frame's update is skipped) rather than unwinding into C++. A complete example is
[`bindings/rust/examples/spinner`](../bindings/rust/examples/spinner). Without the feature, `ignis-rs` links the engine
as a library and also offers `World::register_core`, `propagate_transforms`, and the core component types for host-side tools.

## C / C++

Include `ignis/script.h`, export the four functions (`IGNIS_SCRIPT_EXPORT`), and use `ctx->api->...` for world access.
`tests/script_plugin.cpp` is a minimal plugin.

## Limits (current)

Scripts run on the main thread and are trusted native code (no sandbox). Asset handles are plain indices into the host's
tables. No physics or animation yet. Verified on Linux with software Vulkan; the D3D12 runner path is built and tested in
CI only.
