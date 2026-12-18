// Material graphs through a real renderer (docs/MATERIALS.md), shared by the Vulkan and D3D12 tests, on the demo scene: a graph's
// colour parameter recolours the red box and nothing else; changing parameters (a colour, a texture) does not rebuild pipelines; a
// cut-out graph (Opacity from the uv) removes half of the blue box; a graph with errors draws as the plain material.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#include "check.h"
#include "demo_scene.h"
#include "render/material_graph.h"
#include "render/shader_compiler.h"

namespace ignis {

struct GraphRendererInfo {
  std::function<uint32_t()> pipelines, builds;
  std::function<std::string()> log;
};

inline int mg_param_slot(const matgraph::Compiled& c, const char* name) {
  for (const matgraph::Param& p : c.params)
    if (p.name == name) return int(p.slot);
  return -1;
}

// `render` draws the demo scene and returns RGBA8 pixels. Returns 0, or 77 to skip (no DXC).
inline int check_material_graphs(SceneAssets& assets, const std::function<std::vector<uint8_t>()>& render, const GraphRendererInfo& info) {
  using namespace matgraph;
  if (!ShaderCompiler::get().available()) {
    std::printf("DXC not available: %s\n", ShaderCompiler::get().error().c_str());
    return std::getenv("IGNIS_REQUIRE_DXC") ? 1 : 77;
  }
  auto px_at = [](const std::vector<uint8_t>& p, size_t i) { return &p[i * 4]; };
  const std::vector<uint8_t> ref = render();
  const size_t n = ref.size() / 4;
  std::vector<size_t> red, blue;   // the boxes' pixels in the plain render
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* c = px_at(ref, i);
    if (c[0] > c[1] + 60 && c[0] > c[2] + 60) red.push_back(i);
    if (c[2] > c[0] + 60 && c[2] > c[1] + 40) blue.push_back(i);
  }
  std::printf("plain: %zu red-box pixels, %zu blue-box pixels\n", red.size(), blue.size());
  CHECK(red.size() > 300 && blue.size() > 300);

  // graph 0: BaseColor = Tint * Pattern
  Graph g = default_graph();
  const uint32_t tint = g.add("VectorParameter"), tex = g.add("TextureSample"), mul = g.add("Multiply");
  g.prop(tint, "Name")->s = "Tint";
  g.prop(tint, "Value")->v = {0.1f, 0.9f, 0.1f, 1.f};
  g.prop(tex, "Name")->s = "Pattern";
  CHECK(g.connect(tint, 0, mul, 0) && g.connect(tex, 0, mul, 1) && g.connect(mul, 0, g.output_node(), 0));
  MaterialGraphAsset a0;
  a0.name = "tint";
  a0.compiled = compile(g);
  CHECK(a0.compiled.ok);
  assets.material_graphs.push_back(a0);
  assets.materials[1].graph = 0;
  const std::vector<uint8_t> green = render();
  std::printf("%s", info.log().c_str());
  CHECK(info.pipelines() == 1 && info.builds() == 1);
  size_t turned = 0, changed_elsewhere = 0;
  for (size_t i : red) { const uint8_t* c = px_at(green, i); turned += c[1] > c[0] + 40; }
  std::vector<bool> is_red(n, false);
  for (size_t i : red) is_red[i] = true;
  for (size_t i = 0; i < n; ++i)
    if (!is_red[i])
      for (int k = 0; k < 3; ++k) changed_elsewhere += std::abs(int(green[i * 4 + k]) - int(ref[i * 4 + k])) > 24;
  std::printf("tint graph: %zu of %zu red-box pixels green, %zu channels changed elsewhere\n", turned, red.size(), changed_elsewhere);
  CHECK(turned > red.size() * 8 / 10);
  CHECK(changed_elsewhere < red.size() / 4);   // only the box's edges (antialiasing) may move

