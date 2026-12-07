#include "render/scene_view.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ignis {

namespace {
struct Plane { float n[3], d; };

// Gribb-Hartmann planes for clip depth [0,1]; row vectors of view_proj.
void frustum_planes(const Mat4& vp, Plane out[6]) {
  auto row = [&](int r, float o[4]) { for (int c = 0; c < 4; ++c) o[c] = vp.at(r, c); };
  float r0[4], r1[4], r2[4], r3[4];
  row(0, r0); row(1, r1); row(2, r2); row(3, r3);
  float p[6][4];
  for (int i = 0; i < 4; ++i) {
    p[0][i] = r3[i] + r0[i];  // left
    p[1][i] = r3[i] - r0[i];  // right
    p[2][i] = r3[i] + r1[i];  // bottom
    p[3][i] = r3[i] - r1[i];  // top
    p[4][i] = r2[i];          // near (depth >= 0)
    p[5][i] = r3[i] - r2[i];  // far
  }
  for (int i = 0; i < 6; ++i) out[i] = {{p[i][0], p[i][1], p[i][2]}, p[i][3]};
}

bool aabb_outside(const Plane planes[6], const float c[8][3]) {
  for (int i = 0; i < 6; ++i) {
    bool all_out = true;
    for (int k = 0; k < 8 && all_out; ++k)
      if (planes[i].n[0] * c[k][0] + planes[i].n[1] * c[k][1] + planes[i].n[2] * c[k][2] + planes[i].d >= 0) all_out = false;
    if (all_out) return true;
  }
  return false;
}
}  // namespace

bool view_from_camera(World& world, Entity camera, float aspect, ViewSpec* out) {
  if (!camera.valid() || !world.alive(camera) || !world.has<Camera>(camera) || !world.has<WorldMatrix>(camera)) return false;
  const Camera* cam = world.get<Camera>(camera);
  const WorldMatrix* cw = world.get<WorldMatrix>(camera);
  out->view = view_matrix(*cw);
  out->proj = projection_matrix(*cam, aspect);
  for (int i = 0; i < 3; ++i) out->position[i] = cw->m.at(i, 3);
  return true;
}

DrawList build_draw_list(World& world, const SceneAssets& assets, Entity camera, float aspect) {
  ViewSpec v;
  if (!view_from_camera(world, camera, aspect, &v)) return {};
  return build_draw_list(world, assets, v);
}

DrawList build_draw_list(World& world, const SceneAssets& assets, const ViewSpec& view) {
  DrawList out;
  out.has_camera = true;
  out.view = view.view;
  out.proj = view.proj;
  out.view_proj = view.proj * view.view;
  for (int i = 0; i < 3; ++i) out.camera_position[i] = view.position[i];
  Plane planes[6];
  frustum_planes(out.view_proj, planes);

  world.each<MeshRenderer, WorldMatrix>([&](Entity, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size()) return;
    const MeshData& mesh = assets.meshes[mr.mesh];
    for (uint32_t si = 0; si < mesh.submeshes.size(); ++si) {
      const SubMesh& sm = mesh.submeshes[si];
      uint32_t mat = mr.material != kNoAsset ? mr.material : sm.material;
      if (mat >= assets.materials.size()) continue;
      float corners[8][3];
      for (int k = 0; k < 8; ++k) {
        const float lx = (k & 1) ? sm.bmax[0] : sm.bmin[0], ly = (k & 2) ? sm.bmax[1] : sm.bmin[1], lz = (k & 4) ? sm.bmax[2] : sm.bmin[2];
        for (int a = 0; a < 3; ++a) corners[k][a] = wm.m.at(a, 0) * lx + wm.m.at(a, 1) * ly + wm.m.at(a, 2) * lz + wm.m.at(a, 3);
      }
      if (aabb_outside(planes, corners)) { ++out.culled; continue; }
      DrawItem it;
      it.mesh = mr.mesh;
      it.submesh = si;
      it.material = mat;
      it.model = wm.m;
      // depth of the object-space bounds centre along the view axis (-Z in view space)
      const float cx = (sm.bmin[0] + sm.bmax[0]) * 0.5f, cy = (sm.bmin[1] + sm.bmax[1]) * 0.5f, cz = (sm.bmin[2] + sm.bmax[2]) * 0.5f;
      float wp[3];
      for (int a = 0; a < 3; ++a) wp[a] = wm.m.at(a, 0) * cx + wm.m.at(a, 1) * cy + wm.m.at(a, 2) * cz + wm.m.at(a, 3);
      it.view_depth = -(out.view.at(2, 0) * wp[0] + out.view.at(2, 1) * wp[1] + out.view.at(2, 2) * wp[2] + out.view.at(2, 3));
      (assets.materials[mat].alpha == MaterialAlpha::Blend ? out.blend : out.opaque).push_back(it);
    }
  });
  std::stable_sort(out.opaque.begin(), out.opaque.end(), [](const DrawItem& a, const DrawItem& b) {
    return a.material != b.material ? a.material < b.material : a.view_depth < b.view_depth;
  });
  std::stable_sort(out.blend.begin(), out.blend.end(), [](const DrawItem& a, const DrawItem& b) { return a.view_depth > b.view_depth; });
  return out;
}

