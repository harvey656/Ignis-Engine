// Material graphs on the Vulkan backend (material_graph_checks.h). Exit code 77 = SKIP (no Vulkan 1.3 device, or no DXC).
// Set IGNIS_DUMP_DIR to write the last frame as a PNG.
#include <cstdio>
#include <cstdlib>

#include "material_graph_checks.h"
#include "png_write.h"
#include "render/vulkan/vk_scene_renderer.h"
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
  int shot = 0;
  auto render = [&] {
    for (int i = 0; i < 3; ++i) {
      CHECK(be->acquire());
      if (i == 2) be->request_readback();
      renderer.render(*be, world, scene.camera);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    CHECK(be->read_back(px, w, h) && w == 320 && h == 180);
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/vulkan_material_graph_" + std::to_string(shot++) + ".png", px.data(), w, h);
    return px;
  };
  GraphRendererInfo info{[&] { return renderer.material_graph_pipelines(); }, [&] { return renderer.material_graph_builds(); },
                         [&] { return renderer.material_graph_log(); }};
  const int rc = check_material_graphs(scene.assets, render, info);
  CHECK(be->validation_messages() == 0 || !be->validation_active());
  if (rc == 0) std::puts("vulkan material graph ok");
  return rc;
}
