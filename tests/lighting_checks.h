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
  MaterialData barm;
  barm.base_color[0] = barm.base_color[1] = barm.base_color[2] = 0.02f;
  barm.roughness = 1.f;
  assets.materials = {floor, boxm, barm};
  assets.meshes.push_back(make_plane_mesh(24, 24, 1, 0));
  assets.meshes.push_back(make_box_mesh(0.5f, 1.0f, 0.5f, 1));
  assets.meshes.push_back(make_box_mesh(0.05f, 0.05f, 1.5f, 2));  // thin dark bar for the motion-vector check
  {  // skinned box (mesh 3): every vertex follows joint 0 fully
    MeshData sk = make_box_mesh(0.3f, 1.0f, 0.3f, 1);
    sk.skin.assign(sk.vertices.size(), SkinVertex{{0, 0, 0, 0}, {1.f, 0.f, 0.f, 0.f}});
    for (SubMesh& sm : sk.submeshes) sm.skinned = true;
    assets.meshes.push_back(std::move(sk));
    MeshData sb = make_box_mesh(0.05f, 0.05f, 1.5f, 2);  // mesh 4: the thin dark bar again, skinned to joint 0
    sb.skin.assign(sb.vertices.size(), SkinVertex{{0, 0, 0, 0}, {1.f, 0.f, 0.f, 0.f}});
    for (SubMesh& sm : sb.submeshes) sm.skinned = true;
    assets.meshes.push_back(std::move(sb));
  }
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
  auto frame = [&](Entity camera, const SceneRenderOptions& opt, SceneRenderStats* stats, const char* dump = nullptr, int frames = 3) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    for (int i = 0; i < frames; ++i) {
      CHECK(be.acquire());
      if (i == frames - 1) be.request_readback();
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

  // ---- soft shadows (PCSS): the penumbra widens with blocker distance, contact shadows stay dark ----
  {
    SceneRenderOptions hard, soft, off;
    soft.shadow_softness = hard.shadow_softness = 0.f;
    soft.shadow_softness = 3.f;
    off.shadows = false;
    SceneRenderStats sh_s, sh_h, sh_o;
    auto a = frame(cam_top, hard, &sh_h);
    auto b = frame(cam_top, soft, &sh_s, "sun_soft");
    auto c = frame(cam_top, off, &sh_o);
    // the shadow of the box top corner lands at about (-1.5, 0, -1.75): just inside that tip the blocker is 2.5 m away
    const float tip_h = pixel_at(a, cam_top, -1.35f, 0.f, -1.6f), tip_s = pixel_at(b, cam_top, -1.35f, 0.f, -1.6f), tip_o = pixel_at(c, cam_top, -1.35f, 0.f, -1.6f);
    // at the box's base the blocker touches the receiver
    const float base_h = pixel_at(a, cam_top, -0.3f, 0.f, -0.72f), base_s = pixel_at(b, cam_top, -0.3f, 0.f, -0.72f), base_o = pixel_at(c, cam_top, -0.3f, 0.f, -0.72f);
    std::printf("soft shadow: tip hard/soft/off %.0f/%.0f/%.0f, base hard/soft/off %.0f/%.0f/%.0f\n", tip_h, tip_s, tip_o, base_h, base_s, base_o);
    CHECK(tip_h < 0.9f * tip_o);                        // the hard shadow reaches the tip
    CHECK(tip_s > tip_h + 0.04f * tip_o);               // the far end of the shadow is blurred out
    CHECK(base_s < 0.93f * base_o && std::fabs(base_s - base_h) < 0.06f * base_o);  // contact stays sharp
  }

  // ---- ambient occlusion: the crease between the box and the floor darkens, open floor does not ----
  {
    SceneRenderOptions off;
    off.env.implicit_sun = false;
    off.shadows = false;
    SceneRenderOptions on = off;
    on.ssao = true;
    on.ssao_radius = 1.0f;
    SceneRenderStats so, sf;
    auto a = frame(cam_level, on, &so, "ssao");
    auto b = frame(cam_level, off, &sf);
    const float crease_on = pixel_at(a, cam_level, 0.f, 0.f, 0.52f), crease_off = pixel_at(b, cam_level, 0.f, 0.f, 0.52f);
    const float open_on = pixel_at(a, cam_level, 3.f, 0.f, 3.f), open_off = pixel_at(b, cam_level, 3.f, 0.f, 3.f);
    std::printf("ssao: crease %.0f/%.0f, open %.0f/%.0f (on/off), passes %u\n", crease_on, crease_off, open_on, open_off, so.post_passes);
    CHECK(so.ssao && !sf.ssao && so.post_passes >= 3);
    CHECK(crease_off > 60 && crease_on < 0.93f * crease_off);
    CHECK(open_on > 0.96f * open_off);
  }

  // ---- bloom: light bleeds from a very bright emissive cube onto the floor next to it ----
  {
    MaterialData glow;
    glow.base_color[0] = glow.base_color[1] = glow.base_color[2] = 0.f;
    glow.emissive[0] = glow.emissive[1] = glow.emissive[2] = 40.f;
    assets.materials.push_back(glow);
    assets.meshes.push_back(make_box_mesh(0.3f, 0.3f, 0.3f, uint32_t(assets.materials.size() - 1)));
    renderer.set_assets(&assets);
    renderer.sync();
    Transform gt; gt.position[0] = 4.f; gt.position[1] = 0.3f; gt.position[2] = 3.f;
    Entity glow_e = world.create(gt, MeshRenderer{uint32_t(assets.meshes.size() - 1), kNoAsset});
    propagate_transforms(world);
    SceneRenderOptions off;
    off.shadows = false;
    SceneRenderOptions on = off;
    on.bloom = true;
    on.bloom_intensity = 0.6f;
    SceneRenderStats so, sf;
    auto a = frame(cam_top, on, &so, "bloom");
    auto b = frame(cam_top, off, &sf);
    const float near_on = pixel_at(a, cam_top, 4.6f, 0.f, 3.f), near_off = pixel_at(b, cam_top, 4.6f, 0.f, 3.f);
    const float far_on = pixel_at(a, cam_top, -4.f, 0.f, -3.f), far_off = pixel_at(b, cam_top, -4.f, 0.f, -3.f);
    std::printf("bloom: near %.0f/%.0f, far %.0f/%.0f (on/off), passes %u\n", near_on, near_off, far_on, far_off, so.post_passes);
    CHECK(so.bloom && !sf.bloom && so.post_passes == uint32_t(kBloomLevels));
    CHECK(near_on > near_off + 25);
    CHECK(far_on < 1.03f * far_off + 3);
    world.destroy(glow_e);
    propagate_transforms(world);
  }
  // ---- tone controls: exposure, saturation, contrast and vignette change the graded image; the defaults change nothing ----
  {
    SceneRenderOptions base;
    base.shadows = false;
    SceneRenderStats st0, st1;
    auto def = frame(cam_level, base, &st0);
    auto rgb = [&](const std::vector<uint8_t>& px, int x, int y, int ch) { return float(px[(size_t(y) * kW + size_t(x)) * 4 + size_t(ch)]); };
    auto spread = [&](const std::vector<uint8_t>& px, int x, int y) {
      const float r = rgb(px, x, y, 0), g = rgb(px, x, y, 1), b = rgb(px, x, y, 2);
      return std::max({r, g, b}) - std::min({r, g, b});
    };
    auto lum = [&](const std::vector<uint8_t>& px, int x, int y) { return rgb(px, x, y, 0) + rgb(px, x, y, 1) + rgb(px, x, y, 2); };
    const float floor_def = pixel_at(def, cam_level, 3.f, 0.f, 3.f);
    SceneRenderOptions dark = base, bright = base;
    dark.exposure = 0.5f;
    bright.exposure = 2.f;
    auto d = frame(cam_level, dark, &st1), br = frame(cam_level, bright, &st1);
    const float floor_dark = pixel_at(d, cam_level, 3.f, 0.f, 3.f), floor_bright = pixel_at(br, cam_level, 3.f, 0.f, 3.f);
    std::printf("tone: floor exposure 0.5/1/2 = %.0f/%.0f/%.0f\n", floor_dark, floor_def, floor_bright);
    CHECK(floor_dark < 0.92f * floor_def && floor_bright > 1.04f * floor_def);   // the ACES curve compresses a bright floor
    SceneRenderOptions grey = base;
    grey.saturation = 0.f;
    auto gr = frame(cam_level, grey, &st1);
    const float sky_spread_def = spread(def, 60, 40), sky_spread_grey = spread(gr, 60, 40);
    std::printf("tone: sky colour spread %.0f -> %.0f with saturation 0\n", sky_spread_def, sky_spread_grey);
    CHECK(sky_spread_def > 12 && sky_spread_grey <= 1.5f);
    SceneRenderOptions hard = base;
    hard.contrast = 1.6f;
    auto ct = frame(cam_level, hard, &st1);
    const float span_def = std::fabs(lum(def, 60, 40) - lum(def, kW / 2, 135)), span_ct = std::fabs(lum(ct, 60, 40) - lum(ct, kW / 2, 135));
    std::printf("tone: sky/box contrast %.0f -> %.0f with contrast 1.6\n", span_def, span_ct);
    CHECK(span_ct > span_def + 6);
    SceneRenderOptions vig = base;
    vig.vignette = 1.f;
    auto vg = frame(cam_level, vig, &st1);
    std::printf("tone: corner %.0f -> %.0f, centre %.0f -> %.0f with vignette 1\n", lum(def, 3, 3), lum(vg, 3, 3), lum(def, kW / 2, kH / 2), lum(vg, kW / 2, kH / 2));
    CHECK(lum(vg, 3, 3) < 0.5f * lum(def, 3, 3) + 1.f && lum(vg, kW / 2, kH / 2) > 0.95f * lum(def, kW / 2, kH / 2));
    // explicit defaults are the same image as not setting anything
    SceneRenderOptions same = base;
    same.exposure = same.contrast = same.saturation = 1.f;
    same.vignette = 0.f;
    CHECK(frame(cam_level, same, &st1) == def);
  }

  // ---- auto exposure: a dark scene is lifted (part of the way), a bias shifts it, the exposure eases over time, off changes nothing ----
  {
    SceneRenderOptions bright;
    bright.shadows = false;
    bright.env.sun_override_set = true;
    const float sd[3] = {-0.3f, -0.92f, -0.25f};
    for (int i = 0; i < 3; ++i) { bright.env.sun_override_dir[i] = sd[i]; bright.env.sun_override_radiance[i] = 3.f; }
    SceneRenderOptions dark = bright;   // 5 stops darker
    for (int i = 0; i < 3; ++i) dark.env.sun_override_radiance[i] = 3.f / 32.f;
    dark.env.intensity = 1.f / 32.f;
    auto mean = [&](const std::vector<uint8_t>& px) {
      double sum = 0.0;
      for (size_t i = 0; i + 3 < px.size(); i += 4) sum += px[i] + px[i + 1] + px[i + 2];
      return float(sum / double(px.size() / 4));
    };
    SceneRenderStats st;
    const std::vector<uint8_t> off_b = frame(cam_top, bright, &st), off_d = frame(cam_top, dark, &st);
    SceneRenderOptions ae_b = bright, ae_d = dark;
    ae_b.auto_exposure = ae_d.auto_exposure = true;
    const float mb = mean(off_b), md = mean(off_d);
    const float ab = mean(frame(cam_top, ae_b, &st, nullptr, 2)), ad = mean(frame(cam_top, ae_d, &st, nullptr, 2));
    SceneRenderOptions biased = ae_b;
    biased.ae_bias = 1.f;
    const float abias = mean(frame(cam_top, biased, &st, nullptr, 2));
    std::printf("auto exposure: bright %.0f -> %.0f, dark %.0f -> %.0f, bright +1 stop %.0f\n", mb, ab, md, ad, abias);
    CHECK(md < 0.3f * mb);                       // the scenes really differ
    CHECK(ad > 2.f * md && ad < ab);             // the dark scene is lifted, but stays darker
    CHECK(ab / ad < 0.6f * (mb / md));           // the gap shrinks
    CHECK(abias > 1.15f * ab);
    // adaptation: from the bright scene into the dark one at 60 frames a second the picture is darker than with no auto exposure at all,
    // after a few seconds it has (almost) caught up
    frame(cam_top, ae_b, &st, nullptr, 2);
    SceneRenderOptions step = ae_d;
    step.frame_dt = 1.f / 60.f;
    const float early = mean(frame(cam_top, step, &st, nullptr, 2));
    step.frame_dt = 1.f;
    const float late = mean(frame(cam_top, step, &st, nullptr, 4));
    std::printf("auto exposure: into the dark %.0f after 2 frames, %.0f after 4 s (settled %.0f)\n", early, late, ad);
    CHECK(early < 0.5f * md && early > 0.f);    // still adapted to the bright scene (which it darkened)
    CHECK(late > 0.85f * ad && late < 1.15f * ad);
    // switched off again: exactly the image without it
    CHECK(frame(cam_top, bright, &st) == off_b);
  }

  // ---- depth of field: a defocused silhouette softens, one inside the focus band stays sharp ----
  {
    SceneRenderOptions off;
    off.shadows = false;
    SceneRenderOptions blurred = off, sharp = off;
    blurred.dof = true; blurred.dof_focus = 0.6f; blurred.dof_range = 0.f; blurred.dof_blur = 8.f;   // the box (8 m away) and the sky are both far out of focus
    sharp.dof = true; sharp.dof_focus = 8.f; sharp.dof_range = 4.f; sharp.dof_blur = 8.f;            // the box is inside the band
    SceneRenderStats sb, ss, sf;
    auto a = frame(cam_level, blurred, &sb, "dof");
    auto b = frame(cam_level, sharp, &ss);
    auto c = frame(cam_level, off, &sf);
    auto lum = [&](const std::vector<uint8_t>& px, int x, int y) {
      const uint8_t* q = &px[(size_t(y) * kW + size_t(x)) * 4];
      return float(q[0]) + float(q[1]) + float(q[2]);
    };
    auto soft_edge_pixels = [&](const std::vector<uint8_t>& px) {
      const int y = 135;
      const float sky = lum(px, kW / 2 - 40, y), box = lum(px, kW / 2, y), span = std::fabs(box - sky);
      int n = 0;
      for (int x = int(kW / 2) - 30; x <= int(kW / 2) + 30; ++x) {
        const float v = lum(px, x, y), t = std::fabs(v - sky) / std::max(span, 1.f);
        if (t > 0.06f && t < 0.94f) ++n;
      }
      return n;
    };
    const int na = soft_edge_pixels(a), nb = soft_edge_pixels(b), nc = soft_edge_pixels(c);
    std::printf("dof: intermediate edge pixels defocused %d, in focus %d, off %d, passes %u\n", na, nb, nc, sb.post_passes);
    CHECK(sb.dof && ss.dof && !sf.dof && sb.post_passes >= 1);
    CHECK(nc == 0 && nb == 0);
    CHECK(na >= 4);
    // the in-focus image equals the plain one
    CHECK(std::fabs(pixel_at(b, cam_level, 3.f, 0.f, 3.f) - pixel_at(c, cam_level, 3.f, 0.f, 3.f)) < 3.f);
  }
  // ---- temporal AA: edges that are hard without it become intermediate once the jittered frames accumulate ----
  {
    SceneRenderOptions off;
    off.shadows = false;
    SceneRenderOptions on = off;
    on.taa = true;
    SceneRenderStats so, sf;
    auto a = frame(cam_level, on, &so, "taa", 24);
    auto b = frame(cam_level, off, &sf, nullptr, 24);
    auto lum = [&](const std::vector<uint8_t>& px, int x, int y) {
      const uint8_t* q = &px[(size_t(y) * kW + size_t(x)) * 4];
      return float(q[0]) + float(q[1]) + float(q[2]);
    };
    // the box's silhouette above the horizon: sky on both sides, box in the middle; count pixels between the two plateaus
    auto soft_edge_pixels = [&](const std::vector<uint8_t>& px) {
      const int y = 135;
      const float sky = lum(px, kW / 2 - 40, y), box = lum(px, kW / 2, y), span = std::fabs(box - sky);
      int n = 0;
      for (int x = int(kW / 2) - 30; x <= int(kW / 2) + 30; ++x) {
        const float v = lum(px, x, y), t = std::fabs(v - sky) / std::max(span, 1.f);
        if (t > 0.06f && t < 0.94f) ++n;
      }
      return std::make_pair(n, span);
    };
    const auto ea = soft_edge_pixels(a), eb = soft_edge_pixels(b);
    std::printf("taa: intermediate edge pixels %d (on) vs %d (off), edge contrast %.0f/%.0f, passes %u\n", ea.first, eb.first, ea.second, eb.second, so.post_passes);
    CHECK(so.taa && !sf.taa);
    CHECK(eb.second > 60 && ea.second > 60);
    CHECK(eb.first == 0 && ea.first >= 1);
    // the converged image stays close to the plain one away from edges
    CHECK(std::fabs(pixel_at(a, cam_level, 3.f, 0.f, 3.f) - pixel_at(b, cam_level, 3.f, 0.f, 3.f)) < 12.f);
  }

  // ---- skinning: a box whose vertices follow a joint entity appears where the joint is, not where its own transform is ----
  {
    Transform jt; jt.position[0] = -4.f;
    Entity joint = world.create(jt);
    Transform at; at.position[0] = 4.f;  // ignored for skinned geometry
    Entity skinned = world.create(at, MeshRenderer{3, kNoAsset});
    SkinInstance si;
    si.joints = {joint};
    si.inverse_bind = {Mat4{}};
    assets.skins.push_back(si);
    world.add(skinned, SkinRef{uint32_t(assets.skins.size() - 1)});
    propagate_transforms(world);
    SceneRenderOptions on;
    on.shadows = false;
    SceneRenderStats so;
    auto a = frame(cam_top, on, &so, "skin");
    const float at_joint = pixel_at(a, cam_top, -4.f, 1.f, 0.f), at_entity = pixel_at(a, cam_top, 4.f, 1.f, 0.f), floor_lum = pixel_at(a, cam_top, -4.f, 0.f, 3.f);
    std::printf("skin: at joint %.0f, at entity transform %.0f, floor %.0f\n", at_joint, at_entity, floor_lum);
    CHECK(floor_lum > 150 && at_joint < 0.92f * floor_lum && at_entity > 0.9f * floor_lum);
    world.get<Transform>(joint)->position[0] = -2.f;  // animate the joint: the geometry follows
    propagate_transforms(world);
    auto b = frame(cam_top, on, &so);
    CHECK(pixel_at(b, cam_top, -2.f, 1.f, 0.f) < 0.92f * floor_lum && pixel_at(b, cam_top, -4.f, 1.f, 0.f) > 0.9f * floor_lum);
    // shadows: the skinned box casts one (a probe on the floor towards -x, -z of it is darker than with shadows off)
    SceneRenderOptions sh = on, nosh = on;
    sh.shadows = true;
    SceneRenderStats ss, sn;
    auto c = frame(cam_top, sh, &ss, "skin_shadow");
    auto d = frame(cam_top, nosh, &sn);
    CHECK(ss.shadow && ss.shadow_draws >= 2);  // the central box plus the skinned one in every cascade
    const float sh_on = pixel_at(c, cam_top, -2.5f, 0.f, -0.6f), sh_off = pixel_at(d, cam_top, -2.5f, 0.f, -0.6f);
    std::printf("skin shadow probe: %.0f vs %.0f without shadows\n", sh_on, sh_off);
    CHECK(sh_on < 0.88f * sh_off);
    world.destroy(skinned);
    world.destroy(joint);
    propagate_transforms(world);
  }

  // ---- TAA motion vectors: a thin dark bar (about 2 px wide) sliding at 5 px per frame over the floor. Reprojecting by camera motion alone would pull
  // the bright floor from the previous frame into the bar and wash it out; with per-object motion vectors it stays dark ----
  for (const bool skinned_bar : {false, true}) {
    SceneRenderOptions on;
    on.shadows = false;
    on.taa = true;
    Transform bt2; bt2.position[1] = 0.05f;
    Entity bar = world.create(bt2, MeshRenderer{skinned_bar ? 4u : 2u, kNoAsset});
    Entity bar_joint{};
    if (skinned_bar) {  // the joint carries the motion; the bar entity's own transform stays put (and is ignored)
      bar_joint = world.create(Transform{});
      SkinInstance si;
      si.joints = {bar_joint};
      si.inverse_bind = {Mat4{}};
      assets.skins.push_back(si);
      world.add(bar, SkinRef{uint32_t(assets.skins.size() - 1)});
    }
    SceneRenderStats so;
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    float x = -4.f;
    constexpr int kFrames = 16;
    for (int i = 0; i < kFrames; ++i) {
      x = -4.f + 0.22f * float(i);
      Transform* mover = world.get<Transform>(skinned_bar ? bar_joint : bar);
      mover->position[0] = x;
      if (skinned_bar) mover->position[1] = 0.05f;
      propagate_transforms(world);
      CHECK(be.acquire());
      if (i == kFrames - 1) be.request_readback();
      so = renderer.render(be, world, cam_top, on);
    }
    CHECK(be.read_back(px, w, h));
    if (const char* dir = std::getenv("IGNIS_DUMP_DIR")) write_png_rgba(std::string(dir) + "/" + dump_prefix + (skinned_bar ? "taa_motion_skinned.png" : "taa_motion.png"), px.data(), w, h);
    const float on_bar = pixel_at(px, cam_top, x, 0.1f, 0.f), floor_lum = pixel_at(px, cam_top, x + 1.5f, 0.f, 0.f);
    std::printf("taa motion (%s): bar %.0f vs floor %.0f (ratio %.2f)\n", skinned_bar ? "skinned" : "rigid", on_bar, floor_lum, on_bar / std::max(floor_lum, 1.f));
    CHECK(so.taa && floor_lum > 150);
    CHECK(on_bar < 0.5f * floor_lum);
    world.destroy(bar);
    if (skinned_bar) world.destroy(bar_joint);
    propagate_transforms(world);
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
