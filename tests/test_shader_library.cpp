// ShaderLibrary / ShaderCache (render/shader_library.h): built-in lookup, variants, project overrides, failed compiles keeping the last
// good code, include-change detection, reverting, and the disk cache. The compile checks need DXC; they are skipped without it unless
// IGNIS_REQUIRE_DXC is set.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "check.h"
#include "render/shader_library.h"

using namespace ignis;
namespace fs = std::filesystem;

static const uint32_t kDummyA[2] = {0x07230203u, 1}, kDummyB[2] = {0x07230203u, 2}, kDummyC[2] = {0x07230203u, 3};
static const BuiltinShader kBuiltins[] = {
    {"t.frag", "t.frag", "", kDummyA, sizeof kDummyA},
    {"t_v.frag", "t.frag", "VARIANT", kDummyB, sizeof kDummyB},
    {"o.frag", "o.frag", "", kDummyC, sizeof kDummyC},
};

static void put(const fs::path& p, const std::string& text) {
  std::ofstream(p, std::ios::binary) << text;
  // make sure the change stamp moves even on a coarse-mtime file system
  static int bump = 0;
  fs::last_write_time(p, fs::file_time_type::clock::now() + std::chrono::seconds(++bump));
}
// the library keeps canonical folders (on Windows that also expands 8.3 short names in the temp path)
static std::string canon(const fs::path& p) { return fs::weakly_canonical(p).string(); }
static bool same(ShaderCode c, const void* p, size_t n) { return c.size == n && std::memcmp(c.data, p, n) == 0; }

