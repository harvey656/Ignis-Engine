// Texture streaming on Vulkan: textures streamed in from a Source render exactly like a texture that holds the same mips (see stream_checks.h). Exit code 77 = SKIP.
#include <cstdio>
#include <memory>
#include <unordered_map>

#include "render/vulkan/vk_scene_renderer.h"
#include "stream_checks.h"

int main() {
  VulkanBackendDesc desc;
  desc.validation = true;
  desc.width = 320;
  desc.height = 240;
  std::string err;
  auto be = VulkanBackend::create(desc, &err);
  if (!be) { std::printf("SKIP: %s\n", err.c_str()); return 77; }
  if (!be->bindless_supported()) { std::printf("SKIP: no descriptor indexing\n"); return 77; }
  std::printf("device: %s\n", be->device_name());
  // one renderer per asset set, kept across frames: the streamed texture must be picked up through its revision
  std::unordered_map<SceneAssets*, std::unique_ptr<VkSceneRenderer>> renderers;
  scene_gone_hook() = [&] { renderers.clear(); };
  RenderFn fn = [&](World& w, SceneAssets& a, Entity cam, std::vector<uint8_t>* img) {
    auto& rp = renderers[&a];
    if (!rp) rp = std::make_unique<VkSceneRenderer>(*be, a);
    VkSceneRenderer& renderer = *rp;
    SceneRenderOptions opt;
    opt.shadows = false;
    renderer.sync();  // follows TextureData::revision
    CHECK(be->acquire());
    be->request_readback();
    renderer.render(*be, w, cam, opt);
    uint32_t ww = 0, hh = 0;
    CHECK(be->read_back(*img, ww, hh) && ww == 320 && hh == 240);
  };
  check_streamed_render(fn);
  renderers.clear();   // (the next scene may reuse an address)
  check_streamed_mesh_render(fn);
  renderers.clear();
  check_streamed_cluster_render(fn);
  renderers.clear();
  std::puts("vulkan stream ok");
  return 0;
}
