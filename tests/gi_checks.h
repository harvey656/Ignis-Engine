// Lumina GI on the GPU, shared by the Vulkan and D3D12 scene tests (same expectations on both backends): a closed white room lit by a
// lamp, with a red block by the back wall and a red carpet. With the probes the shadowed parts brighten (bounced light) and the ceiling
// above the carpet turns red; without them only the flat ambient light is there.
#pragma once
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "check.h"
#include "gi/gi_component.h"
#include "gi/gi_system.h"
#include "png_write.h"
#include "render/scene_view.h"

namespace ignis {

template <class Backend, class Renderer>
void check_gi(Backend& be, const char* dump_prefix) {
  SceneAssets assets;
  MaterialData white, red;
  white.base_color[0] = white.base_color[1] = white.base_color[2] = 0.8f;
  white.roughness = 1.f;
  red.base_color[0] = 0.85f; red.base_color[1] = 0.05f; red.base_color[2] = 0.05f;
  red.roughness = 1.f;
  MaterialData metal;   // a rough metal: its ambient light is all specular
  metal.base_color[0] = metal.base_color[1] = metal.base_color[2] = 0.9f;
  metal.metallic = 1.f;
  metal.roughness = 0.6f;
  assets.materials = {white, red, metal};
  MeshData room = make_box_mesh(2.f, 1.5f, 2.f, 0);   // turned inside out: the faces look in
  for (size_t i = 0; i + 2 < room.indices.size(); i += 3) std::swap(room.indices[i + 1], room.indices[i + 2]);
  for (Vertex& v : room.vertices) for (float& n : v.normal) n = -n;
  assets.meshes.push_back(std::move(room));
  assets.meshes.push_back(make_box_mesh(0.4f, 0.8f, 0.4f, 1));
  assets.meshes.push_back(make_box_mesh(1.f, 0.02f, 0.8f, 1));   // a red carpet in the lamp's light
  assets.meshes.push_back(make_box_mesh(0.25f, 0.25f, 0.25f, 2));   // a metal block in the middle
  World world;
  Transform rt; rt.position[1] = 1.5f;
  world.create(rt, MeshRenderer{0, kNoAsset});
  Transform bt; bt.position[0] = -1.f; bt.position[1] = 0.8f; bt.position[2] = -1.4f;
  world.create(bt, MeshRenderer{1, kNoAsset});
  Transform carpet; carpet.position[0] = 0.8f; carpet.position[1] = 0.02f; carpet.position[2] = -0.6f;
  world.create(carpet, MeshRenderer{2, kNoAsset});
  Transform mt; mt.position[1] = 0.25f; mt.position[2] = -0.9f;
  world.create(mt, MeshRenderer{3, kNoAsset});
  Transform lt; lt.position[1] = 2.7f; lt.position[2] = 0.5f;
  Light lamp; lamp.type = uint32_t(LightType::Point); lamp.intensity = 5.f; lamp.range = 0.f;
  world.create(lt, lamp);
  Transform vt; vt.position[1] = 1.5f;
  GiVolume gv; gv.size[0] = 4.f; gv.size[1] = 3.f; gv.size[2] = 4.f; gv.spacing = 0.75f; gv.probes_per_frame = 0;
  world.create(vt, gv);
  Transform ct; ct.position[1] = 1.4f; ct.position[2] = 1.9f;   // inside, looking at the back wall (-Z)
  Camera cam; cam.fov_y = 1.3f;
  Entity camera = world.create(ct, cam);
  propagate_transforms(world);

  Renderer renderer(be, assets);
  constexpr uint32_t kW = 480, kH = 270;
  SceneRenderOptions opt;
  opt.env.implicit_sun = false;
  for (int c = 0; c < 3; ++c) opt.env.sky_top[c] = opt.env.sky_horizon[c] = opt.env.ground[c] = 0.03f;   // a dim, grey ambient
  GiSystem gi;
  gi.update(world, assets, opt);
  CHECK(gi.frame() && gi.stats().probes > 0 && gi.stats().triangles == 48 && gi.stats().reflections);
  GiSystem gi_low;   // Low quality: no rough reflections from the probes
  gi_low.set_quality(GiQuality::Low);
  gi_low.update(world, assets, opt);
  CHECK(gi_low.frame() && !gi_low.stats().reflections && gi_low.stats().levels == 1);
  auto frame = [&](bool with_gi, SceneRenderStats* st, const char* dump, GiSystem* sys = nullptr) {
    SceneRenderOptions o = opt;
    if (with_gi) (sys ? *sys : gi).apply(&o);
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    for (int i = 0; i < 3; ++i) {
      CHECK(be.acquire());
      if (i == 2) be.request_readback();
      *st = renderer.render(be, world, camera, o);
    }
    CHECK(be.read_back(px, w, h));
    CHECK(w == kW && h == kH);
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/" + dump_prefix + dump + ".png", px.data(), w, h);
    return px;
  };
  auto at = [&](const std::vector<uint8_t>& px, float x, float y, float z, int ch) {
    ViewSpec v;
    CHECK(view_from_camera(world, camera, float(kW) / float(kH), &v));
    const Mat4 vp = v.proj * v.view;
    const float p[4] = {x, y, z, 1};
    float c[4] = {0, 0, 0, 0};
    for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) c[r] += vp.at(r, k) * p[k];
    const int sx = int(std::lround((c[0] / c[3] + 1.f) * 0.5f * float(kW - 1))), sy = int(std::lround((1.f - c[1] / c[3]) * 0.5f * float(kH - 1)));
    CHECK(sx >= 0 && sy >= 0 && sx < int(kW) && sy < int(kH));
    return float(px[(size_t(sy) * kW + size_t(sx)) * 4 + size_t(ch)]);
  };
  SceneRenderStats off_st, on_st;
  const std::vector<uint8_t> off = frame(false, &off_st, "gi_off");
  const std::vector<uint8_t> on = frame(true, &on_st, "gi_on");
  CHECK(!off_st.gi && on_st.gi);
  // the back wall just behind the red carpet, and the back wall in the red block's shadow
  const float fx = 0.8f, fy = 0.35f, fz = -1.99f;
  const float off_r = at(off, fx, fy, fz, 0), off_g = at(off, fx, fy, fz, 1);
  const float on_r = at(on, fx, fy, fz, 0), on_g = at(on, fx, fy, fz, 1);
  const float shade_off = at(off, -1.55f, 0.6f, -1.99f, 1), shade_on = at(on, -1.55f, 0.6f, -1.99f, 1);
  std::printf("%sgi: wall behind the red carpet r/g %.0f/%.0f -> %.0f/%.0f, wall in its shadow (green) %.0f -> %.0f\n", dump_prefix, off_r, off_g, on_r, on_g,
              shade_off, shade_on);
  CHECK(on_r / std::max(on_g, 1.f) > off_r / std::max(off_g, 1.f) * 1.04f);   // the carpet tints the wall
  CHECK(shade_on > shade_off + 8.f);                                            // bounced light reaches the shadow
  // the metal block's front face reflects the lit room through the probes; without them (Low quality) only the dim sky
  const std::vector<uint8_t> low = frame(true, &on_st, "gi_low", &gi_low);
  auto lum = [&](const std::vector<uint8_t>& px) { return at(px, 0.f, 0.3f, -0.64f, 0) + at(px, 0.f, 0.3f, -0.64f, 1) + at(px, 0.f, 0.3f, -0.64f, 2); };
  const float metal_on = lum(on), metal_low = lum(low);
  std::printf("%sgi: rough metal (r+g+b) %.0f with probe reflections, %.0f without\n", dump_prefix, metal_on, metal_low);
  CHECK(metal_on > metal_low + 30.f);
}

}  // namespace ignis