DrawConstants make_draw_constants(const DrawItem& item, uint32_t material) {
  DrawConstants c{};
  const Mat4& m = item.model;
  for (int col = 0; col < 4; ++col)
    for (int row = 0; row < 3; ++row) c.model[col * 3 + row] = m.at(row, col);
  // normal matrix = inverse transpose of the upper 3x3 (handles non-uniform scale); the inverse's transpose in
  // column-major storage is the cofactor matrix / det, which is what we write.
  const float a = m.at(0, 0), b = m.at(0, 1), cc = m.at(0, 2), d = m.at(1, 0), e = m.at(1, 1), f = m.at(1, 2), g = m.at(2, 0), h = m.at(2, 1), i = m.at(2, 2);
  const float A = e * i - f * h, B = f * g - d * i, C = d * h - e * g;
  const float det = a * A + b * B + cc * C;
  if (std::fabs(det) > 1e-20f) {
    const float id = 1.f / det;
    const float cof[3][3] = {{A, B, C}, {cc * h - b * i, a * i - cc * g, b * g - a * h}, {b * f - cc * e, cc * d - a * f, a * e - b * d}};
    // cof[r][c] is the cofactor of element (r,c); N = cof / det. Store column-major: column c = (N(0,c), N(1,c), N(2,c)).
    for (int col = 0; col < 3; ++col)
      for (int row = 0; row < 3; ++row) c.normal[col * 3 + row] = cof[row][col] * id;
  } else {
    c.normal[0] = c.normal[4] = c.normal[8] = 1;
  }
  c.material = material;
  return c;
}

// ---- lights ----------------------------------------------------------------------------------------------------------------------
static void normalize3(float v[3]) {
  const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (l > 1e-20f) for (int i = 0; i < 3; ++i) v[i] /= l;
}

std::vector<SceneLight> gather_lights(World& world, const Environment& env, bool want_shadows) {
  std::vector<SceneLight> out;
  world.each<Light, WorldMatrix>([&](Entity, Light& l, WorldMatrix& wm) {
    if (out.size() >= sceneblock::kMaxLights) return;
    SceneLight s;
    s.type = l.type > 2 ? 0 : l.type;
    for (int i = 0; i < 3; ++i) {
      s.position[i] = wm.m.at(i, 3);
      s.direction[i] = -wm.m.at(i, 2);
      s.radiance[i] = std::max(l.color[i], 0.f) * std::max(l.intensity, 0.f);
    }
    normalize3(s.direction);
    s.range = std::max(l.range, 0.f);
    if (s.type == uint32_t(LightType::Spot)) {
      const float outer = std::clamp(l.outer_cone, 0.01f, 1.5533f);
      const float inner = std::clamp(l.inner_cone, 0.f, outer - 0.001f);
      const float co = std::cos(outer), ci = std::cos(inner);
      s.spot_scale = 1.f / std::max(ci - co, 1e-4f);
      s.spot_offset = -co * s.spot_scale;
    }
    s.shadow = want_shadows && l.cast_shadows && s.type == uint32_t(LightType::Directional);
    out.push_back(s);
  });
  if (out.empty() && env.implicit_sun) {
    SceneLight s;
    const float to_light[3] = {0.4f, 0.8f, 0.5f};
    for (int i = 0; i < 3; ++i) s.direction[i] = -to_light[i];
    normalize3(s.direction);
    s.radiance[0] = 3.f; s.radiance[1] = 2.85f; s.radiance[2] = 2.55f;
    s.shadow = want_shadows;
    out.push_back(s);
  }
  return out;
}

