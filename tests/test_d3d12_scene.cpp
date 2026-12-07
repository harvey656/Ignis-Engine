// D3D12 twin of test_vulkan_scene: renders the demo scene headless and holds it to the same pixel expectations.
// Exit code 77 = SKIP (no D3D12 device / no resource binding tier 3). Set IGNIS_DUMP_DIR to also write a PNG.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "check.h"
#include "demo_scene.h"
#include "png_write.h"
#include "render/d3d12/d3d12_scene_renderer.h"
#include "lighting_checks.h"
#include "scene_checks.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/gltf.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#endif
using namespace ignis;

int main() {
  D3D12BackendDesc desc;
  desc.validation = true;
  desc.width = 480;
  desc.height = 270;
  desc.prefer_warp = std::getenv("IGNIS_D3D12_WARP") != nullptr;
  std::string err;
  auto be = D3D12Backend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no resource binding tier 3\n"); return 77; }
  std::printf("adapter: %s, debug layer: %s\n", be->adapter_name(), be->validation_active() ? "active" : "NOT active");

  World world;
  DemoScene scene = make_demo_scene(world);
  propagate_transforms(world);
  SceneRenderStats stats;
  std::vector<uint8_t> px;
  uint32_t w = 0, h = 0;
  {
    D3D12SceneRenderer renderer(*be, scene.assets);
    for (int i = 0; i < 4; ++i) {
      CHECK(be->acquire());
      if (i == 3) be->request_readback();
      stats = renderer.render(*be, world, scene.camera);
    }
    CHECK(be->read_back(px, w, h));
  }
  CHECK(w == 480 && h == 270);
  if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/d3d12_scene.png", px.data(), w, h);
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
    SceneRenderStats gs;
    {
      D3D12SceneRenderer gr(*be, assets);
      for (int i = 0; i < 3; ++i) {
        CHECK(be->acquire());
        if (i == 2) be->request_readback();
        gs = gr.render(*be, gw, nodes[2]);
      }
      CHECK(be->read_back(px, w, h));
    }
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/d3d12_gltf.png", px.data(), w, h);
    check_checker_cubes_render(px, w, h, gs);
  }
#endif
  check_lighting<D3D12Backend, D3D12SceneRenderer>(*be, "d3d12_");
  CHECK(be->validation_messages() == 0);
  std::puts("d3d12_scene OK");
}
