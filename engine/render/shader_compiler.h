#pragma once
// Runtime shader compiler: one HLSL source compiled by DXC (the DirectX Shader Compiler) to SPIR-V for Vulkan or DXIL for D3D12.
//
// DXC is loaded on first use from its shared library (libdxcompiler.so / dxcompiler.dll; on Windows dxil.dll next to it signs the DXIL):
// IGNIS_DXC (a file or a folder) first, then the folder of the running executable, then the system's library path. Without it,
// available() is false and compile() fails with a message; the engine's built-in shaders do not need it (they are compiled when the
// engine is built), only shaders made or changed while it runs (hot reload, material graphs).
//
// Thread safety: compile() may be called from several threads; each call uses its own DXC compiler object.
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ignis {

enum class ShaderTarget : uint32_t { Spirv = 0, Dxil = 1 };
enum class ShaderStage : uint32_t { Vertex = 0, Pixel = 1, Compute = 2 };

struct ShaderDesc {
  std::string source;                 // HLSL text
  std::string path;                   // where it came from: names it in errors, and its folder is searched first for #include "..."
  std::string entry = "main";
  ShaderStage stage = ShaderStage::Pixel;
  ShaderTarget target = ShaderTarget::Spirv;
  std::string shader_model = "6_0";   // profile suffix: vs_6_0, ps_6_0, cs_6_0
  std::vector<std::pair<std::string, std::string>> defines;   // -D name=value (value may be empty)
  std::vector<std::string> include_dirs;                       // searched after the source's folder
  std::vector<std::string> extra_args;                         // passed to DXC as they are
  bool debug = false;                 // embed debug info, no optimisation
};

struct ShaderResult {
  bool ok = false;
  std::vector<uint8_t> code;          // SPIR-V words (little endian) or a DXIL container
  std::string log;                    // errors and warnings, as DXC prints them
  std::vector<std::string> includes;  // files pulled in by #include (absolute), for hot reload
};

// The DXC arguments for `desc` (without the source): what compile() passes, for logs and tests.
std::vector<std::string> dxc_arguments(const ShaderDesc& desc);
// "vs_6_0" etc.
std::string shader_profile(ShaderStage stage, const std::string& shader_model);
// The folder of the running executable (empty if unknown).
std::filesystem::path executable_directory();

class ShaderCompiler {
 public:
  // The process-wide compiler (loads DXC on first call).
  static ShaderCompiler& get();

  bool available() const { return create_ != nullptr; }
  const std::string& library() const { return library_; }   // the file that was loaded
  const std::string& error() const { return error_; }        // why it is not available

  ShaderResult compile(const ShaderDesc& desc) const;

  ShaderCompiler(const ShaderCompiler&) = delete;
  ShaderCompiler& operator=(const ShaderCompiler&) = delete;

 private:
  ShaderCompiler();
  ~ShaderCompiler();
  void* lib_ = nullptr;
  void* create_ = nullptr;   // DxcCreateInstanceProc
  std::string library_, error_;
};

}  // namespace ignis