std::vector<DrawItem> build_shadow_casters(World& world, const SceneAssets& assets) {
  std::vector<DrawItem> out;
  world.each<MeshRenderer, WorldMatrix>([&](Entity, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size()) return;
    const MeshData& mesh = assets.meshes[mr.mesh];
    for (uint32_t si = 0; si < mesh.submeshes.size(); ++si) {
      const uint32_t mat = mr.material != kNoAsset ? mr.material : mesh.submeshes[si].material;
      if (mat >= assets.materials.size() || assets.materials[mat].alpha == MaterialAlpha::Blend || assets.materials[mat].unlit) continue;
      DrawItem it;
      it.mesh = mr.mesh;
      it.submesh = si;
      it.material = mat;
      it.model = wm.m;
      out.push_back(it);
    }
  });
  return out;
}

bool compute_shadow_matrix(World& world, const SceneAssets& assets, const float travel[3], const float cam[3], Mat4* out) {
  float f[3] = {travel[0], travel[1], travel[2]};
  normalize3(f);
  const float up[3] = {std::fabs(f[1]) > 0.99f ? 1.f : 0.f, std::fabs(f[1]) > 0.99f ? 0.f : 1.f, 0.f};
  float r[3] = {f[1] * up[2] - f[2] * up[1], f[2] * up[0] - f[0] * up[2], f[0] * up[1] - f[1] * up[0]};
  normalize3(r);
  const float u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
  // light view: x = r, y = u, z = -f (looks down -Z)
  Mat4 view;
  const float* axes[3] = {r, u, nullptr};
  for (int c = 0; c < 3; ++c) {
    view.at(0, c) = r[c];
    view.at(1, c) = u[c];
    view.at(2, c) = -f[c];
  }
  (void)axes;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  bool any = false;
  world.each<MeshRenderer, WorldMatrix>([&](Entity, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size()) return;
    for (const SubMesh& sm : assets.meshes[mr.mesh].submeshes)
      for (int k = 0; k < 8; ++k) {
        const float p[3] = {(k & 1) ? sm.bmax[0] : sm.bmin[0], (k & 2) ? sm.bmax[1] : sm.bmin[1], (k & 4) ? sm.bmax[2] : sm.bmin[2]};
        float w[3], l[3];
        for (int a = 0; a < 3; ++a) w[a] = wm.m.at(a, 0) * p[0] + wm.m.at(a, 1) * p[1] + wm.m.at(a, 2) * p[2] + wm.m.at(a, 3);
        for (int a = 0; a < 3; ++a) l[a] = view.at(a, 0) * w[0] + view.at(a, 1) * w[1] + view.at(a, 2) * w[2];
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], l[a]); hi[a] = std::max(hi[a], l[a]); }
        any = true;
      }
  });
  if (!any) return false;
  // keep the map sharp: cover at most a box around the camera in the light's xy plane
  constexpr float kRange = 60.f;
  float lc[2];
  for (int a = 0; a < 2; ++a) lc[a] = view.at(a, 0) * cam[0] + view.at(a, 1) * cam[1] + view.at(a, 2) * cam[2];
  for (int a = 0; a < 2; ++a) {
    lo[a] = std::max(lo[a], lc[a] - kRange);
    hi[a] = std::min(hi[a], lc[a] + kRange);
    if (!(hi[a] > lo[a] + 0.01f)) { lo[a] = lc[a] - 1.f; hi[a] = lc[a] + 1.f; }
  }
  const float texel_x = (hi[0] - lo[0]) / float(sceneblock::kShadowMapSize), texel_y = (hi[1] - lo[1]) / float(sceneblock::kShadowMapSize);
  lo[0] = std::floor(lo[0] / texel_x) * texel_x;  // snap so the map does not shimmer when the camera moves
  lo[1] = std::floor(lo[1] / texel_y) * texel_y;
  hi[0] = lo[0] + texel_x * float(sceneblock::kShadowMapSize);
  hi[1] = lo[1] + texel_y * float(sceneblock::kShadowMapSize);
  const float pad = 2.f;
  const float n = -hi[2] - pad, fa = -lo[2] + pad;  // distances along the light direction
  Mat4 proj;
  proj.at(0, 0) = 2.f / (hi[0] - lo[0]);
  proj.at(0, 3) = -(hi[0] + lo[0]) / (hi[0] - lo[0]);
  proj.at(1, 1) = 2.f / (hi[1] - lo[1]);
  proj.at(1, 3) = -(hi[1] + lo[1]) / (hi[1] - lo[1]);
  proj.at(2, 2) = -1.f / (fa - n);
  proj.at(2, 3) = -n / (fa - n);
  *out = proj * view;
  return true;
}

