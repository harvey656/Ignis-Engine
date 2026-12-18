// Renders the demo scene headless through VkSceneRenderer and checks geometry, depth, texturing, blending and culling.
// Exit code 77 = SKIP (no Vulkan 1.3 device). Set IGNIS_DUMP_DIR to also write the frame as a PNG.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "check.h"
#include "demo_scene.h"
#include "png_write.h"
#include "lighting_checks.h"
#include "gi_checks.h"
#include "scene_checks.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/gltf.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#include "scene/scene.h"
#include "scene/transform.h"
#endif
#include "render/vulkan/vk_scene_renderer.h"
using namespace ignis;

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 480;
  desc.height = 270;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no descriptor indexing\n"); return 77; }
  std::printf("device: %s, validation layer: %s\n", be->device_name(), be->validation_active() ? "active" : "NOT active");

  World world;
  DemoScene scene = make_demo_scene(world);
  propagate_transforms(world);
  VkSceneRenderer renderer(*be, scene.assets);

  SceneRenderStats stats;
  for (int i = 0; i < 4; ++i) {  // several frames: frame-in-flight cycling, realize caching, depth image reuse
    CHECK(be->acquire());
    if (i == 3) be->request_readback();
    stats = renderer.render(*be, world, scene.camera);
  }
  std::vector<uint8_t> px;
  uint32_t w = 0, h = 0;
  CHECK(be->read_back(px, w, h));
  CHECK(w == 480 && h == 270);
  if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/vulkan_scene.png", px.data(), w, h);

  check_demo_scene_render(px, w, h, world, scene, stats);

#ifdef IGNIS_WITH_ASSETS
  {  // the whole pipeline: .gltf file -> SceneAssets + entities -> propagate -> render, through the glTF's own camera
    gltf::Asset asset = gltf::load_file(IGNIS_SAMPLE_ASSETS "/checker_cubes.gltf");
    SceneAssets assets;
    CHECK(append_gltf(assets, asset).mesh_base == 0);
    World gw;
    std::vector<Entity> nodes = instantiate(gw, asset);
    CHECK(nodes.size() == 3 && nodes[2].valid() && gw.has<Camera>(nodes[2]));
    propagate_transforms(gw);
    VkSceneRenderer gr(*be, assets);
    SceneRenderStats gs;
    for (int i = 0; i < 3; ++i) {
      CHECK(be->acquire());
      if (i == 2) be->request_readback();
      gs = gr.render(*be, gw, nodes[2]);
    }
    CHECK(be->read_back(px, w, h));
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/vulkan_gltf.png", px.data(), w, h);
    check_checker_cubes_render(px, w, h, gs);
  }
  {  // morph targets: the GPU compute blend renders the same picture as the CPU blend
    gltf::Asset asset = gltf::load_file(IGNIS_SAMPLE_ASSETS "/morph_sheet.gltf");
    auto render_morph = [&](bool gpu, std::vector<uint8_t>& out) {
      SceneAssets assets;
      GltfAppend ap = append_gltf(assets, asset, nullptr);
      World mw;
      SceneSchema schema;
      register_core_components(mw, schema);
      InstantiateOptions io;
      io.assets = &assets;
      io.mesh_base = ap.mesh_base;
      instantiate(mw, asset, -1, io);
      Transform ct;
      ct.position[1] = 1.f; ct.position[2] = 4.f;
      Entity cam = mw.create(ct, Camera{});
      Transform lt;
      mw.create(lt, Light{});
      propagate_transforms(mw);
      VkSceneRenderer r(*be, assets);
      const uint32_t targets = gpu ? r.gpu_morph_targets() : 0;
      if (gpu) CHECK(targets == kMaxMorphTargets);  // (the HLSL must have compiled)
      CHECK(update_morphs(mw, assets, targets) >= 1);
      r.sync();
      uint32_t mw_w = 0, mw_h = 0;
      for (int i = 0; i < 4; ++i) {
        CHECK(be->acquire());
        if (i == 3) be->request_readback();
        r.render(*be, mw, cam);
      }
      CHECK(be->read_back(out, mw_w, mw_h));
    };
    std::vector<uint8_t> cpu_px, gpu_px;
    render_morph(false, cpu_px);
    render_morph(true, gpu_px);
    CHECK(cpu_px.size() == gpu_px.size() && !cpu_px.empty());
    size_t differing = 0, lit = 0;
    for (size_t i = 0; i + 3 < cpu_px.size() && i + 3 < gpu_px.size(); i += 4) {
      int d = 0;
      for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(int(cpu_px[i + size_t(c)]) - int(gpu_px[i + size_t(c)])));
      if (d > 6) ++differing;
      if (std::abs(int(cpu_px[i]) - int(cpu_px[0])) + std::abs(int(cpu_px[i + 1]) - int(cpu_px[1])) + std::abs(int(cpu_px[i + 2]) - int(cpu_px[2])) > 30) ++lit;
    }
    std::printf("morph gpu vs cpu: %zu differing pixels, %zu non-background\n", differing, lit);
    CHECK(lit > 200 && differing <= 20);
  }
#endif
  check_lighting<VulkanBackend, VkSceneRenderer>(*be, "vulkan_");
  check_gi<VulkanBackend, VkSceneRenderer>(*be, "vulkan_");
  CHECK(be->validation_messages() == 0);
  std::puts("vulkan_scene OK");
}
