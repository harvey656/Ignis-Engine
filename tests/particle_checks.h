// Pixel-level checks of the particle renderer, shared by the Vulkan and D3D12 tests so both backends are held to the same expectations:
// placement and size of billboards, rotation, stretched billboards, flipbook frames (and their blend), the three blend modes, soft-particle
// fading against opaque geometry, and depth testing against it.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

#include "check.h"
#include "render/particle_view.h"
#include "render/scene_view.h"
#include "scene/transform.h"

namespace ignis {

struct ParticleTestScene {
  World world;
  SceneAssets assets;
  Entity camera;
  ParticleTestScene() {
    // texture 0: a 2x2 flipbook, 8x8 texels per cell: frame 0 red, 1 green (top row), 2 blue, 3 yellow (bottom row)
    std::vector<uint8_t> px(16 * 16 * 4);
    for (int y = 0; y < 16; ++y)
      for (int x = 0; x < 16; ++x) {
        const int cell = (y / 8) * 2 + (x / 8);
        static const uint8_t col[4][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}};
        uint8_t* p = &px[(size_t(y) * 16 + size_t(x)) * 4];
        p[0] = col[cell][0]; p[1] = col[cell][1]; p[2] = col[cell][2]; p[3] = 255;
      }
    assets.textures.push_back(make_texture(px.data(), 16, 16, false));
    MaterialData wall;  // 0: the opaque wall
    wall.base_color[0] = wall.base_color[1] = wall.base_color[2] = 0.35f;
    wall.unlit = true;
    MaterialData sheet;  // 1: the flipbook as a sprite
    sheet.texture = 0;
    sheet.wrap = WrapMode::Clamp;
    sheet.alpha = MaterialAlpha::Blend;
    sheet.unlit = true;
    MaterialData lit;  // 2: a lit white surface (shows the scene's lights, including the particles')
    lit.base_color[0] = lit.base_color[1] = lit.base_color[2] = 0.8f;
    lit.roughness = 1.f;
    assets.materials = {wall, sheet, lit};
    assets.meshes.push_back(make_box_mesh(1.5f, 1.5f, 0.05f, 0));
    assets.meshes.push_back(make_box_mesh(8.f, 8.f, 0.05f, 2));  // 1: the lit backdrop (add_lit_backdrop)  // a wall in the z = 0 plane, front face at z = 0.05
    camera = world.create(Transform{}, Camera{});
    world.get<Transform>(camera)->position[2] = 5.f;
    world.create(Transform{}, Light{});
  }
  void add_lit_backdrop() {  // behind the origin, facing the camera
    Transform t;
    t.position[2] = -3.f;
    world.create(t, MeshRenderer{1, kNoAsset});
    propagate_transforms(world);
  }
  void add_wall() {
    Transform t;
    world.create(t, MeshRenderer{0, kNoAsset});
    propagate_transforms(world);
  }
};

inline ParticleInstance particle(float x, float y, float z, float size, float r, float g, float b, float a, float rot = 0.f, float frame = 0.f,
                                 float vx = 0.f, float vy = 0.f, float vz = 0.f) {
  ParticleInstance p{};
  p.pos[0] = x; p.pos[1] = y; p.pos[2] = z;
  p.size = size;
  p.color[0] = r; p.color[1] = g; p.color[2] = b; p.color[3] = a;
  p.vel[0] = vx; p.vel[1] = vy; p.vel[2] = vz;
  p.rot = rot;
  p.frame = frame;
  return p;
}

// `render` draws the scene with the given particle frame (nullptr: none) and returns the w x h RGBA pixels; `stats` receives the renderer's statistics.
struct ParticleRenderFn {
  std::function<std::vector<uint8_t>(const ParticleFrame*, SceneRenderStats*)> fn;
};

