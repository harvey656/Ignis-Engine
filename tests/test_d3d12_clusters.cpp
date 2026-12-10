// GPU-driven cluster rendering on D3D12 (compute selection + ExecuteIndirect): the HLSL twin of the Vulkan test, same checks (see cluster_checks.h).
// Exit code 77 = SKIP (no D3D12 device / no resource binding tier 3).
#include <cstdio>
#include <cstdlib>

#include "cluster_checks.h"
#include "render/d3d12/d3d12_scene_renderer.h"
using namespace ignis;

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // keep the log when the process dies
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

  ClusterTestScene scene;
  D3D12SceneRenderer renderer(*be, scene.assets);
  if (!renderer.gpu_clusters()) { std::printf("FAIL: the cluster culling shader or command signature did not build\n"); return 1; }
  renderer.set_cluster_readback(true);
  bool gpu_hiz = false, two_phase = false;
  ClusterHarness h;
  h.gpu_hiz = [&](bool on) { gpu_hiz = on; };
  h.hiz_two_phase = [&](bool on) { two_phase = on; };
  h.late = [&] { return renderer.cluster_late(); };
  h.frame = [&](float z, float x, bool clusters, float px, std::vector<uint8_t>* img, OcclusionCuller* occ) {
    Transform* t = scene.world.get<Transform>(scene.camera);
    t->position[0] = x; t->position[2] = z;
    propagate_transforms(scene.world);
    SceneRenderOptions opt;
    opt.clusters = clusters;
    opt.cluster_pixels = px;
    opt.shadows = false;
    opt.occlusion = occ;
    opt.gpu_hiz = gpu_hiz;
    opt.hiz_two_phase = two_phase;
    CHECK(be->acquire());
    be->request_readback();
    SceneRenderStats st = renderer.render(*be, scene.world, scene.camera, opt);
    uint32_t w = 0, hh = 0;
    CHECK(be->read_back(*img, w, hh) && w == 320 && hh == 240);
    return st;
  };
  h.selected = [&] { return renderer.cluster_selected(); };
  check_gpu_clusters(scene, h);
  std::puts("d3d12 clusters ok");
  return 0;
}
