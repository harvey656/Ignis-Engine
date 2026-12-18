// HLSL -> SPIR-V / DXIL through DXC (render/shader_compiler.h). Skips the compile checks when DXC is not installed, unless
// IGNIS_REQUIRE_DXC is set (CI sets it where it ships DXC).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "check.h"
#include "render/shader_compiler.h"

using namespace ignis;
namespace fs = std::filesystem;

static uint32_t word(const std::vector<uint8_t>& b, size_t i) {
  uint32_t w = 0;
  std::memcpy(&w, b.data() + i * 4, 4);
  return w;
}
static bool has(const std::vector<std::string>& v, const char* s) {
  for (const std::string& x : v)
    if (x == s) return true;
  return false;
}

int main() {
  // arguments are built without DXC
  {
    ShaderDesc d;
    d.entry = "vs_main";
    d.stage = ShaderStage::Vertex;
    d.target = ShaderTarget::Spirv;
    d.defines = {{"SKINNED", ""}, {"N", "4"}};
    d.include_dirs = {"inc"};
    const auto a = dxc_arguments(d);
    CHECK(has(a, "vs_main") && has(a, "vs_6_0") && has(a, "-spirv") && has(a, "SKINNED") && has(a, "N=4") && has(a, "inc"));
    CHECK(has(a, "IGNIS_SPIRV=1") && !has(a, "-Qstrip_reflect"));
    d.target = ShaderTarget::Dxil;
    d.stage = ShaderStage::Compute;
    d.shader_model = "6_6";
    const auto b = dxc_arguments(d);
    CHECK(has(b, "cs_6_6") && !has(b, "-spirv") && has(b, "IGNIS_DXIL=1"));
    CHECK(shader_profile(ShaderStage::Pixel, "6_2") == "ps_6_2");
  }

  ShaderCompiler& sc = ShaderCompiler::get();
  if (!sc.available()) {
    std::printf("DXC not available: %s\n", sc.error().c_str());
    if (std::getenv("IGNIS_REQUIRE_DXC")) return 1;
    std::printf("skipped compile checks\n");
    return 0;
  }
  std::printf("DXC: %s\n", sc.library().c_str());

  const fs::path dir = fs::temp_directory_path() / "ignis_test_shader_compiler";
  fs::create_directories(dir / "inc");
  std::ofstream(dir / "inc" / "common.hlsli") << "float4 tint(float4 c) { return c * TINT; }\n";
  const std::string src = R"(
#include "common.hlsli"
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut vs_main(uint id : SV_VertexID) {
  VSOut o;
  o.uv = float2((id << 1) & 2, id & 2);
  o.pos = float4(o.uv * 2 - 1, 0, 1);
  return o;
}
Texture2D<float4> tex : register(t0);
SamplerState samp : register(s0);
float4 ps_main(VSOut i) : SV_Target { return tint(tex.Sample(samp, i.uv)); }
RWByteAddressBuffer buf : register(u0);
[numthreads(64, 1, 1)] void cs_main(uint3 t : SV_DispatchThreadID) { buf.Store(t.x * 4, t.x * 2); }
)";
  const fs::path file = dir / "test.hlsl";
  std::ofstream(file) << src;

  struct Case { const char* entry; ShaderStage stage; };
  for (const Case c : {Case{"vs_main", ShaderStage::Vertex}, Case{"ps_main", ShaderStage::Pixel}, Case{"cs_main", ShaderStage::Compute}}) {
    for (const ShaderTarget t : {ShaderTarget::Spirv, ShaderTarget::Dxil}) {
      ShaderDesc d;
      d.source = src;
      d.path = file.string();
      d.entry = c.entry;
      d.stage = c.stage;
      d.target = t;
      d.defines = {{"TINT", "0.5"}};
      d.include_dirs = {(dir / "inc").string()};
      const ShaderResult r = sc.compile(d);
      if (!r.ok) std::printf("%s %s: %s\n", c.entry, t == ShaderTarget::Spirv ? "spirv" : "dxil", r.log.c_str());
      CHECK(r.ok);
      CHECK(r.code.size() >= 20 && r.code.size() % 4 == 0);
      if (t == ShaderTarget::Spirv) CHECK(word(r.code, 0) == 0x07230203u);
      else CHECK(std::memcmp(r.code.data(), "DXBC", 4) == 0);   // DXIL comes in a DXBC container
      if (c.stage == ShaderStage::Pixel) {
        bool found = false;
        for (const std::string& inc : r.includes) found = found || inc.find("common.hlsli") != std::string::npos;
        CHECK(found);
      }
    }
  }

  // errors come back with the file name and line
  {
    ShaderDesc d;
    d.source = "float4 main() : SV_Target { return undefined_thing; }\n";
    d.path = (dir / "broken.hlsl").string();
    d.stage = ShaderStage::Pixel;
    const ShaderResult r = sc.compile(d);
    CHECK(!r.ok && r.code.empty());
    CHECK(r.log.find("undefined_thing") != std::string::npos);
    CHECK(r.log.find("broken.hlsl:1") != std::string::npos);
  }
  // a missing include fails cleanly
  {
    ShaderDesc d;
    d.source = "#include \"nope.hlsli\"\nfloat4 main() : SV_Target { return 0; }\n";
    d.stage = ShaderStage::Pixel;
    const ShaderResult r = sc.compile(d);
    CHECK(!r.ok && r.log.find("nope.hlsli") != std::string::npos);
  }
  // debug builds work for both targets
  for (const ShaderTarget t : {ShaderTarget::Spirv, ShaderTarget::Dxil}) {
    ShaderDesc d;
    d.source = "float4 main() : SV_Target { return 1; }\n";
    d.stage = ShaderStage::Pixel;
    d.target = t;
    d.debug = true;
    const ShaderResult r = sc.compile(d);
    if (!r.ok) std::printf("debug: %s\n", r.log.c_str());
    CHECK(r.ok);
  }
  fs::remove_all(dir);
  std::printf("shader_compiler ok\n");
  return 0;
}
