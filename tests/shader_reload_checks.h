// Hot shader reload through a real renderer, shared by the Vulkan and D3D12 tests: a project override of mesh.frag that paints magenta
// shows up after refresh_and_reload, a broken edit keeps the last good pipelines, and deleting the override brings the original back.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <vector>

#include "check.h"
#include "render/shader_reload.h"

namespace ignis {

inline uint32_t count_magenta(const std::vector<uint8_t>& px) {
  uint32_t n = 0;
  for (size_t i = 0; i + 3 < px.size(); i += 4)
    if (px[i] > 150 && px[i + 1] < 90 && px[i + 2] > 150) ++n;
  return n;
}

// `render` draws a frame and returns its RGBA8 pixels; `reload` runs refresh_and_reload with the app's renderers. Returns 77 to skip.
inline int check_shader_hot_reload(ShaderLibrary& lib, const std::function<std::vector<uint8_t>()>& render,
                                   const std::function<ShaderLibrary::Refresh()>& reload) {
  namespace fs = std::filesystem;
  if (!ShaderCompiler::get().available()) {
    std::printf("DXC not available: %s\n", ShaderCompiler::get().error().c_str());
    return std::getenv("IGNIS_REQUIRE_DXC") ? 1 : 77;
  }
  const fs::path eng = engine_shader_dir();
  if (eng.empty()) { std::printf("SKIP: engine shader sources not found\n"); return 77; }
  const fs::path proj = fs::temp_directory_path() / ("ignis_test_hot_reload_" + std::to_string(int(lib.target())));
  fs::remove_all(proj);
  fs::create_directories(proj / "shaders");
  CHECK(setup_shader_sources(lib, proj));
  CHECK(lib.source_dirs().size() == 2);

  const std::vector<uint8_t> before = render();
  CHECK(count_magenta(before) == 0);
  CHECK(!reload().changed());   // first refresh: engine sources match the built-ins

  std::stringstream ss;
  ss << std::ifstream(eng / "mesh.frag.hlsl").rdbuf();
  std::string src = ss.str();
  const std::string ret = "return float4(aerial(Lo + ambient + emissive, vWorld), base.a);";
  const size_t at = src.find(ret);
  CHECK(at != std::string::npos);
  src.replace(at, ret.size(), "return float4(1.0, 0.0, 1.0, base.a);");
  const fs::path ov = proj / "shaders" / "mesh.frag.hlsl";
  std::ofstream(ov, std::ios::binary) << src;
  auto r = reload();
  std::printf("%s%s\n", r.log.c_str(), refresh_summary(r).c_str());
  CHECK(r.compiled == 1 && r.failed == 0 && lib.origin("mesh.frag") == fs::weakly_canonical(ov).string());
  const std::vector<uint8_t> magenta = render();
  const uint32_t m = count_magenta(magenta);
  std::printf("magenta pixels after reload: %u\n", m);
  CHECK(m > magenta.size() / 4 / 10);   // the boxes and floor

  std::ofstream(ov, std::ios::binary) << src << "\nthis does not compile\n";
  fs::last_write_time(ov, fs::file_time_type::clock::now() + std::chrono::seconds(5));
  r = reload();
  CHECK(r.failed == 1 && !r.changed());
  CHECK(count_magenta(render()) == m);   // still the last good shader

  fs::remove(ov);
  r = reload();   // back to the engine's source (compiled, same code as built in)
  CHECK(r.failed == 0 && lib.origin("mesh.frag") != fs::weakly_canonical(ov).string());
  const std::vector<uint8_t> after = render();
  CHECK(count_magenta(after) == 0);
  size_t diff = 0;
  for (size_t i = 0; i < after.size(); ++i) diff += std::abs(int(after[i]) - int(before[i])) > 3;
  std::printf("pixels differing from the first frame: %zu\n", diff);
  CHECK(diff < after.size() / 200);
  fs::remove_all(proj);
  return 0;
}

}  // namespace ignis
