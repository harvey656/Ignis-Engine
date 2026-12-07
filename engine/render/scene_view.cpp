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

DrawConstants make_draw_constants(const DrawList& list, const DrawItem& item, const MaterialData& mat, uint32_t texture_slot) {
  DrawConstants c{};
  const Mat4 mvp = list.view_proj * item.model;
  std::memcpy(c.mvp, mvp.m, sizeof c.mvp);
  std::memcpy(c.color, mat.base_color, sizeof c.color);
  // normal matrix = inverse transpose of the upper 3x3 (handles non-uniform scale); the inverse's transpose in
  // column-major storage is the cofactor matrix / det, which is what we write.
  const Mat4& m = item.model;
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
  c.texture = texture_slot;
  c.flags = (mat.alpha == MaterialAlpha::Mask ? kDrawAlphaMask : 0u) | (mat.unlit ? kDrawUnlit : 0u) |
            (uint32_t(mat.wrap) << kDrawWrapShift);
  c.cutoff = mat.alpha_cutoff;
  return c;
}

}  // namespace ignis
