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

  CHECK(stats.culled == 1 && stats.opaque == 3 && stats.blend == 1 && stats.draws == 4);

  // project a world point to a pixel with the same matrices the renderer used
  DrawList dl = build_draw_list(world, scene.assets, scene.camera, float(w) / float(h));
  auto pixel = [&](float x, float y, float z) {
    float v[4] = {x, y, z, 1}, c[4] = {0, 0, 0, 0};
    for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) c[r] += dl.view_proj.at(r, k) * v[k];
    const float nx = c[0] / c[3], ny = c[1] / c[3];
    return &px[(size_t(std::lround((1 - ny) * 0.5f * float(h - 1))) * w + size_t(std::lround((nx + 1) * 0.5f * float(w - 1)))) * 4];
  };
  const uint8_t* corner = &px[0];
  CHECK(corner[2] > corner[0] && corner[2] > 8);            // clear colour is bluish, and tonemapped to something nonzero

  const uint8_t* red = pixel(-1.5f, 1.0f, 0.f);              // top face of the red box
  CHECK(red[0] > 120 && red[0] > red[1] * 1.5f && red[0] > red[2] * 1.5f);
  const uint8_t* blue = pixel(1.5f, 1.0f, 0.f);              // top face of the rotated blue box
  CHECK(blue[2] > 120 && blue[2] > blue[0] * 1.5f && blue[2] > blue[1]);
  const uint8_t* glass = pixel(0.f, 1.0f, 2.f);              // top of the translucent box: green blended over the floor
  CHECK(glass[1] > glass[0] && glass[1] > glass[2]);

  // textured floor: both checker colours appear, and none of it is the clear colour
  int lo = 1000, hi = 0;
  for (int i = 0; i < 40; ++i) {
    const uint8_t* f = pixel(-1.25f + float(i) * 0.0625f, 0.f, 4.5f);
    const int lum = f[0] + f[1] + f[2];
    lo = std::min(lo, lum);
    hi = std::max(hi, lum);
  }
  std::printf("floor luminance range %d..%d\n", lo, hi);
  CHECK(lo > 40 && hi - lo > 120);

  // depth test: a point on the floor directly behind the red box (from the camera) shows the box, not the floor
  const uint8_t* occluded = pixel(-1.5f, 0.f, -0.5f);
  CHECK(occluded[0] > occluded[2] * 1.4f);

  CHECK(be->validation_messages() == 0);
  std::puts("vulkan_scene OK");
}
