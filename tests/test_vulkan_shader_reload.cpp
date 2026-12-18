// Hot shader reload on the Vulkan backend (shader_reload_checks.h). Exit code 77 = SKIP (no Vulkan 1.3 device, or no DXC).
#include <cstdio>

#include "demo_scene.h"
#include "render/vulkan/vk_scene_renderer.h"
#include "shader_reload_checks.h"
using namespace ignis;

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 320;
  desc.height = 180;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no descriptor indexing\n"); return 77; }

  World world;
  DemoScene scene = make_demo_scene(world);
  propagate_transforms(world);
  VkSceneRenderer renderer(*be, scene.assets);
  auto render = [&] {
    for (int i = 0; i < 3; ++i) {
      CHECK(be->acquire());
      if (i == 2) be->request_readback();
      renderer.render(*be, world, scene.camera);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    CHECK(be->read_back(px, w, h) && w == 320 && h == 180);
    return px;
  };
  const int rc = check_shader_hot_reload(be->shaders(), render, [&] { return refresh_and_reload(be->shaders(), false, &renderer); });
  if (rc == 0) std::puts("vulkan shader reload ok");
  return rc;
}
