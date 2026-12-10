// GPU-driven cluster rendering on Vulkan: the compute selection must pick the same cut as the CPU reference (cluster::select_clusters), nearby it must draw
// exactly what the plain path draws, far away it must draw fewer triangles, and clusters outside the frustum are culled (see cluster_checks.h). Exit code 77 = SKIP.
#include <cstdio>

#include "cluster_checks.h"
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
  if (!be->context().indirect_count_supported) { std::printf("SKIP: no drawIndirectCount\n"); return 77; }
  std::printf("device: %s\n", be->device_name());

  ClusterTestScene scene;
  VkSceneRenderer renderer(*be, scene.assets);
  CHECK(renderer.gpu_clusters());
  renderer.set_cluster_readback(true);
  bool gpu_hiz = false, two_phase = false, shadows = false;
  ClusterHarness h;
  h.gpu_hiz = [&](bool on) { gpu_hiz = on; };
  h.shadows = [&](bool on) { shadows = on; };
  h.hiz_two_phase = [&](bool on) { two_phase = on; };
  h.late = [&] { return renderer.cluster_late(); };
  h.frame = [&](float z, float x, bool clusters, float px, std::vector<uint8_t>* img, OcclusionCuller* occ) {
    Transform* t = scene.world.get<Transform>(scene.camera);
    t->position[0] = x; t->position[2] = z;
    propagate_transforms(scene.world);
    SceneRenderOptions opt;
    opt.clusters = clusters;
    opt.cluster_pixels = px;
    opt.shadows = shadows;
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
  std::puts("vulkan clusters ok");
  return 0;
}
