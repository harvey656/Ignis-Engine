#pragma once
// Glue between a backend's ShaderLibrary and its renderers (docs/SHADERS.md, "Hot reload and project shaders").
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "render/shader_library.h"

namespace ignis {

// Points a library at its source folders: `extra` (a --shaders folder) first, then <project>/shaders, then the engine's own sources.
// Compiled code is cached in <project>/.cache/shaders, or under the system temp folder without a project. Returns false (and leaves the
// library on built-ins only) when no folder exists.
inline bool setup_shader_sources(ShaderLibrary& lib, const std::filesystem::path& project_dir, const std::filesystem::path& extra = {}) {
  namespace fs = std::filesystem;
  std::error_code ec;
  std::vector<fs::path> dirs;
  auto add = [&](const fs::path& d) {
    if (d.empty() || !fs::is_directory(d, ec)) return;
    const fs::path c = fs::weakly_canonical(d, ec);
    for (const fs::path& x : dirs)
      if (x == c) return;
    dirs.push_back(c);
  };
  add(extra);
  if (!project_dir.empty()) add(project_dir / "shaders");
  add(engine_shader_dir());
  if (dirs.empty()) return false;
  lib.set_source_dirs(dirs);
  lib.set_cache_dir(!project_dir.empty() ? project_dir / ".cache" / "shaders" : fs::temp_directory_path(ec) / "ignis_shader_cache");
  return true;
}

// Recompiles changed shaders and has every renderer rebuild its pipelines. If a renderer cannot build them from the new code (a shader that
// compiles but does not fit the pipeline), the change is undone and the renderers rebuild from the previous code; the reason goes to the
// log. Renderers are pointers so absent ones (nullptr) are skipped.
template <class... Renderers>
ShaderLibrary::Refresh refresh_and_reload(ShaderLibrary& lib, bool force, Renderers*... renderers) {
  ShaderLibrary::Refresh r = lib.refresh(force);
  if (!r.changed()) return r;
  auto reload = [&] { ((renderers ? renderers->reload_shaders() : void()), ...); };
  try {
    reload();
  } catch (const std::exception& e) {
    r.log += std::string("pipeline rebuild failed, keeping the previous shaders: ") + e.what() + "\n";
    r.failed += r.compiled;
    r.compiled = 0;
    r.reverted = 0;
    lib.revert_last();
    reload();
  }
  return r;
}

// One line for a console: "shaders: 2 compiled, 1 failed" (empty when nothing happened).
inline std::string refresh_summary(const ShaderLibrary::Refresh& r) {
  if (!r.changed() && r.failed == 0) return {};
  std::string s = "shaders:";
  auto part = [&](uint32_t n, const char* what) {
    if (!n) return;
    if (s.back() != ':') s += ",";
    s += " " + std::to_string(n) + " " + what;
  };
  part(r.compiled, "compiled");
  part(r.reverted, "reverted to built-in");
  part(r.failed, "failed");
  return s;
}

}  // namespace ignis
