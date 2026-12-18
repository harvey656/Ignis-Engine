# Shaders

Ignis is moving to **one set of HLSL shaders for both backends**, compiled by the DirectX Shader Compiler (DXC): to SPIR-V for
Vulkan and to DXIL (shader model 6) for Direct3D 12. Until that move is finished, the renderers still use their own shaders (GLSL
compiled by glslang for Vulkan, inline HLSL compiled by FXC for D3D12).

| Stage | What | State |
|---|---|---|
| 1 | DXC toolchain: `ShaderCompiler`, shipped DXC library, CI | done |
| 2 | Vulkan renderer on the shared HLSL (SPIR-V) | planned |
| 3 | D3D12 renderer on the same files (DXIL) | planned |
| 4 | Hot reload, variants, cache, project shader folders | planned |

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
