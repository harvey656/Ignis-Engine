// GPU particle simulation on the D3D12 backend, checked against the CPU reference (see gpu_particle_checks.h): the HLSL twin of the Vulkan test.
// Exit code 77 = SKIP (no D3D12 device / no resource binding tier 3).
#include <cstdio>
#include <cstdlib>

#include "check.h"
#include "gpu_particle_checks.h"
#include "png_write.h"
#include "render/d3d12/d3d12_scene_renderer.h"
using namespace ignis;

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep the log when the process dies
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

  ParticleTestScene scene;
  propagate_transforms(scene.world);
  D3D12SceneRenderer renderer(*be, scene.assets);
  if (!renderer.gpu_particles_supported()) { std::printf("FAIL: the particle simulation shader did not build\n"); return 1; }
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
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR"); dir && shots++ % 50 == 49) write_png_rgba(std::string(dir) + "/d3d12_gpu_particles_" + std::to_string(shots) + ".png", px.data(), w, hh);
    return px;
  };
  h.state = [&](uint64_t key, uint32_t emitter, std::vector<float>* words) { return renderer.particle_state(key, emitter, words); };
  check_gpu_particles(scene, h);
  std::puts("d3d12 gpu particles ok");
  return 0;
}
