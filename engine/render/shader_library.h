#pragma once
// The shaders a backend's renderers use, by name ("mesh.frag", "mesh_skin.vert", ...): the copies compiled into the engine when it was
// built, or code compiled from HLSL sources while it runs (docs/SHADERS.md).
//
//  * Variants: a name is a source file plus at most one define (mesh_skin.vert = mesh.vert.hlsl with SKINNED). The table comes from the
//    build (cmake/IgnisShaders.cmake), so the build and the runtime agree on it.
//  * Source folders (set_source_dirs): searched in order, so a project's shaders/ folder put before the engine's overrides any engine
//    shader by giving a file the same name. An overriding shader's #include "x" is looked up next to it first, then in the folders.
//  * Hot reload (refresh): sources and everything they include are checked for changes; what changed is recompiled; the renderers then
//    rebuild their pipelines (reload_shaders). A shader that fails to compile keeps its last good code and its errors go to the log.
//  * Disk cache (set_cache_dir): compiled code is kept per source text, include contents and arguments, so starting with overrides, or
//    after a restart, does not compile again.
//
// Not thread safe: one thread (the render thread) owns a library.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/material_graph.h"
#include "render/shader_compiler.h"

namespace ignis {

struct BuiltinShader {
  const char* name;     // "mesh_skin.vert"
  const char* file;     // its source, without .hlsl: "mesh.vert"
  const char* define;   // "SKINNED", or "" for none
  const void* data;
  size_t size;          // bytes
};

struct ShaderCode {
  const void* data = nullptr;
  size_t size = 0;
};

// The arguments the engine's shaders are compiled with (the same as the build's): SPIR-V for Vulkan 1.3 at shader model 6.6, DXIL at 6.0.
ShaderDesc engine_shader_desc(ShaderTarget target, const std::string& file_stage, const std::string& define);

// A disk cache of compiled shaders. The key covers the arguments and the source text; an entry also records the contents of the files the
// source included, and is used only while they are unchanged.
class ShaderCache {
 public:
  explicit ShaderCache(std::filesystem::path dir = {}) : dir_(std::move(dir)) {}
  void set_dir(std::filesystem::path dir) { dir_ = std::move(dir); }
  const std::filesystem::path& dir() const { return dir_; }
  // Compiles `desc`, or loads the result of an earlier identical compile. `hit` (optional) tells which happened.
  ShaderResult compile(const ShaderDesc& desc, bool* hit = nullptr);
  uint32_t hits() const { return hits_; }
  uint32_t misses() const { return misses_; }

 private:
  std::filesystem::path dir_;
  uint32_t hits_ = 0, misses_ = 0;
};

class ShaderLibrary {
 public:
  ShaderLibrary(ShaderTarget target, std::span<const BuiltinShader> builtins);

  ShaderTarget target() const { return target_; }
  // The current code of a shader; throws std::out_of_range for a name the engine does not have.
  ShaderCode get(const std::string& name) const;
  bool has(const std::string& name) const { return index_.count(name) != 0; }
  // Where `name` currently comes from: "built-in", or the source file it was compiled from.
  std::string origin(const std::string& name) const;
  std::vector<std::string> names() const;

  // Folders with .hlsl / .hlsli sources, the first one winning. Empty: built-ins only. Takes effect at the next refresh().
  void set_source_dirs(std::vector<std::filesystem::path> dirs);
  const std::vector<std::filesystem::path>& source_dirs() const { return dirs_; }
  // Where compiled shaders are cached between runs (empty: no disk cache).
  void set_cache_dir(std::filesystem::path dir) { cache_.set_dir(std::move(dir)); }
  ShaderCache& cache() { return cache_; }

  struct Refresh {
    uint32_t compiled = 0;   // shaders whose code changed
    uint32_t failed = 0;     // shaders that did not compile (they keep their last good code)
    uint32_t reverted = 0;   // shaders back to their built-in code (their override was deleted)
    std::string log;         // errors and warnings, one block per shader
    bool changed() const { return compiled + reverted > 0; }
  };
  // Compiles what changed since the last call. On the first call, a shader whose source is in the LAST folder (the engine's own) is
  // taken to match its built-in code and is compiled only once it changes; pass `force` to compile every shader that has a source.
  Refresh refresh(bool force = false);
  // Undoes the last refresh that changed code (a renderer could not build a pipeline from it): those shaders get their previous code back,
  // and are compiled again only when their sources change again.
  void revert_last();
  // Counts refreshes that changed code; renderers compare it to know whether to rebuild.
  uint64_t generation() const { return generation_; }

  // Compiles a material graph into a pass's pixel shader (`pass`: "mesh.frag", "shadow.frag" or "prepass.frag"), through the disk cache, with
  // the source folders (or, without any, the engine's own shaders) on the include path, so project overrides of the pass apply too.
  ShaderResult compile_graph(const matgraph::Compiled& graph, const std::string& pass);

 private:
  struct Entry {
    BuiltinShader builtin;
    std::vector<uint8_t> code;                    // compiled code; empty = the built-in
    std::filesystem::path source;                 // what `code` was compiled from
    std::filesystem::path seen;                   // the source last looked at (it may have failed to compile)
    std::vector<std::filesystem::path> deps;      // `seen` + its includes, for change checks
    uint64_t stamp = 0;                           // of deps when last looked at
    std::vector<uint8_t> prev_code;               // for revert_last()
    std::filesystem::path prev_source;
  };
  std::filesystem::path find_source(const std::string& file) const;
  ShaderTarget target_;
  std::vector<Entry> entries_;
  std::unordered_map<std::string, size_t> index_;
  std::vector<std::filesystem::path> dirs_;
  std::vector<size_t> last_changed_;
  ShaderCache cache_;
  uint64_t generation_ = 0;
  bool first_refresh_ = true;
};

// The built-in tables (generated by the build; each exists only in the backend library that uses it).
std::span<const BuiltinShader> builtin_shaders_spirv();
std::span<const BuiltinShader> builtin_shaders_dxil();

// The engine's own shader sources, if they can be found: IGNIS_SHADER_DIR, then shaders/ next to the executable (packages ship them),
// then the source tree the engine was built from. Empty if none exists.
std::filesystem::path engine_shader_dir();

}  // namespace ignis