inline void check_particle_render(ParticleTestScene& s, const ParticleRenderFn& rf, uint32_t w, uint32_t h) {
  auto render = [&](const ParticleFrame* pf, SceneRenderStats* st) { return rf.fn(pf, st); };
  const DrawList dl = build_draw_list(s.world, s.assets, s.camera, float(w) / float(h));
  auto pixel = [&](const std::vector<uint8_t>& px, float x, float y, float z) {
    float v[4] = {x, y, z, 1}, c[4] = {0, 0, 0, 0};
    for (int r = 0; r < 4; ++r)
      for (int k = 0; k < 4; ++k) c[r] += dl.view_proj.at(r, k) * v[k];
    const float nx = c[0] / c[3], ny = c[1] / c[3];
    return &px[(size_t(std::lround((1 - ny) * 0.5f * float(h - 1))) * w + size_t(std::lround((nx + 1) * 0.5f * float(w - 1)))) * 4];
  };
  auto frame_of = [&](ParticleBlend blend, ParticleMode mode, std::vector<ParticleInstance> inst, uint32_t cols, uint32_t rows, uint32_t material, float soft = 0.f) {
    ParticleFrame f;
    f.instances = std::move(inst);
    ParticleBatch b;
    b.count = uint32_t(f.instances.size());
    b.material = material;
    b.mode = mode;
    b.blend = blend;
    b.columns = cols;
    b.rows = rows;
    b.soft_distance = soft;
    b.stretch_speed = 0.5f;
    b.stretch_length = 1.f;
    f.batches.push_back(b);
    return f;
  };
  SceneRenderStats st;

  // ---- billboards: placement, size, rotation; no particles = the plain background ----
  const auto empty = render(nullptr, &st);
  CHECK(st.particles == 0);
  {
    // an opaque green flipbook cell (frame 1 of a 2x2 sheet) as a 1 m quad at the origin
    ParticleFrame f = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(0, 0, 0, 1.f, 1, 1, 1, 1, 0.f, 1.f)}, 2, 2, 1);
    const auto px = render(&f, &st);
    CHECK(st.particles == 1);
    const uint8_t* c = pixel(px, 0, 0, 0);
    CHECK(c[1] > 150 && c[0] < 60 && c[2] < 60);                 // the centre shows the sprite (green cell)
    const uint8_t* e = pixel(px, 0.45f, 0.45f, 0);
    CHECK(e[1] > 150 && e[0] < 60);                              // inside the 0.5 half-size
    const uint8_t* o = pixel(px, 0.65f, 0.f, 0);
    const uint8_t* bg = pixel(empty, 0.65f, 0.f, 0);
    CHECK(std::abs(int(o[0]) - int(bg[0])) < 3 && std::abs(int(o[1]) - int(bg[1])) < 3);  // outside it is the background
    // rotated by 45 degrees the square becomes a diamond: (0.6, 0) is now inside, (0.45, 0.45) outside
    ParticleFrame r = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(0, 0, 0, 1.f, 1, 1, 1, 1, 0.78539816f, 1.f)}, 2, 2, 1);
    const auto rp = render(&r, &st);
    CHECK(pixel(rp, 0.6f, 0.f, 0)[1] > 150);
    const uint8_t* corner = pixel(rp, 0.45f, 0.45f, 0);
    const uint8_t* cbg = pixel(empty, 0.45f, 0.45f, 0);
    CHECK(std::abs(int(corner[1]) - int(cbg[1])) < 3);
  }

  // ---- flipbook: every frame picks its cell; fractional frames blend with the next ----
  {
    const float want[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}};
    for (int fr = 0; fr < 4; ++fr) {
      ParticleFrame f = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(0, 0, 0, 1.f, 1, 1, 1, 1, 0.f, float(fr))}, 2, 2, 1);
      const auto img = render(&f, &st);  // keep the image alive while its pixels are read
      const uint8_t* c = pixel(img, 0.1f, 0.1f, 0);
      for (int k = 0; k < 3; ++k) {
        if (want[fr][k] > 0.5f) CHECK(c[k] > 150);
        else CHECK(c[k] < 60);
      }
    }
    ParticleFrame f = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(0, 0, 0, 1.f, 1, 1, 1, 1, 0.f, 0.5f)}, 2, 2, 1);  // half red, half green
    const auto img = render(&f, &st);
    const uint8_t* c = pixel(img, 0.1f, 0.1f, 0);
    CHECK(c[0] > 60 && c[1] > 60 && c[2] < 40 && std::abs(int(c[0]) - int(c[1])) < 40);
  }

  // ---- stretched billboards: along the velocity, width = size ----
  {
    // size 0.4, velocity 2 m/s along +x: length = 0.4 * 1 + 2 * 0.5 = 1.4 (so +-0.7 along x, +-0.2 across)
    ParticleFrame f = frame_of(ParticleBlend::Alpha, ParticleMode::Stretched, {particle(0, 0, 0, 0.4f, 1, 1, 1, 1, 0.f, 1.f, 2.f, 0.f, 0.f)}, 2, 2, 1);
    const auto px = render(&f, &st);
    CHECK(pixel(px, 0.6f, 0.f, 0)[1] > 150);
    const uint8_t* far_end = pixel(px, 0.85f, 0.f, 0);
    CHECK(std::abs(int(far_end[1]) - int(pixel(empty, 0.85f, 0.f, 0)[1])) < 3);
    const uint8_t* across = pixel(px, 0.f, 0.3f, 0);
    CHECK(std::abs(int(across[1]) - int(pixel(empty, 0.f, 0.3f, 0)[1])) < 3);
    CHECK(pixel(px, 0.f, 0.12f, 0)[1] > 150);
  }

  // ---- blend modes: sprite colour (1, 0, 0) with alpha 0.5, no texture (soft dot is bypassed by looking at the centre where its alpha is 1) ----
  {
    auto red_at_centre = [&](ParticleBlend b) {
      ParticleFrame f = frame_of(b, ParticleMode::Billboard, {particle(0, 0, 0, 2.f, 1, 0, 0, 0.5f)}, 1, 1, kNoAsset);
      return int(pixel(render(&f, &st), 0, 0, 0)[0]);
    };
    const int alpha = red_at_centre(ParticleBlend::Alpha), add = red_at_centre(ParticleBlend::Additive), pre = red_at_centre(ParticleBlend::Premultiplied);
    std::printf("blend modes, red channel at the centre: alpha %d, additive %d, premultiplied %d\n", alpha, add, pre);
    CHECK(pre > add && add > alpha);  // 1 + 0.5 bg, 0.5 + bg, 0.5 + 0.5 bg
  }

  // ---- soft particles and depth testing against an opaque wall ----
  {
    s.add_wall();
    const auto wall_only = render(nullptr, &st);
    auto quad = [&](float z, float soft) {
      ParticleFrame f = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(0, 0, z, 1.f, 1, 1, 1, 1, 0.f, 3.f)}, 2, 2, 1, soft);  // opaque yellow
      return render(&f, &st);
    };
    const float z = 0.5f;  // 0.45 m in front of the wall's front face
    const auto hard = quad(z, 0.f), soft = quad(z, 0.9f), behind = quad(-0.5f, 0.f);
    const uint8_t* w0 = pixel(wall_only, 0.f, 0.f, 0);
    const uint8_t* hd = pixel(hard, 0.f, 0.f, 0);
    const uint8_t* sf = pixel(soft, 0.f, 0.f, 0);
    const uint8_t* bh = pixel(behind, 0.f, 0.f, 0);
    std::printf("soft particles, blue channel over the wall: wall %d, hard %d, soft %d, behind the wall %d\n", w0[2], hd[2], sf[2], bh[2]);
    CHECK(hd[0] > 180 && hd[1] > 180);                          // the quad in front of the wall is drawn
    CHECK(std::abs(int(bh[0]) - int(w0[0])) < 3 && std::abs(int(bh[2]) - int(w0[2])) < 3);  // the quad behind it is depth-tested away
    CHECK(sf[0] > w0[0] + 10 && sf[0] < hd[0] - 10);             // faded: between the wall and the hard sprite
    // beyond the wall's edge there is no geometry behind the particle: the soft quad is as strong as the hard one
    ParticleFrame f1 = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(2.5f, 0, z, 1.f, 1, 1, 1, 1, 0.f, 3.f)}, 2, 2, 1, 0.9f);
    ParticleFrame f2 = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, {particle(2.5f, 0, z, 1.f, 1, 1, 1, 1, 0.f, 3.f)}, 2, 2, 1, 0.f);
    const auto a = render(&f1, &st), b = render(&f2, &st);
    const uint8_t* pa = pixel(a, 2.5f, 0, z);
    const uint8_t* pb = pixel(b, 2.5f, 0, z);
    CHECK(std::abs(int(pa[0]) - int(pb[0])) < 3 && pa[0] > 180);
  }

  // ---- lit particles: a sphere-shaped normal under the scene's lights ----
  {
    auto lit_frame = [&](bool lit, std::vector<ParticleInstance> inst, std::vector<ParticleLight> lights) {
      ParticleFrame f = frame_of(ParticleBlend::Alpha, ParticleMode::Billboard, std::move(inst), 2, 2, 1);
      f.batches[0].lit = lit;
      f.lights = std::move(lights);
      return f;
    };
    // an opaque red cell (frame 0), 2 m wide at the origin. The test scene's sun travels along -Z, straight at a camera-facing surface.
    const ParticleInstance red = particle(0, 0, 0.5f, 2.f, 0.2f, 0.2f, 0.2f, 1, 0.f, 0.f);  // in front of the wall that is still in the scene
    ParticleFrame unlit = lit_frame(false, {red}, {}), lit = lit_frame(true, {red}, {});
    const auto pu = render(&unlit, &st), pl = render(&lit, &st);
    const uint8_t* uc = pixel(pu, 0.f, 0.f, 0.5f);
    const uint8_t* ue = pixel(pu, 0.8f, 0.f, 0.5f);
    const uint8_t* lc = pixel(pl, 0.f, 0.f, 0.5f);
    const uint8_t* le = pixel(pl, 0.8f, 0.f, 0.5f);
    std::printf("lit particles, red channel: unlit centre %d edge %d; lit centre %d edge %d\n", uc[0], ue[0], lc[0], le[0]);
    CHECK(std::abs(int(uc[0]) - int(ue[0])) < 3);   // unlit sprites are flat
    CHECK(lc[0] > le[0] + 8);                         // the face towards the sun is brighter than the rim
    CHECK(lc[0] != uc[0]);                            // and shading changed the colour at all
    // a particle light on one side: that side of a lit particle is brighter than the other
    ParticleFrame side = lit_frame(true, {red}, {ParticleLight{{-3.f, 0.f, 1.5f}, 0.f, {60.f, 60.f, 60.f}}});
    const auto ps = render(&side, &st);
    CHECK(st.lights == 2);                            // the sun and the particle light
    const uint8_t* left = pixel(ps, -0.6f, 0.f, 0.5f);
    const uint8_t* right = pixel(ps, 0.6f, 0.f, 0.5f);
    std::printf("lit particle with a light on its left: left %d right %d\n", left[0], right[0]);
    CHECK(left[0] > right[0] + 8);
  }

  // ---- particle lights shine on scene geometry ----
  {
    s.add_lit_backdrop();
    const auto base = render(nullptr, &st);
    const uint32_t base_lights = st.lights;
    ParticleFrame f;
    f.lights.push_back(ParticleLight{{2.5f, 0.f, -2.f}, 0.f, {20.f, 20.f, 20.f}});  // 1 m in front of the backdrop, to the right of the wall
    const auto px = render(&f, &st);
    CHECK(st.lights == base_lights + 1);
    const uint8_t* near_lit = pixel(px, 2.5f, 0.f, -3.f);
    const uint8_t* far_lit = pixel(px, -2.8f, 0.f, -3.f);
    const uint8_t* near_base = pixel(base, 2.5f, 0.f, -3.f);
    const uint8_t* far_base = pixel(base, -2.8f, 0.f, -3.f);
    std::printf("particle light on a lit wall: near %d (was %d), far %d (was %d)\n", near_lit[0], near_base[0], far_lit[0], far_base[0]);
    CHECK(near_lit[0] > near_base[0] + 20);
    CHECK(far_lit[0] < near_lit[0]);
    CHECK(std::abs(int(far_lit[0]) - int(far_base[0])) < int(near_lit[0] - near_base[0]) / 2);  // the glow falls off with distance
  }

  // ---- mesh particles: a scene mesh drawn per particle, colour-tinted ----
  {
    const auto bg = render(nullptr, &st);
    auto mesh_frame = [&](float r, float g, float b, float a) {
      ParticleFrame f;
      ParticleMesh pm{};
      pm.mesh = 0;
      pm.material = 2;  // the lit white material (the wall's unlit grey would hide the tint against the wall)
      pm.color[0] = r; pm.color[1] = g; pm.color[2] = b; pm.color[3] = a;
      const float sz = 0.4f;  // the wall mesh is 3 x 3 x 0.1: scaled to 1.2 x 1.2 x 0.04
      pm.model[0] = pm.model[5] = pm.model[10] = sz;
      pm.model[12] = 0.f; pm.model[13] = 0.f; pm.model[14] = 1.f;
      pm.model[15] = 1.f;
      f.meshes.push_back(pm);
      return f;
    };
    ParticleFrame white = mesh_frame(1, 1, 1, 1), red = mesh_frame(1, 0.1f, 0.1f, 1), half = mesh_frame(1, 0.1f, 0.1f, 0.5f);
    const auto pw = render(&white, &st);
    CHECK(st.particles == 1);
    const auto pr = render(&red, &st);
    const auto ph = render(&half, &st);
    const uint8_t* w0 = pixel(pw, 0.f, 0.f, 1);
    const uint8_t* r0 = pixel(pr, 0.f, 0.f, 1);
    const uint8_t* h0 = pixel(ph, 0.f, 0.f, 1);
    const uint8_t* b0 = pixel(bg, 0.f, 0.f, 1);
    std::printf("mesh particle at the centre: white %d,%d,%d red-tinted %d,%d,%d half-transparent %d,%d,%d background %d,%d,%d\n", w0[0], w0[1], w0[2], r0[0], r0[1], r0[2],
                h0[0], h0[1], h0[2], b0[0], b0[1], b0[2]);
    CHECK(std::abs(int(w0[0]) - int(b0[0])) + std::abs(int(w0[1]) - int(b0[1])) > 20);  // the mesh is drawn
    CHECK(r0[0] > r0[1] + 20 && r0[0] > r0[2] + 20);                                      // tinted red
    const uint8_t* out = pixel(pw, 1.2f, 0.f, 1);
    CHECK(std::abs(int(out[0]) - int(pixel(bg, 1.2f, 0.f, 1)[0])) < 3);                    // outside its extent: untouched
    CHECK(h0[1] > std::min<int>(r0[1], b0[1]) && h0[1] != r0[1] && h0[1] != b0[1]);        // alpha 0.5 blends with what is behind it
  }
}

}  // namespace ignis
