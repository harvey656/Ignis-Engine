# Shaders

Ignis has **one set of HLSL shaders for both backends**, compiled by the DirectX Shader Compiler (DXC): to SPIR-V for
Vulkan and to DXIL (shader model 6) for Direct3D 12. Both scene renderers and both UI renderers use the files in `shaders/`.

| Stage | What | State |
|---|---|---|
| 1 | DXC toolchain: `ShaderCompiler`, shipped DXC library, CI | done |
| 2 | Vulkan renderer on the shared HLSL (SPIR-V) | done |
| 3 | D3D12 renderer on the same files (DXIL) | done |
| 4 | Hot reload, variants, cache, project shader folders | done |

## The shader files (`shaders/`)

Every shader is `shaders/<name>.<stage>.hlsl` (`vert`, `frag` or `comp`) with entry point `main`. At build time CMake runs
`dxc -spirv -fspv-target-env=vulkan1.3 -fspv-preserve-interface -HV 2021 -O3 -T {vs,ps,cs}_6_6 -D IGNIS_SPIRV=1` on each and turns the result into a header
(`build/shaders/<name>.<stage>.h`, array `spv_<name>_<stage>`) that the renderer embeds, so nothing is read from disk at run time.
Variants are extra compiles with a define: `SKINNED` for `mesh`, `shadow` and `prepass` vertex shaders, `CLOUD_PASS` for
`sky.frag` (built as `sky_clouds.frag`). Changing any `.hlsli` rebuilds every shader. The build needs the `dxc` executable: from
`IGNIS_DXC_DIR` (or `../bin` next to it), the Vulkan SDK, or `PATH`.

- `ignis.hlsli` holds the binding model, shared by every shader:
  - set 0, binding 0: the bindless texture table `gTextures` (combined image samplers; the sampler is chosen per slot by the
    engine). Read it with `tex_sample(i, uv)`, `tex_level`, `tex_grad`, `tex_bias`, `tex_load`, `tex_size`, `tex_levels`. It is a
    sized array of 4096 (`IG_MAX_TEXTURES`): DXC 1.10 writes invalid SPIR-V for an unbounded `vk::SampledTexture2D` array, so the
    Vulkan backend caps the table at `min(device limit, 4096)`.
  - set 0, binding 1: bindless storage buffers `gBuf[]` (`RWByteAddressBuffer`), read with `buf_u` / `buf_f`, written with
    `buf_set_u` / `buf_set_f`.
  - set 1, binding 0: the per-frame scene block `gScene`, read as float4 records with `S(i)` / `Su(i)`.
  - push constants: `IG_PUSH(Type, name)`. Pack arrays as `float4`/`uint4` (DXC gives push-constant arrays a 16-byte stride); the
    common 96-byte block is `PCWords`, read with `PCU(pc, i)` / `PCF(pc, i)`.
  - `gmod` (GLSL-style `mod`) and `mulc(c0, c1, c2, c3, v)` (multiply by a column-major matrix given as four columns).
- `vertex_common.hlsli` holds the mesh vertex layout (`VIn`), the per-draw push block, model/normal transforms, skinning, wind sway
  and alpha test, shared by the mesh, shadow and depth-prepass shaders.
- For Direct3D 12 the same files are compiled with `-T {vs,ps,cs}_6_0 -D IGNIS_DXIL=1` into `build/shaders/<name>.<stage>.dxil.h`
  (array `dxil_<name>_<stage>`); `dxc` signs them when `dxil.dll` sits next to it (the Windows package). The bindings map to the
  bindless root signature: textures t0..t4095 space0, buffers u0..u4095 space1, the scene block a root SRV at t0 space1, push
  constants 32 root constants at b0 (so a push block is at most 128 bytes), and three static samplers s0..s2 (clamp, repeat,
  mirror). Vulkan picks a texture's addressing per slot and D3D12 per call, so the helpers say which they need: the plain ones
  clamp on D3D12, `tex_level_rep` / `tex_grad_rep` repeat, and `tex_wrap(slot, uv, wrap)` follows a material's wrap mode.
- The few real differences between the backends are `#if IGNIS_DXIL` blocks: fullscreen and UI vertex shaders flip y (D3D12 clip
  space is y up in every pass), the cloud image's rows run the other way (`kImgY` in `sky.frag`), morph weights ride in root
  constants, and the light shafts read depth with `Load`. A pixel shader takes the same inputs, in the same order, as its vertex
  shader writes (D3D12 matches them by register).
- Scene passes draw with a negative-height viewport (y up); fullscreen passes do not. Write stage inputs and outputs with explicit
  `IG_LOC(n)` locations so vertex and pixel stages match.

## The compiler (`render/shader_compiler.h`, library `ignis_shaderc`)

