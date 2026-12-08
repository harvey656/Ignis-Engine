// Particle rendering on the Vulkan backend: billboards, stretched billboards, flipbooks, blend modes, soft particles, depth testing (see particle_checks.h).
// Exit code 77 = SKIP (no Vulkan 1.3 device). Set IGNIS_DUMP_DIR to also write a PNG of the soft-particle case.
#include <cstdio>
#include <cstdlib>

#include "check.h"
#include "particle_checks.h"
#include "png_write.h"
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

  ParticleTestScene scene;
  propagate_transforms(scene.world);
  VkSceneRenderer renderer(*be, scene.assets);
  renderer.sync();
  int shots = 0;
  ParticleRenderFn r;
  r.fn = [&](const ParticleFrame* pf, SceneRenderStats* stats) {
    SceneRenderOptions opt;
    opt.particles = pf;
    for (int i = 0; i < 2; ++i) {  // two frames: frame-in-flight cycling of the instance ring
      CHECK(be->acquire());
      if (i == 1) be->request_readback();
      *stats = renderer.render(*be, scene.world, scene.camera, opt);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    CHECK(be->read_back(px, w, h) && w == 480 && h == 270);
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/vulkan_particles_" + std::to_string(shots++) + ".png", px.data(), w, h);
    return px;
  };
  check_particle_render(scene, r, 480, 270);
  std::puts("vulkan particles ok");
  return 0;
}
