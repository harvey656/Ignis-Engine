// Pixel-level checks of shadows and image-based lighting, shared by the Vulkan and D3D12 scene tests (same expectations on
// both backends). The scene: a floor, a tall box in the middle, a top-down camera and a level camera.
#pragma once
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "check.h"
#include "png_write.h"
#include "render/env_map.h"
#include "render/scene_view.h"

namespace ignis {

template <class Backend, class Renderer>
void check_lighting(Backend& be, const char* dump_prefix) {
  SceneAssets assets;
  MaterialData floor;
  floor.base_color[0] = floor.base_color[1] = floor.base_color[2] = 0.8f;
  floor.roughness = 0.9f;
  MaterialData boxm;
  boxm.base_color[0] = 0.8f; boxm.base_color[1] = 0.3f; boxm.base_color[2] = 0.2f;
  assets.materials = {floor, boxm};
  assets.meshes.push_back(make_plane_mesh(24, 24, 1, 0));
  assets.meshes.push_back(make_box_mesh(0.5f, 1.0f, 0.5f, 1));
  World world;
  world.create(Transform{}, MeshRenderer{0, kNoAsset});
  Transform bt; bt.position[1] = 1.f;
  world.create(bt, MeshRenderer{1, kNoAsset});
  Transform top;  // looks straight down from 10 m
  top.position[1] = 10.f;
  top.rotation[0] = std::sin(-0.78539816f); top.rotation[3] = std::cos(-0.78539816f);
  Camera cam; cam.far_plane = 100.f;
  Entity cam_top = world.create(top, cam);
  Transform lv; lv.position[1] = 1.5f; lv.position[2] = 8.f;  // level camera looking along -Z: the sky is in the upper half
  Entity cam_level = world.create(lv, cam);
  propagate_transforms(world);

  Renderer renderer(be, assets);
  constexpr uint32_t kW = 480, kH = 270;
  auto frame = [&](Entity camera, const SceneRenderOptions& opt, SceneRenderStats* stats, const char* dump = nullptr) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    for (int i = 0; i < 3; ++i) {
      CHECK(be.acquire());
      if (i == 2) be.request_readback();
      *stats = renderer.render(be, world, camera, opt);
    }
    CHECK(be.read_back(px, w, h));
    CHECK(w == kW && h == kH);
    if (dump) if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/" + dump_prefix + dump + ".png", px.data(), w, h);
    return px;
  };
  auto pixel_at = [&](const std::vector<uint8_t>& px, Entity camera, float x, float y, float z) {
    ViewSpec v;
    CHECK(view_from_camera(world, camera, float(kW) / float(kH), &v));
    Mat4 vp = v.proj * v.view;
    const float p[4] = {x, y, z, 1};
    float c[4] = {0, 0, 0, 0};
    for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) c[r] += vp.at(r, k) * p[k];
    const int px_x = int(std::lround((c[0] / c[3] + 1.f) * 0.5f * float(kW - 1))), px_y = int(std::lround((1.f - c[1] / c[3]) * 0.5f * float(kH - 1)));
    const uint8_t* q = &px[(size_t(px_y) * kW + size_t(px_x)) * 4];
    return float(q[0]) + float(q[1]) + float(q[2]);
  };

  // ---- sun cascades: the floor in the box's shadow is dark with shadows on, the same as unshadowed with them off ----
  {
    SceneRenderOptions on, off;
    off.shadows = false;
    SceneRenderStats son, soff;
    auto a = frame(cam_top, on, &son, "sun_shadow");
    auto b = frame(cam_top, off, &soff);
    std::printf("sun: %u tiles, %u caster draws\n", son.shadow_tiles, son.shadow_draws);
    CHECK(son.shadow && son.shadow_tiles == 3 && son.shadow_draws >= 3 && !soff.shadow && soff.shadow_tiles == 0);
    // implicit sun travels along -(0.4, 0.8, 0.5): the box's shadow falls towards -x, -z
    const float sh_on = pixel_at(a, cam_top, -0.8f, 0.f, -1.0f), sh_off = pixel_at(b, cam_top, -0.8f, 0.f, -1.0f);
    const float lit_on = pixel_at(a, cam_top, 0.8f, 0.f, 1.0f), lit_off = pixel_at(b, cam_top, 0.8f, 0.f, 1.0f);
    std::printf("sun shadow probe: shadowed %.0f/%.0f, lit %.0f/%.0f (on/off)\n", sh_on, sh_off, lit_on, lit_off);
    CHECK(sh_off > 150 && sh_on < 0.88f * sh_off);      // shadowed only when shadows are on
    CHECK(lit_on > 0.92f * lit_off && lit_on > 150);    // the lit side is unaffected
  }

  // ---- spot light shadow: a ring-free probe just outside the box footprint is shadowed, further out it is lit ----
  {
    Light spot; spot.type = uint32_t(LightType::Spot); spot.intensity = 400.f; spot.inner_cone = 0.5f; spot.outer_cone = 0.9f;
    Transform st; st.position[1] = 4.f;
    st.rotation[0] = std::sin(-0.78539816f); st.rotation[3] = std::cos(-0.78539816f);  // straight down
    Entity spot_e = world.create(st, spot);
    propagate_transforms(world);
    SceneRenderOptions on, off;
    on.env.implicit_sun = off.env.implicit_sun = false;
    off.shadows = false;
    SceneRenderStats son, soff;
    auto a = frame(cam_top, on, &son, "spot_shadow");
    auto b = frame(cam_top, off, &soff);
    std::printf("spot: %u tiles, %u caster draws\n", son.shadow_tiles, son.shadow_draws);
    CHECK(son.shadow && son.shadow_tiles == 1 && son.lights == 1);
    const float in_on = pixel_at(a, cam_top, 0.85f, 0.f, 0.f), in_off = pixel_at(b, cam_top, 0.85f, 0.f, 0.f);
    const float out_on = pixel_at(a, cam_top, 1.7f, 0.f, 0.f), out_off = pixel_at(b, cam_top, 1.7f, 0.f, 0.f);
    std::printf("spot probe: shadowed %.0f/%.0f, lit %.0f/%.0f\n", in_on, in_off, out_on, out_off);
    CHECK(in_off > 90 && in_on < 0.85f * in_off);
    CHECK(out_on > 0.9f * out_off && out_on > 60);
    world.destroy(spot_e);
    propagate_transforms(world);
  }

  // ---- point light shadows: a cube of six faces; probes behind the box as seen from the light, straight down and sideways ----
  {
    SceneRenderOptions on, off;
    on.env.implicit_sun = off.env.implicit_sun = false;
    off.shadows = false;
    for (int variant = 0; variant < 2; ++variant) {
      Light pt; pt.type = uint32_t(LightType::Point); pt.intensity = variant == 0 ? 400.f : 90.f;
      Transform pt_t;
      pt_t.position[0] = variant == 0 ? 0.f : 3.f;
      pt_t.position[1] = variant == 0 ? 4.f : 1.f;
      Entity pe = world.create(pt_t, pt);
      propagate_transforms(world);
      SceneRenderStats son, soff;
      auto a = frame(cam_top, on, &son, variant == 0 ? "point_shadow_down" : "point_shadow_side");
      auto b = frame(cam_top, off, &soff);
      std::printf("point %d: %u tiles, %u caster draws\n", variant, son.shadow_tiles, son.shadow_draws);
      CHECK(son.shadow && son.shadow_tiles == 6 && son.lights == 1 && soff.shadow_tiles == 0);
      // variant 0: light 4 m above the box, the floor just outside the footprint is covered; variant 1: light beside the box
      // at x = 3, the floor on the far (-x) side is in its shadow
      const float sx = variant == 0 ? 0.85f : -1.0f, lx = variant == 0 ? 1.7f : 2.0f, lz = variant == 0 ? 0.f : 1.0f;
      const float in_on = pixel_at(a, cam_top, sx, 0.f, 0.f), in_off = pixel_at(b, cam_top, sx, 0.f, 0.f);
      const float out_on = pixel_at(a, cam_top, lx, 0.f, lz), out_off = pixel_at(b, cam_top, lx, 0.f, lz);
      std::printf("point probe %d: shadowed %.0f/%.0f, lit %.0f/%.0f\n", variant, in_on, in_off, out_on, out_off);
      CHECK(in_off > 90 && in_on < 0.85f * in_off);
      CHECK(out_on > 0.9f * out_off && out_on > 60);
      world.destroy(pe);
      propagate_transforms(world);
    }
  }

  // ---- image-based lighting: a red environment tints the floor and fills the background; a black one does not ----
  {
    const float red[3] = {1.2f, 0.1f, 0.1f}, black[3] = {0, 0, 0};
    std::vector<float> rp = make_gradient_equirect(128, red, red, red), bp = make_gradient_equirect(128, black, black, black);
    auto red_env = make_environment_map(rp.data(), 128, 64, "red"), black_env = make_environment_map(bp.data(), 128, 64, "black");
    SceneRenderOptions opt;
    opt.env.implicit_sun = false;
    opt.env.draw_background = true;
    opt.env.map = red_env.get();
    SceneRenderStats st;
    auto a = frame(cam_level, opt, &st, "ibl_red");
    CHECK(st.ibl && st.lights == 0);
    auto channel = [&](const std::vector<uint8_t>& px, int x, int y, int c) { return int(px[(size_t(y) * kW + size_t(x)) * 4 + size_t(c)]); };
    CHECK(channel(a, kW / 2, 8, 0) > 150 && channel(a, kW / 2, 8, 0) > 2 * channel(a, kW / 2, 8, 1));      // background = the map
    const float floor_lum = pixel_at(a, cam_level, 3.f, 0.f, 3.f);
    CHECK(floor_lum > 60);
    ViewSpec v;
    CHECK(view_from_camera(world, cam_level, float(kW) / float(kH), &v));
    // the floor (diffuse + specular of the red map) is red, not grey
    {
      Mat4 vp = v.proj * v.view;
      const float p[4] = {3, 0, 3, 1};
      float c[4] = {0, 0, 0, 0};
      for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) c[r] += vp.at(r, k) * p[k];
      const int x = int(std::lround((c[0] / c[3] + 1.f) * 0.5f * float(kW - 1))), y = int(std::lround((1.f - c[1] / c[3]) * 0.5f * float(kH - 1)));
      CHECK(channel(a, x, y, 0) > 18 * channel(a, x, y, 1) / 10);
    }
    opt.env.map = black_env.get();
    auto b = frame(cam_level, opt, &st);
    CHECK(channel(b, kW / 2, 8, 0) < 12 && pixel_at(b, cam_level, 3.f, 0.f, 3.f) < 40);
    // switching maps releases and re-uploads (ids differ); dropping the map falls back to the gradient
    opt.env.map = nullptr;
    auto c = frame(cam_level, opt, &st);
    CHECK(!st.ibl && channel(c, kW / 2, 8, 2) > channel(c, kW / 2, 8, 0));
  }
}

}  // namespace ignis
