#include <cmath>
#include <cstdio>
#include <cstring>

#include "asset/scene_assets_gltf.h"
#include "check.h"
#include "render/scene_view.h"
using namespace ignis;

static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) < e; }

int main() {
  // ---- procedural meshes: winding is CCW seen from outside, normals match ----
  {
    MeshData box = make_box_mesh(1, 2, 3, 0);
    CHECK(box.vertices.size() == 24 && box.indices.size() == 36 && box.submeshes.size() == 1);
    for (size_t t = 0; t < box.indices.size(); t += 3) {
      const Vertex &a = box.vertices[box.indices[t]], &b = box.vertices[box.indices[t + 1]], &c = box.vertices[box.indices[t + 2]];
      float e1[3], e2[3], n[3];
      for (int k = 0; k < 3; ++k) { e1[k] = b.pos[k] - a.pos[k]; e2[k] = c.pos[k] - a.pos[k]; }
      n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
      const float dot = n[0] * a.normal[0] + n[1] * a.normal[1] + n[2] * a.normal[2];
      CHECK(dot > 0);                                              // geometric normal agrees with the vertex normal
      CHECK(a.pos[0] * a.normal[0] + a.pos[1] * a.normal[1] + a.pos[2] * a.normal[2] > 0);  // and points away from the centre
    }
    MeshData sp = make_sphere_mesh(2.f, 16, 3);
    CHECK(sp.vertices.size() == 9 * 17 && sp.submeshes[0].material == 3 && sp.indices.size() % 3 == 0);
    for (size_t t = 0; t < sp.indices.size(); t += 3) {
      const Vertex &a = sp.vertices[sp.indices[t]], &b = sp.vertices[sp.indices[t + 1]], &c = sp.vertices[sp.indices[t + 2]];
      float e1[3], e2[3], n[3];
      for (int k = 0; k < 3; ++k) { e1[k] = b.pos[k] - a.pos[k]; e2[k] = c.pos[k] - a.pos[k]; }
      n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
      const float cx = (a.pos[0] + b.pos[0] + c.pos[0]), cy = (a.pos[1] + b.pos[1] + c.pos[1]), cz = (a.pos[2] + b.pos[2] + c.pos[2]);
      CHECK(n[0] * cx + n[1] * cy + n[2] * cz > 0);  // faces wind CCW seen from outside, no degenerate triangles
      CHECK(near(std::sqrt(a.pos[0] * a.pos[0] + a.pos[1] * a.pos[1] + a.pos[2] * a.pos[2]), 2.f));
    }
    MeshData pl = make_plane_mesh(4, 4, 2, 0);
    for (size_t t = 0; t < 6; t += 3) {
      const Vertex &a = pl.vertices[pl.indices[t]], &b = pl.vertices[pl.indices[t + 1]], &c = pl.vertices[pl.indices[t + 2]];
      const float ny = (b.pos[2] - a.pos[2]) * (c.pos[0] - a.pos[0]) - (b.pos[0] - a.pos[0]) * (c.pos[2] - a.pos[2]);
      CHECK(ny > 0);
    }
  }
  // ---- mip chains ----
  {
    const uint8_t a[4] = {255, 255, 255, 255}, b[4] = {0, 0, 0, 255};
    TextureData t = make_checker_texture(8, 8, a, b);  // 1px cells
    CHECK(t.mips.size() == 4 && t.mip_width(3) == 1 && t.mips[3].size() == 4);
    // average of black and white in linear light is ~0.5 linear = ~188 sRGB, not 128
    CHECK(t.mips[1][0] > 180 && t.mips[1][0] < 195 && t.mips[3][0] > 180 && t.mips[3][0] < 195 && t.mips[3][3] == 255);
    uint8_t px[3 * 5 * 4];
    for (size_t i = 0; i < sizeof px; ++i) px[i] = uint8_t(i * 7);
    TextureData odd = make_texture(px, 3, 5, false);
    CHECK(odd.mips.size() == 3 && odd.mip_width(1) == 1 && odd.mip_height(1) == 2 && odd.mips[1].size() == 8 && odd.mips[2].size() == 4);
    CHECK(make_texture(nullptr, 0, 0, true).mips.empty());
  }
  // ---- draw list: culling, sorting, overrides ----
  {
    SceneAssets assets;
    assets.materials.resize(3);
    assets.materials[1].alpha = MaterialAlpha::Blend;
    assets.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 0));
    assets.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 1));
    World w;
    SceneAssets& A = assets;
    auto spawn = [&](float x, float y, float z, uint32_t mesh, uint32_t mat = kNoAsset) {
      Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
      return w.create(t, MeshRenderer{mesh, mat});
    };
    Transform ct; ct.position[2] = 10;  // looks down -Z
    Camera cam; cam.far_plane = 100;
    Entity camera = w.create(ct, cam);
    Entity far_box = spawn(0, 0, -20, 0), near_box = spawn(0, 0, 0, 0);
    spawn(100, 0, 0, 0);                  // far off to the right: culled
    spawn(0, 0, 50, 0);                   // behind the camera: culled
    spawn(0, 0, -200, 0);                 // beyond the far plane: culled
    Entity glass_far = spawn(0, 0, -5, 1), glass_near = spawn(0, 0, 5, 1);
    Entity overridden = spawn(0, 0, 2, 0, 2);
    spawn(0, 0, 0, 99);                   // bad mesh index: ignored
    spawn(0, 0, 0, 0, 77);                // bad material override: ignored
    propagate_transforms(w);
    DrawList dl = build_draw_list(w, A, camera, 16.f / 9.f);
    CHECK(dl.has_camera && dl.culled == 3);
    CHECK(dl.opaque.size() == 3 && dl.blend.size() == 2);
    // opaque: grouped by material (0 then 2), front-to-back inside a group
    CHECK(dl.opaque[0].material == 0 && dl.opaque[1].material == 0 && dl.opaque[2].material == 2);
    CHECK(dl.opaque[0].view_depth < dl.opaque[1].view_depth && near(dl.opaque[0].view_depth, 10) && near(dl.opaque[1].view_depth, 30));
    // blend: back-to-front
    CHECK(dl.blend[0].view_depth > dl.blend[1].view_depth && near(dl.blend[0].view_depth, 15) && near(dl.blend[1].view_depth, 5));
    (void)far_box; (void)near_box; (void)glass_far; (void)glass_near; (void)overridden;
    // no camera -> empty
    DrawList none = build_draw_list(w, A, Entity{}, 1.f);
    CHECK(!none.has_camera && none.opaque.empty());
    // the camera is in the list's matrices: a point at the origin projects inside the clip volume
    float v[4] = {0, 0, 0, 1}, clip[4] = {0, 0, 0, 0};
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) clip[r] += dl.view_proj.at(r, c) * v[c];
    CHECK(clip[3] > 0 && std::fabs(clip[0]) < clip[3] && clip[2] > 0 && clip[2] < clip[3]);
  }
  // ---- lights + shadow matrix ----
  {
    SceneAssets assets;
    assets.materials.resize(1);
    assets.meshes.push_back(make_box_mesh(1.f, 1.f, 1.f, 0));
    World w;
    Environment env;
    propagate_transforms(w);
    auto none = gather_lights(w, env, true);
    CHECK(none.size() == 1 && none[0].type == 0 && none[0].shadow && near(none[0].direction[1] < 0 ? 1.f : 0.f, 1.f));
    env.implicit_sun = false;
    CHECK(gather_lights(w, env, true).empty());
    Light spot; spot.type = uint32_t(LightType::Spot); spot.intensity = 2; spot.color[1] = 0.5f; spot.inner_cone = 0.2f; spot.outer_cone = 0.4f;
    Transform lt; lt.position[1] = 3;
    w.create(lt, spot);
    Light sun; sun.type = 0; sun.cast_shadows = 0;
    w.create(Transform{}, sun);
    Transform bt; bt.position[0] = 2;
    w.create(bt, MeshRenderer{0, kNoAsset});
    propagate_transforms(w);
    auto ls = gather_lights(w, env, true);
    CHECK(ls.size() == 2);
    const SceneLight& sp = ls[0].type == uint32_t(LightType::Spot) ? ls[0] : ls[1];
    CHECK(near(sp.position[1], 3) && near(sp.direction[2], -1) && near(sp.radiance[0], 2) && near(sp.radiance[1], 1) && sp.shadow);  // spots shadow by default
    CHECK(near(sp.spot_scale, 1.f / (std::cos(0.2f) - std::cos(0.4f)), 1e-2f));
    const SceneLight& dir = ls[0].type == 0 ? ls[0] : ls[1];
    CHECK(!dir.shadow);  // cast_shadows = 0
    CHECK(build_shadow_casters(w, assets).size() == 1);
    // cascades: three slices of the camera frustum, each fitted so slice points land inside the light's clip volume
    Transform ct; ct.position[1] = 2; ct.position[2] = 8;
    Camera camc; camc.far_plane = 200;
    Entity camera = w.create(ct, camc);
    propagate_transforms(w);
    ViewSpec vs;
    CHECK(view_from_camera(w, camera, 16.f / 9.f, &vs));
    const float down[3] = {0.2f, -1.f, 0.1f};
    ShadowSetup ss;
    CHECK(compute_cascades(w, assets, down, vs, 3, 60.f, &ss));
    CHECK(ss.tiles.size() == 3 && ss.cascades == 3 && ss.splits[0] < ss.splits[1] && ss.splits[1] < ss.splits[2] && near(ss.splits[2], 60.f, 1e-2f));
    for (size_t ci = 0; ci < 3; ++ci) {
      // a point on the view axis in the middle of the slice (camera looks down -Z from z = 8)
      const float d0 = ci ? ss.splits[ci - 1] : 0.1f, d1 = ss.splits[ci], dm = 0.5f * (d0 + d1);
      const float v[4] = {0, 2, 8 - dm, 1};
      float clip[4] = {0, 0, 0, 0};
      for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) clip[r] += ss.tiles[ci].view_proj.at(r, c) * v[c];
      CHECK(near(clip[3], 1.f) && std::fabs(clip[0]) < 1 && std::fabs(clip[1]) < 1 && clip[2] > 0 && clip[2] < 1);
      CHECK(ss.tiles[ci].perspective == 0 && ss.tiles[ci].texel > 0 && ss.tiles[ci].far_plane > ss.tiles[ci].near_plane);
      if (ci) CHECK(ss.tiles[ci].texel > ss.tiles[ci - 1].texel);  // farther cascades are coarser
    }
    // the box at x = 2 is a caster and survives culling against the first cascade; something far away does not
    const auto casters = build_shadow_casters(w, assets);
    CHECK(casters.size() == 1 && cull_casters(casters, assets, ss.tiles[0].view_proj).size() == 1);
    Mat4 behind = ss.tiles[0].view_proj;
    behind.at(0, 3) += 50.f;  // slide the clip volume away from the box
    CHECK(cull_casters(casters, assets, behind).empty());
    World empty;
    ShadowSetup none_setup;
    CHECK(!compute_cascades(empty, assets, down, vs, 3, 60.f, &none_setup));
    // build_shadow_setup: the sun (cast_shadows = 0 here) is skipped, the spot gets the next tile
    {
      std::vector<SceneLight> ls2 = gather_lights(w, env, true);
      ShadowSetup bs = build_shadow_setup(w, assets, ls2, vs, casters, true);
      CHECK(bs.sun_light < 0 && bs.spot_light >= 0 && bs.spot_tile == 0 && bs.tiles.size() == 1);
      // spot tile: a point 5 m down the axis projects to the centre, linear depth recovers 5 m
      const SceneLight& sl = ls2[size_t(bs.spot_light)];
      const float p[4] = {sl.position[0] + sl.direction[0] * 5.f, sl.position[1] + sl.direction[1] * 5.f, sl.position[2] + sl.direction[2] * 5.f, 1};
      float clip[4] = {0, 0, 0, 0};
      for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) clip[r] += bs.tiles[0].view_proj.at(r, c) * p[c];
      const float z = clip[2] / clip[3], n = bs.tiles[0].near_plane, f = bs.tiles[0].far_plane;
      CHECK(std::fabs(clip[0] / clip[3]) < 1e-3f && std::fabs(clip[1] / clip[3]) < 1e-3f && bs.tiles[0].perspective == 1);
      CHECK(near(n * f / (f - z * (f - n)), 5.f, 1e-2f));
      ShadowSetup off = build_shadow_setup(w, assets, ls2, vs, casters, false);
      CHECK(off.empty());
    }
  }
  // ---- point light shadow cube: six face tiles with the right orientation, depth range and atlas rects ----
  {
    SceneAssets assets;
    assets.materials.resize(1);
    assets.meshes.push_back(make_box_mesh(1.f, 1.f, 1.f, 0));
    World w;
    Light pl; pl.type = uint32_t(LightType::Point); pl.range = 30.f;
    Transform lt; lt.position[0] = 1; lt.position[1] = 2; lt.position[2] = 3;
    w.create(lt, pl);
    w.create(Transform{}, MeshRenderer{0, kNoAsset});
    Transform ct; ct.position[2] = 10;
    Entity camera = w.create(ct, Camera{});
    propagate_transforms(w);
    ViewSpec vs;
    CHECK(view_from_camera(w, camera, 1.f, &vs));
    Environment env;
    env.implicit_sun = false;
    auto ls = gather_lights(w, env, true);
    CHECK(ls.size() == 1 && ls[0].shadow);
    auto casters = build_shadow_casters(w, assets);
    ShadowSetup ss = build_shadow_setup(w, assets, ls, vs, casters, true);
    CHECK(ss.sun_light < 0 && ss.spot_light < 0 && ss.point_light == 0 && ss.point_tile == 0 && ss.tiles.size() == 6);
    static const float dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (int f = 0; f < 6; ++f) {
      const ShadowTile& t = ss.tiles[size_t(f)];
      CHECK(t.rect[2] == sceneblock::kPointTileSize && t.rect[0] == uint32_t(f) * sceneblock::kPointTileSize && t.rect[1] == sceneblock::kShadowTileSize);
      // a point 5 m from the light along the face axis lands in the middle of the face with a linear depth of 5
      const float p[4] = {1 + dirs[f][0] * 5.f, 2 + dirs[f][1] * 5.f, 3 + dirs[f][2] * 5.f, 1};
      float clip[4] = {0, 0, 0, 0};
      for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) clip[r] += t.view_proj.at(r, c) * p[c];
      const float z = clip[2] / clip[3];
      CHECK(std::fabs(clip[0] / clip[3]) < 1e-3f && std::fabs(clip[1] / clip[3]) < 1e-3f && z > 0 && z < 1);
      CHECK(near(t.near_plane * t.far_plane / (t.far_plane - z * (t.far_plane - t.near_plane)), 5.f, 1e-2f));
    }
    // the atlas fits every tile
    for (const ShadowTile& t : ss.tiles) CHECK(t.rect[0] + t.rect[2] <= sceneblock::kShadowAtlasW && t.rect[1] + t.rect[2] <= sceneblock::kShadowAtlasH);
    // packing: the light carries its first tile and the block names the point light
    SceneBlockInputs in;
    DrawList dl;
    in.list = &dl; in.assets = &assets; in.lights = &ls; in.env = &env; in.shadow = &ss; in.shadow_slot = 9;
    std::vector<float> block;
    pack_scene_block(in, [](const MaterialData&, int) { return 0u; }, &block);
    uint32_t pl_idx, slot;
    std::memcpy(&pl_idx, &block[(sceneblock::kCascadeSplits) * 4 + 3], 4);
    std::memcpy(&slot, &block[sceneblock::kCounts * 4 + 1], 4);
    CHECK(pl_idx == 0 && slot == 9 && near(block[(sceneblock::kLights) * 4 + 14], 0.f) && near(block[(sceneblock::kTileRects + 5) * 4], 5.f * 512));
  }
  // ---- environment map: prefilter, SH, half floats ----
  {
    CHECK(half_to_float(float_to_half(1.f)) == 1.f && half_to_float(float_to_half(-2.5f)) == -2.5f && half_to_float(float_to_half(0.f)) == 0.f);
    CHECK(near(half_to_float(float_to_half(0.1f)), 0.1f, 1e-3f) && half_to_float(float_to_half(1e9f)) == 65504.f);
    float d[3], u, v;
    for (float uu : {0.1f, 0.5f, 0.75f, 0.93f}) {
      equirect_to_dir(uu, 0.3f, d);
      dir_to_equirect(d, &u, &v);
      CHECK(near(u, uu, 1e-4f) && near(v, 0.3f, 1e-4f) && near(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), 1.f));
    }
    const float fwd[3] = {0, 0, -1}, px[3] = {1, 0, 0};
    dir_to_equirect(fwd, &u, &v); CHECK(near(u, 0.5f) && near(v, 0.5f));
    dir_to_equirect(px, &u, &v); CHECK(near(u, 0.75f));
    // uniform radiance L: irradiance/pi is L in every direction and every roughness level stays L
    const float L[3] = {0.5f, 1.f, 2.f};
    std::vector<float> flat = make_gradient_equirect(128, L, L, L);
    auto env = make_environment_map(flat.data(), 128, 64, "flat");
    CHECK(env->mips() >= 5 && env->texture.half_float && env->texture.mips[0].size() == 128 * 64 * 8);
    const float dirs[3][3] = {{0, 1, 0}, {1, 0, 0}, {0, -0.6f, 0.8f}};
    for (auto& n : dirs) {
      float e[3];
      eval_sh_irradiance(*env, n, e);
      CHECK(near(e[0], 0.5f, 0.02f) && near(e[1], 1.f, 0.04f) && near(e[2], 2.f, 0.08f));
    }
    for (uint32_t m = 0; m < env->mips(); ++m) {
      const auto* hp = reinterpret_cast<const uint16_t*>(env->texture.mips[m].data());
      const size_t mid = (size_t(env->texture.mip_height(m) / 2) * env->texture.mip_width(m) + env->texture.mip_width(m) / 2) * 4;
      CHECK(near(half_to_float(hp[mid]), 0.5f, 0.02f) && near(half_to_float(hp[mid + 2]), 2.f, 0.08f));
    }
    CHECK(env->id != 0 && make_environment_map(flat.data(), 128, 64, "b")->id != env->id);
    // a sun: diffuse irradiance is larger facing the sun than away from it, and a rough mip spreads the peak out
    const float dark[3] = {0.05f, 0.05f, 0.05f}, sun_dir[3] = {1, 0.5f, 0}, sun_rad[3] = {200, 200, 200};
    std::vector<float> sunpx = make_gradient_equirect(256, dark, dark, dark, sun_dir, sun_rad, 0.998f);
    auto senv = make_environment_map(sunpx.data(), 256, 128, "sun");
    const float toward[3] = {0.894f, 0.447f, 0}, away[3] = {-0.894f, -0.447f, 0};
    float et[3], ea[3];
    eval_sh_irradiance(*senv, toward, et);
    eval_sh_irradiance(*senv, away, ea);
    CHECK(et[0] > 4.f * ea[0] && et[0] > 0.3f);
    auto peak = [&](uint32_t m) {
      float best = 0;
      const auto* hp = reinterpret_cast<const uint16_t*>(senv->texture.mips[m].data());
      for (size_t i = 0; i < senv->texture.mips[m].size() / 8; ++i) best = std::max(best, half_to_float(hp[i * 4]));
      return best;
    }; 
    CHECK(peak(0) > 100.f && peak(3) < peak(0) * 0.5f && peak(5) < peak(3));
  }
  // ---- draw constants: normal matrix with non-uniform scale, flags ----
  {
    SceneAssets assets;
    assets.materials.resize(1);
    assets.materials[0].alpha = MaterialAlpha::Mask;
    assets.materials[0].wrap = WrapMode::Mirror;
    assets.materials[0].unlit = true;
    assets.materials[0].alpha_cutoff = 0.25f;
    DrawList dl;
    DrawItem it;
    Transform t; t.scale[0] = 2; t.scale[1] = 1; t.scale[2] = 4;
    it.model = compose(t);
    it.model.at(0, 3) = 5; it.model.at(1, 3) = 6; it.model.at(2, 3) = 7;
    DrawConstants c = make_draw_constants(it, 7);
    CHECK(c.material == 7 && near(c.model[0], 2) && near(c.model[4], 1) && near(c.model[8], 4));
    CHECK(near(c.model[9], 5) && near(c.model[10], 6) && near(c.model[11], 7));
    // the scene block carries the material: cutoff, flags (alpha mask + unlit + wrap mirror) and a valid texture slot
    {
      DrawList list;
      std::vector<SceneLight> lights;
      Environment env;
      SceneBlockInputs in;
      in.list = &list; in.assets = &assets; in.lights = &lights; in.env = &env;
      std::vector<float> block;
      pack_scene_block(in, [](const MaterialData&, int t) { return uint32_t(t < 0 ? 99 : t); }, &block);
      CHECK(block.size() == (sceneblock::kMaterials + sceneblock::kMaterialStride) * 4);
      const float* m = block.data() + sceneblock::kMaterials * 4;
      uint32_t flags, slot;
      std::memcpy(&flags, m + 17, 4);
      std::memcpy(&slot, m + 12, 4);
      CHECK(near(m[10], 0.25f) && slot == 99);
      CHECK((flags & sceneblock::kFlagAlphaMask) && (flags & sceneblock::kFlagUnlit) && !(flags & sceneblock::kFlagNormalMap) &&
            ((flags >> sceneblock::kFlagWrapShift) & 3) == 2);
    }
    // inverse transpose of diag(2,1,4) = diag(0.5,1,0.25)
    CHECK(near(c.normal[0], 0.5f) && near(c.normal[4], 1.f) && near(c.normal[8], 0.25f) && near(c.normal[1], 0) && near(c.normal[3], 0));
    // rotation: normal matrix of a pure rotation is the rotation itself
    Transform r; r.rotation[2] = std::sin(0.4f); r.rotation[3] = std::cos(0.4f);
    it.model = compose(r);
    c = make_draw_constants(it, 0);
    for (int col = 0; col < 3; ++col) for (int row = 0; row < 3; ++row) CHECK(near(c.normal[col * 3 + row], it.model.at(row, col)));
  }
  // ---- glTF append: offsets, default material, broken image ----
  {
    gltf::Asset ga;
    gltf::Material gm; gm.base_color[0] = 0.5f; gm.alpha_mode = gltf::AlphaMode::Blend; gm.base_color_tex.texture = 0;
    ga.materials.push_back(gm);
    ga.images.push_back({"bad", "image/png", {1, 2, 3}});
    ga.textures.push_back({0, -1});
    gltf::Mesh mesh;
    gltf::Primitive p;
    p.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    p.normals = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    p.uv0 = {0, 0, 1, 0, 0, 1};
    p.indices = {0, 1, 2};
    p.material = 0;
    mesh.primitives.push_back(p);
    p.material = -1;
    mesh.primitives.push_back(p);
    gltf::Primitive empty;  // skipped
    mesh.primitives.push_back(empty);
    ga.meshes.push_back(mesh);
    SceneAssets out;
    out.meshes.push_back(make_box_mesh(1, 1, 1, 0));
    out.materials.resize(2);
    std::vector<std::string> warnings;
    GltfAppend base = append_gltf(out, ga, &warnings);
    CHECK(base.mesh_base == 1 && base.material_base == 2 && out.meshes.size() == 2 && out.materials.size() == 4);
    CHECK(out.meshes[1].submeshes.size() == 2 && out.meshes[1].vertices.size() == 6 && out.meshes[1].indices.size() == 6);
    CHECK(out.meshes[1].submeshes[0].material == 2 && out.meshes[1].submeshes[1].material == 3);
    CHECK(out.meshes[1].submeshes[1].base_vertex == 3 && out.meshes[1].submeshes[1].first_index == 3);
    CHECK(out.materials[2].alpha == MaterialAlpha::Blend && out.materials[2].texture == -1 && warnings.size() == 1);
    CHECK(near(out.meshes[1].submeshes[0].bmax[0], 1) && near(out.meshes[1].submeshes[0].bmin[2], 0));
  }
  std::puts("scene_view OK");
}