void pack_scene_block(const SceneBlockInputs& in, const std::function<uint32_t(const MaterialData&, int)>& slot, std::vector<float>* out) {
  using namespace sceneblock;
  const size_t nmat = std::min<size_t>(in.assets->materials.size(), kMaxBlockMaterials);
  out->assign((kMaterials + nmat * kMaterialStride) * 4, 0.f);
  float* b = out->data();
  auto v4 = [&](uint32_t idx) { return b + size_t(idx) * 4; };
  auto put_u32 = [](float* dst, uint32_t v) { std::memcpy(dst, &v, 4); };
  std::memcpy(v4(kViewProj), in.list->view_proj.m, 64);
  for (int i = 0; i < 3; ++i) v4(kCamera)[i] = in.list->camera_position[i];
  const Environment& e = *in.env;
  for (int i = 0; i < 3; ++i) {
    v4(kEnvTop)[i] = e.sky_top[i] * e.intensity;
    v4(kEnvHorizon)[i] = e.sky_horizon[i] * e.intensity;
    v4(kEnvGround)[i] = e.ground[i] * e.intensity;
  }
  if (in.shadow) std::memcpy(v4(kShadowViewProj), in.shadow_view_proj.m, 64);
  put_u32(v4(kCounts) + 0, uint32_t(in.lights->size()));
  put_u32(v4(kCounts) + 1, in.shadow ? in.shadow_slot : ~0u);
  put_u32(v4(kCounts) + 2, in.shadow_light);
  float* sp = v4(kShadowParams);
  sp[0] = 1.f / float(kShadowMapSize);
  sp[1] = 0.0015f;  // depth bias (clip depth units)
  sp[2] = 0.03f;    // normal offset (world units)
  sp[3] = float(kShadowMapSize);
  for (size_t i = 0; i < in.lights->size() && i < kMaxLights; ++i) {
    const SceneLight& l = (*in.lights)[i];
    float* p = v4(kLights + uint32_t(i) * kLightStride);
    for (int k = 0; k < 3; ++k) {
      p[k] = l.position[k];
      p[4 + k] = l.direction[k];
      p[8 + k] = l.radiance[k];
    }
    p[3] = l.range;
    p[7] = float(l.type);
    p[12] = l.spot_scale;
    p[13] = l.spot_offset;
  }
  for (size_t i = 0; i < nmat; ++i) {
    const MaterialData& m = in.assets->materials[i];
    float* p = v4(kMaterials + uint32_t(i) * kMaterialStride);
    std::memcpy(p, m.base_color, 16);
    p[4] = m.emissive[0]; p[5] = m.emissive[1]; p[6] = m.emissive[2]; p[7] = m.normal_scale;
    p[8] = m.metallic; p[9] = m.roughness; p[10] = m.alpha_cutoff; p[11] = m.occlusion_strength;
    put_u32(p + 12, slot(m, m.texture));
    put_u32(p + 13, slot(m, m.mr_texture));
    put_u32(p + 14, slot(m, m.normal_texture));
    put_u32(p + 15, slot(m, m.occlusion_texture));
    put_u32(p + 16, slot(m, m.emissive_texture));
    const uint32_t flags = (m.alpha == MaterialAlpha::Mask ? kFlagAlphaMask : 0u) | (m.unlit ? kFlagUnlit : 0u) |
                           (m.normal_texture >= 0 ? kFlagNormalMap : 0u) | (uint32_t(m.wrap) << kFlagWrapShift);
    put_u32(p + 17, flags);
  }
}

}  // namespace ignis
