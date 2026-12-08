// D3D12 twin of test_vulkan_particles: the same pixel expectations (particle_checks.h) on the HLSL particle path.
// Exit code 77 = SKIP (no D3D12 device / no resource binding tier 3).
#include <cstdio>
#include <cstdlib>

#include "check.h"
#include "particle_checks.h"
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
  std::puts("creating renderer");
  D3D12SceneRenderer renderer(*be, scene.assets);
  std::puts("renderer ready");
  int shots = 0;
  ParticleRenderFn r;
  r.fn = [&](const ParticleFrame* pf, SceneRenderStats* stats) {
    SceneRenderOptions opt;
    opt.particles = pf;
    std::printf("render %d: %zu instances, %zu batches\n", shots, pf ? pf->instances.size() : size_t(0), pf ? pf->batches.size() : size_t(0));
    for (int i = 0; i < 3; ++i) {
      CHECK(be->acquire());
      if (i == 2) be->request_readback();
      *stats = renderer.render(*be, scene.world, scene.camera, opt);
    }
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    CHECK(be->read_back(px, w, h) && w == 480 && h == 270);
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/d3d12_particles_" + std::to_string(shots++) + ".png", px.data(), w, h);
    return px;
  };
  check_particle_render(scene, r, 480, 270);
  std::puts("d3d12 particles ok");
  return 0;
}