  // parameters: a new tint and a texture, without rebuilding
  const int ts = mg_param_slot(assets.material_graphs[0].compiled, "Tint"), ps = mg_param_slot(assets.material_graphs[0].compiled, "Pattern");
  CHECK(ts >= 0 && ps >= 0);
  assets.materials[1].graph_params.assign(size_t(assets.material_graphs[0].compiled.param_vec4s) * 4, 0.f);
  float* tp = assets.materials[1].graph_params.data();
  tp[ts * 4 + 0] = 0.1f; tp[ts * 4 + 1] = 0.1f; tp[ts * 4 + 2] = 0.9f; tp[ts * 4 + 3] = 1.f;
  tp[ps * 4 + 0] = -1.f;   // no texture: white
  auto mean_blue = [&](const std::vector<uint8_t>& p) { double s = 0; for (size_t i : red) s += px_at(p, i)[2]; return s / double(red.size()); };
  const std::vector<uint8_t> blue_tint = render();
  tp = assets.materials[1].graph_params.data();
  tp[ps * 4 + 0] = 0.f;    // the floor's checker texture
  const std::vector<uint8_t> textured = render();
  CHECK(info.builds() == 1);
  size_t bluish = 0;
  for (size_t i : red) { const uint8_t* c = px_at(blue_tint, i); bluish += c[2] > c[0] + 40 && c[2] > c[1] + 40; }
  std::printf("parameters: %zu of %zu blue; mean blue %.1f white texture, %.1f checker\n", bluish, red.size(), mean_blue(blue_tint), mean_blue(textured));
  CHECK(bluish > red.size() * 8 / 10);
  CHECK(mean_blue(textured) < mean_blue(blue_tint) - 15.0);

  // graph 1: a cut-out: Opacity = step(0.5, uv.x) on the blue box (alpha mask)
  Graph cut = default_graph();
  const uint32_t uv = cut.add("TexCoord"), m = cut.add("Mask"), st = cut.add("Step");
  cut.prop(m, "Channels")->s = "x";
  CHECK(cut.connect(uv, 0, m, 0) && cut.connect(m, 0, st, 1) && cut.connect(st, 0, cut.output_node(), 1));
  MaterialGraphAsset a1;
  a1.name = "cutout";
  a1.compiled = compile(cut);
  CHECK(a1.compiled.ok && a1.compiled.usage.opacity);
  assets.material_graphs.push_back(a1);
  assets.materials[2].graph = 1;
  assets.materials[2].alpha = MaterialAlpha::Mask;
  const std::vector<uint8_t> holes = render();
  std::printf("%s", info.log().c_str());
  CHECK(info.pipelines() == 2 && info.builds() == 2);
  size_t still_blue = 0;
  for (size_t i : blue) { const uint8_t* c = px_at(holes, i); still_blue += c[2] > c[0] + 60 && c[2] > c[1] + 40; }
  std::printf("cut-out graph: %zu of %zu blue-box pixels left\n", still_blue, blue.size());
  CHECK(still_blue > blue.size() / 5 && still_blue < blue.size() * 4 / 5);

  // a graph with errors draws as the plain material
  Graph bad = default_graph();
  const uint32_t c2 = bad.add("Constant2");
  CHECK(bad.connect(c2, 0, bad.output_node(), 0));
  MaterialGraphAsset a2;
  a2.name = "broken";
  a2.compiled = compile(bad);
  CHECK(!a2.compiled.ok);
  assets.material_graphs.push_back(a2);
  assets.materials[1].graph = 2;
  assets.materials[2].graph = -1;
  assets.materials[2].alpha = MaterialAlpha::Opaque;
  const std::vector<uint8_t> back = render();
  size_t diff = 0;
  for (size_t i = 0; i < back.size(); ++i) diff += std::abs(int(back[i]) - int(ref[i])) > 3;
  std::printf("broken graph: %zu bytes differ from the plain render\n", diff);
  CHECK(diff < back.size() / 200);
  return 0;
}

}  // namespace ignis