int main() {
  {  // built-ins only
    ShaderLibrary lib(ShaderTarget::Spirv, kBuiltins);
    CHECK(lib.has("t_v.frag") && !lib.has("nope.frag") && lib.names().size() == 3);
    CHECK(same(lib.get("t_v.frag"), kDummyB, sizeof kDummyB) && lib.origin("t.frag") == "built-in");
    bool threw = false;
    try { lib.get("nope.frag"); } catch (const std::out_of_range&) { threw = true; }
    CHECK(threw);
    CHECK(!lib.refresh().changed() && lib.generation() == 0);
    const ShaderDesc d = engine_shader_desc(ShaderTarget::Dxil, "mesh_skin.vert", "SKINNED");
    CHECK(d.stage == ShaderStage::Vertex && d.shader_model == "6_0" && d.defines.size() == 1);
  }

  ShaderCompiler& sc = ShaderCompiler::get();
  if (!sc.available()) {
    std::printf("DXC not available: %s\n", sc.error().c_str());
    if (std::getenv("IGNIS_REQUIRE_DXC")) return 1;
    std::printf("skipped compile checks\n");
    return 0;
  }

  const fs::path root = fs::temp_directory_path() / "ignis_test_shader_library";
  fs::remove_all(root);
  const fs::path proj = root / "project", eng = root / "engine", cache = root / "cache";
  fs::create_directories(proj);
  fs::create_directories(eng);
  const std::string red = "float4 main() : SV_Target {\n#ifdef VARIANT\n return float4(0,0,1,1);\n#endif\n return float4(1,0,0,1); }\n";
  put(eng / "t.frag.hlsl", red);

  ShaderLibrary lib(ShaderTarget::Spirv, kBuiltins);
  lib.set_source_dirs({proj, eng});
  lib.set_cache_dir(cache);
  {  // first refresh: the engine's own sources are taken to match the built-ins
    const auto r = lib.refresh();
    CHECK(!r.changed() && r.failed == 0 && lib.generation() == 0 && lib.origin("t.frag") == "built-in");
  }
  {  // a project override compiles both variants
    put(proj / "t.frag.hlsl", "#include \"tint.hlsli\"\nfloat4 main() : SV_Target {\n#ifdef VARIANT\n return TINT.yxzw;\n#endif\n return TINT; }\n");
    put(proj / "tint.hlsli", "#define TINT float4(0,1,0,1)\n");
    const auto r = lib.refresh();
    std::printf("%s", r.log.c_str());
    CHECK(r.compiled == 2 && r.failed == 0 && lib.generation() == 1);
    CHECK(lib.origin("t.frag") == canon(proj / "t.frag.hlsl") && lib.origin("o.frag") == "built-in");
    CHECK(!same(lib.get("t.frag"), kDummyA, sizeof kDummyA) && lib.get("t.frag").size % 4 == 0);
    CHECK(lib.get("t.frag").size != lib.get("t_v.frag").size ||
          std::memcmp(lib.get("t.frag").data, lib.get("t_v.frag").data, lib.get("t.frag").size) != 0);
    CHECK(!lib.refresh().changed() && lib.generation() == 1);   // nothing changed: no work
  }
  {  // an include change is noticed
    put(proj / "tint.hlsli", "#define TINT float4(1,1,0,1) // yellow\n");
    const auto r = lib.refresh();
    CHECK(r.compiled == 2 && lib.generation() == 2);
  }
  {  // a broken edit keeps the last good code and reports errors
    const ShaderCode before = lib.get("t.frag");
    const std::vector<uint8_t> keep(static_cast<const uint8_t*>(before.data), static_cast<const uint8_t*>(before.data) + before.size);
    put(proj / "t.frag.hlsl", "float4 main() : SV_Target { return undefined_thing; }\n");
    const auto r = lib.refresh();
    CHECK(r.failed == 2 && !r.changed() && r.log.find("undefined_thing") != std::string::npos && lib.generation() == 2);
    CHECK(same(lib.get("t.frag"), keep.data(), keep.size()));
    CHECK(lib.refresh().failed == 0);   // not retried until it changes again
  }
  {  // revert_last undoes the last change
    put(proj / "t.frag.hlsl", "#include \"tint.hlsli\"\nfloat4 main() : SV_Target { return TINT * 0.5; }\n");
    CHECK(lib.refresh().compiled == 2);
    lib.revert_last();
    CHECK(lib.generation() == 4);
    CHECK(!same(lib.get("t.frag"), kDummyA, sizeof kDummyA) && lib.origin("t.frag") == canon(proj / "t.frag.hlsl"));
    CHECK(!lib.refresh().changed());   // the reverted source is not retried until it changes
  }
  {  // a shader with no source at all goes back to its built-in when its override is deleted
    put(proj / "o.frag.hlsl", "float4 main() : SV_Target { return 1; }\n");
    CHECK(lib.refresh().compiled == 1 && lib.origin("o.frag") != "built-in");
    fs::remove(proj / "o.frag.hlsl");
    const auto r = lib.refresh();
    CHECK(r.reverted == 1 && same(lib.get("o.frag"), kDummyC, sizeof kDummyC) && lib.origin("o.frag") == "built-in");
  }
  {  // deleting the t.frag override falls back to the engine's source, which is then compiled
    fs::remove(proj / "t.frag.hlsl");
    const auto r = lib.refresh();
    CHECK(r.compiled == 2 && lib.origin("t.frag") == canon(eng / "t.frag.hlsl"));
  }
  {  // the disk cache: a second library compiling the same sources hits it
    put(proj / "t.frag.hlsl", "#include \"tint.hlsli\"\nfloat4 main() : SV_Target {\n#ifdef VARIANT\n return TINT.yxzw;\n#endif\n return TINT; }\n");
    put(proj / "tint.hlsli", "#define TINT float4(1,1,0,1) // yellow\n");   // as `lib` last compiled this source
    ShaderLibrary a(ShaderTarget::Spirv, kBuiltins);
    a.set_source_dirs({proj, eng});
    a.set_cache_dir(cache);
    CHECK(a.refresh().compiled == 2 && a.cache().hits() == 2 && a.cache().misses() == 0);   // compiled earlier by `lib`
    const std::vector<uint8_t> yellow(static_cast<const uint8_t*>(a.get("t.frag").data),
                                      static_cast<const uint8_t*>(a.get("t.frag").data) + a.get("t.frag").size);
    // a changed include must not be served from the cache
    put(proj / "tint.hlsli", "#define TINT float4(0,1,1,1) // cyan\n");
    ShaderLibrary b(ShaderTarget::Spirv, kBuiltins);
    b.set_source_dirs({proj, eng});
    b.set_cache_dir(cache);
    CHECK(b.refresh().compiled == 2 && b.cache().misses() == 2);
    CHECK(!same(b.get("t.frag"), yellow.data(), yellow.size()));
    // force compiles engine sources on the first refresh too
    ShaderLibrary f(ShaderTarget::Dxil, kBuiltins);
    f.set_source_dirs({eng});
    CHECK(f.refresh(true).compiled == 2 && f.origin("t_v.frag") == canon(eng / "t.frag.hlsl"));
  }
  fs::remove_all(root);
  std::puts("shader library ok");
  return 0;
}
