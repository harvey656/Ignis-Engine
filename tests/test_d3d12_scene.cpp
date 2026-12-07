// D3D12 twin of test_vulkan_scene: renders the demo scene headless and holds it to the same pixel expectations.
// Exit code 77 = SKIP (no D3D12 device / no resource binding tier 3). Set IGNIS_DUMP_DIR to also write a PNG.
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "check.h"
#include "demo_scene.h"
#include "png_write.h"
#include "render/d3d12/d3d12_scene_renderer.h"
#include "scene_checks.h"
using namespace ignis;

int main() {
  D3D12BackendDesc desc;
  desc.validation = true;
  desc.width = 320;
  desc.height = 240;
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
  CHECK(w == 320 && h == 240);
  if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/d3d12_scene.png", px.data(), w, h);
  check_demo_scene_render(px, w, h, world, scene, stats);
  CHECK(be->validation_messages() == 0);
  std::puts("d3d12_scene OK");
}
