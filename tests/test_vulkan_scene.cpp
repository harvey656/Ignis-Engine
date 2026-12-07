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
#include "scene_checks.h"
#include "render/vulkan/vk_scene_renderer.h"
using namespace ignis;

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 320;
  desc.height = 240;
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
  CHECK(w == 320 && h == 240);
  if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/vulkan_scene.png", px.data(), w, h);

  check_demo_scene_render(px, w, h, world, scene, stats);

  CHECK(be->validation_messages() == 0);
  std::puts("vulkan_scene OK");
}