```cpp
ignis::ShaderDesc d;
d.source = text;              // HLSL
d.path = "shaders/mesh.hlsl"; // names the file in errors; #include "x" is looked up next to it, then in include_dirs
d.entry = "ps_main";
d.stage = ignis::ShaderStage::Pixel;
d.target = ignis::ShaderTarget::Spirv;   // or Dxil
d.defines = {{"SKINNED", "1"}};
ignis::ShaderResult r = ignis::ShaderCompiler::get().compile(d);
// r.ok, r.code (SPIR-V words / DXIL container), r.log (errors and warnings), r.includes (every file read: for hot reload)
```

- Shaders are HLSL 2021 (`-HV 2021`), shader model 6.0 by default (`shader_model`). SPIR-V targets Vulkan 1.3.
- `IGNIS_SPIRV` or `IGNIS_DXIL` is defined to 1 so a shader can branch on the target.
- Release builds use `-O3` and strip DXIL debug data and reflection; `debug = true` gives `-Zi -Od` with embedded debug info.
- `dxc_arguments(desc)` returns the exact command line, which also works with the `dxc` executable.

## Hot reload and project shaders (`render/shader_library.h`)

Each backend has a `ShaderLibrary` (`be->shaders()`) that the renderers take their code from by name (`"mesh.frag"`,
`"mesh_skin.vert"`, ...). It starts with the code built into the engine and can compile replacements from source while running.

- **Project overrides.** Put a file named like an engine shader in your project's `shaders/` folder (or pass `ignis_run --shaders DIR`)
  and it replaces the engine's: copy `mesh.frag.hlsl` from the engine's `shaders/` folder and change it. Folders are searched in
  order: `--shaders`, then `<project>/shaders`, then the engine's own sources. An override can `#include "ignis.hlsli"` and the other
  engine headers; a header next to it with the same name wins for that shader. Overrides are compiled when the game starts (DXC ships
  next to the executables).
- **Hot reload.** With a window, `ignis_run` and the editor look for changed sources twice a second; the editor's *Edit > Reload
  Shaders* looks at once. A shader is recompiled when its file or anything it includes changes, then the renderers rebuild their
  pipelines (after waiting for the GPU). A shader that does not compile keeps its last good code and its errors go to the console
  (the editor's Console panel); a shader that compiles but cannot make a pipeline is undone the same way. Deleting an override goes
  back to the engine's shader. `ignis_run --no-hot-shaders` turns the watch off (overrides still compile at start).
- **Engine sources.** The engine's own `shaders/` folder is found through `IGNIS_SHADER_DIR`, then `shaders/` next to the executable
  (packages ship it), then the source tree it was built from. Its files are taken to match the built-in code until they change, so
  editing them in a source checkout also reloads live.
- **Variants.** A shader name is a source file plus at most one define (`mesh_skin.vert` = `mesh.vert.hlsl` with `SKINNED`). The table
  comes from the build (`cmake/IgnisShaders.cmake` writes it next to the embedded code), so overriding `mesh.vert.hlsl` replaces both.
- **Cache.** Compiled code is kept in `<project>/.cache/shaders` (without a project: the system temp folder), keyed by the source,
  the compile arguments and the contents of every included file, so starting again does not compile again.

From code: `setup_shader_sources(lib, project_dir, extra_dir)` points a library at those folders and `refresh_and_reload(lib, force,
&scene_renderer, &ui_renderer, ...)` recompiles and rebuilds (`render/shader_reload.h`); the samples' `VulkanApp` / `D3D12App` wrap it
as `app.reload_shaders()`.

Limits: an override must keep the engine shader's interface (inputs, outputs, bindings, push block), since the renderers build the
same pipelines around it; overriding a header (`ignis.hlsli`, `vertex_common.hlsli`) in a project only affects shaders compiled from
that project, not the engine's own built-in code. Changing push-constant layouts or adding passes still needs C++.

## Where DXC comes from

DXC is loaded at run time, so the engine builds and runs without it; `ShaderCompiler::get().available()` is false and `error()`
says why. It looks, in order, at:

1. `IGNIS_DXC`: the library file, or the folder holding it;
2. the executable's folder (the engine downloads ship it there);
3. the system library path.

The library is `libdxcompiler.so` on Linux and `dxcompiler.dll` on Windows. On Windows, `dxil.dll` must sit next to it: it signs DXIL,
and Direct3D 12 refuses unsigned shaders unless the experimental-shader-models feature is on.

When building from source, pass `-DIGNIS_DXC_DIR=<folder>` to copy DXC next to the build's executables and into the packages. The
pinned version is **v1.10.2611**; `.github/scripts/fetch-dxc.sh` downloads it (the GitHub release on Linux, the
`Microsoft.Direct3D.DXC` NuGet package on Windows). The DXC API headers are in `third_party/dxc` (University of Illinois/NCSA
licence).
