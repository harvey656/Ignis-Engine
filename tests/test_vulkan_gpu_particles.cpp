// GPU particle simulation on the Vulkan backend, checked against the CPU reference (see gpu_particle_checks.h).
// Exit code 77 = SKIP (no Vulkan 1.3 device).
#include <cstdio>
#include <cstdlib>

#include "check.h"
#include "gpu_particle_checks.h"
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
  renderer.set_particle_readback(true);
  GpuParticleHarness h;
  int shots = 0;
  h.render = [&](const ParticleFrame& pf) {
    SceneRenderOptions opt;
    opt.particles = &pf;
    CHECK(be->acquire());
    be->request_readback();
    renderer.render(*be, scene.world, scene.camera, opt);
    std::vector<uint8_t> px;
    uint32_t w = 0, hh = 0;
    CHECK(be->read_back(px, w, hh) && w == 480 && hh == 270);
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR"); dir && shots++ % 50 == 49) write_png_rgba(std::string(dir) + "/vulkan_gpu_particles_" + std::to_string(shots) + ".png", px.data(), w, hh);
    return px;
  };
  h.state = [&](uint64_t key, uint32_t emitter, std::vector<float>* words) { return renderer.particle_state(key, emitter, words); };
  check_gpu_particles(scene, h);
  std::puts("vulkan gpu particles ok");
  return 0;
}
