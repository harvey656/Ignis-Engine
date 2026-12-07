// Pixel-level checks of the demo scene render, shared by the Vulkan and D3D12 scene tests so both backends are held
// to the same expectations (geometry placement, depth test, texturing, alpha blending, culling).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "check.h"
#include "demo_scene.h"
#include "render/scene_view.h"

namespace ignis {

inline void check_demo_scene_render(const std::vector<uint8_t>& px, uint32_t w, uint32_t h, World& world, const DemoScene& scene,
                                    const SceneRenderStats& stats) {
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
}

// samples/assets/checker_cubes.gltf seen through its own camera: an opaque textured cube (yellow/blue checker) on the left
// and a smaller translucent, double-sided red-tinted child cube on the right.
inline void check_checker_cubes_render(const std::vector<uint8_t>& px, uint32_t w, uint32_t h, const SceneRenderStats& stats) {
  CHECK(stats.draws == 2 && stats.opaque == 1 && stats.blend == 1);
  size_t yellow = 0, blue = 0, red = 0, background = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const uint8_t* p = &px[(size_t(y) * w + x) * 4];
      if (x < w / 2) {
        if (p[0] > 200 && p[1] > 150 && p[2] < 120) ++yellow;
        if (p[2] > 150 && p[0] < 100) ++blue;
      } else if (p[0] > p[1] + 40 && p[0] > p[2] + 40) {
        ++red;
      }
      if (x == 0 || y == 0) ++background;
    }
  std::printf("checker cubes: yellow %zu, blue %zu, red %zu\n", yellow, blue, red);
  CHECK(yellow > 100 && blue > 100);  // the texture reached the shader with both checker colours
  CHECK(red > 50);                    // the blended child drawn through the node hierarchy (right of the parent)
}

}  // namespace ignis
