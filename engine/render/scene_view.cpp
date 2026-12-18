#include "render/scene_view.h"
#include "render/particle_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>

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

void frustum_planes_normalized(const Mat4& vp, float out[6][4]) {
  Plane pl[6];
  frustum_planes(vp, pl);
  for (int i = 0; i < 6; ++i) {
    const float l = std::sqrt(pl[i].n[0] * pl[i].n[0] + pl[i].n[1] * pl[i].n[1] + pl[i].n[2] * pl[i].n[2]);
    const float k = l > 1e-20f ? 1.f / l : 1.f;
    out[i][0] = pl[i].n[0] * k; out[i][1] = pl[i].n[1] * k; out[i][2] = pl[i].n[2] * k; out[i][3] = pl[i].d * k;
  }
}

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

float screen_size(const MeshData& mesh, const Mat4& model, const ViewSpec& view) {
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  for (const SubMesh& sm : mesh.submeshes)
    for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], sm.bmin[a]); hi[a] = std::max(hi[a], sm.bmax[a]); }
  if (lo[0] > hi[0]) return 0.f;
  float c[3], r2 = 0.f;
  for (int a = 0; a < 3; ++a) { c[a] = (lo[a] + hi[a]) * 0.5f; r2 += (hi[a] - lo[a]) * (hi[a] - lo[a]) * 0.25f; }
  float scale = 0.f;   // largest axis scale of the model matrix
  for (int col = 0; col < 3; ++col) {
    const float l2 = model.at(0, col) * model.at(0, col) + model.at(1, col) * model.at(1, col) + model.at(2, col) * model.at(2, col);
    scale = std::max(scale, std::sqrt(l2));
  }
  const float r = std::sqrt(r2) * scale;
  float wc[3];
  for (int a = 0; a < 3; ++a) wc[a] = model.at(a, 0) * c[0] + model.at(a, 1) * c[1] + model.at(a, 2) * c[2] + model.at(a, 3);
  const float p11 = std::fabs(view.proj.at(1, 1));
  if (std::fabs(view.proj.at(3, 3)) > 0.5f) return 2.f * r * p11 * 0.5f;   // orthographic: NDC height 2 = the whole viewport
  float d2 = 0.f;
  for (int a = 0; a < 3; ++a) d2 += (wc[a] - view.position[a]) * (wc[a] - view.position[a]);
  const float d = std::sqrt(d2);
  if (d <= r) return 1e30f;   // the camera is inside the bounds
  return r * p11 / d;         // diameter 2r projects to 2r * p11 / d of NDC height 2
}

uint32_t view_lod(const MeshData& mesh, const SubMesh& sm, float screen, const ViewSpec& view) {
  if (sm.lod_count == 0) return 0;
  if (view.force_lod >= 0) return std::min(uint32_t(view.force_lod), sm.lod_count);
  return pick_lod(mesh, sm, screen * view.lod_scale);
}

DrawList build_draw_list(World& world, const SceneAssets& assets, const ViewSpec& view, const SkinPalette* palette) {
  DrawList out;
  out.has_camera = true;
  out.view = view.view;
  out.proj = view.proj;
  out.view_proj = view.proj * view.view;
  for (int i = 0; i < 3; ++i) out.camera_position[i] = view.position[i];
  Plane planes[6];
  frustum_planes(out.view_proj, planes);

  world.each<MeshRenderer, WorldMatrix>([&](Entity ent, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size() || world.has<EditorHidden>(ent)) return;
    const MeshData& mesh = assets.meshes[mr.mesh];
    const float screen = mesh.lods.empty() ? 0.f : screen_size(mesh, wm.m, view);
    for (uint32_t si = 0; si < mesh.submeshes.size(); ++si) {
      const SubMesh& sm = mesh.submeshes[si];
      uint32_t mat = mr.material != kNoAsset ? mr.material : sm.material;
      if (mat >= assets.materials.size()) continue;
      float corners[8][3];
      for (int k = 0; k < 8; ++k) {
        const float lx = (k & 1) ? sm.bmax[0] : sm.bmin[0], ly = (k & 2) ? sm.bmax[1] : sm.bmin[1], lz = (k & 4) ? sm.bmax[2] : sm.bmin[2];
        for (int a = 0; a < 3; ++a) corners[k][a] = wm.m.at(a, 0) * lx + wm.m.at(a, 1) * ly + wm.m.at(a, 2) * lz + wm.m.at(a, 3);
      }
      DrawItem it;
      if (sm.skinned && palette) {  // skinned geometry leaves its bind-pose bounds: always drawn
        if (const SkinRef* sr = world.get<SkinRef>(ent); sr && sr->skin < palette->offset.size()) it.skin_offset = palette->offset[sr->skin];
      }
      if (it.skin_offset == ~0u && aabb_outside(planes, corners)) { ++out.culled; continue; }
      it.mesh = mr.mesh;
      it.submesh = si;
      it.lod = view_lod(mesh, sm, screen, view);
      it.material = mat;
      it.model = wm.m;
      it.prev_model = wm.m;
      it.key = (uint64_t(ent.generation) << 32 | ent.index) + 1;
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

void append_particle_meshes(DrawList* list, const SceneAssets& assets, const ParticleFrame& frame, std::vector<MaterialData>* extra) {
  if (frame.meshes.empty() || !list->has_camera) return;
  Plane planes[6];
  frustum_planes(list->view_proj, planes);
  std::map<std::array<uint32_t, 5>, uint32_t> tinted;  // (material, quantised colour) -> index of the tinted copy
  auto material_for = [&](uint32_t base, const float color[4]) -> uint32_t {
    uint32_t q[4];
    bool white = true;
    for (int i = 0; i < 4; ++i) {
      q[i] = uint32_t(std::clamp(color[i], 0.f, 8.f) * 32.f + 0.5f);
      white = white && q[i] == 32u;
    }
    if (white) return base;
    const std::array<uint32_t, 5> key = {base, q[0], q[1], q[2], q[3]};
    if (auto it = tinted.find(key); it != tinted.end()) return it->second;
    const size_t total = assets.materials.size() + extra->size();
    if (total >= sceneblock::kMaxBlockMaterials) return base;  // out of block space: draw untinted
    MaterialData m = assets.materials[base];
    for (int i = 0; i < 4; ++i) m.base_color[i] *= float(q[i]) / 32.f;
    if (q[3] < 32u && m.alpha == MaterialAlpha::Opaque) m.alpha = MaterialAlpha::Blend;
    const uint32_t idx = uint32_t(total);
    extra->push_back(m);
    tinted[key] = idx;
    return idx;
  };
  for (const ParticleMesh& pm : frame.meshes) {
    if (pm.mesh >= assets.meshes.size()) continue;
    const MeshData& mesh = assets.meshes[pm.mesh];
    Mat4 model;
    std::memcpy(model.m, pm.model, sizeof model.m);
    for (uint32_t si = 0; si < mesh.submeshes.size(); ++si) {
      const SubMesh& sm = mesh.submeshes[si];
      const uint32_t base = pm.material != kNoAsset ? pm.material : sm.material;
      if (base >= assets.materials.size()) continue;
      float corners[8][3];
      for (int k = 0; k < 8; ++k) {
        const float lx = (k & 1) ? sm.bmax[0] : sm.bmin[0], ly = (k & 2) ? sm.bmax[1] : sm.bmin[1], lz = (k & 4) ? sm.bmax[2] : sm.bmin[2];
        for (int a = 0; a < 3; ++a) corners[k][a] = model.at(a, 0) * lx + model.at(a, 1) * ly + model.at(a, 2) * lz + model.at(a, 3);
      }
      if (aabb_outside(planes, corners)) { ++list->culled; continue; }
      DrawItem it;
      it.mesh = pm.mesh;
      it.submesh = si;
      it.material = material_for(base, pm.color);
      it.model = model;
      it.prev_model = model;
      const float cx = (sm.bmin[0] + sm.bmax[0]) * 0.5f, cy = (sm.bmin[1] + sm.bmax[1]) * 0.5f, cz = (sm.bmin[2] + sm.bmax[2]) * 0.5f;
      float wp[3];
      for (int a = 0; a < 3; ++a) wp[a] = model.at(a, 0) * cx + model.at(a, 1) * cy + model.at(a, 2) * cz + model.at(a, 3);
      it.view_depth = -(list->view.at(2, 0) * wp[0] + list->view.at(2, 1) * wp[1] + list->view.at(2, 2) * wp[2] + list->view.at(2, 3));
      const MaterialData& mat = it.material < assets.materials.size() ? assets.materials[it.material] : (*extra)[it.material - assets.materials.size()];
      (mat.alpha == MaterialAlpha::Blend ? list->blend : list->opaque).push_back(it);
    }
  }
  std::stable_sort(list->blend.begin(), list->blend.end(), [](const DrawItem& a, const DrawItem& b) { return a.view_depth > b.view_depth; });
}

void append_particle_lights(std::vector<SceneLight>* lights, const ParticleFrame& frame) {
  for (const ParticleLight& pl : frame.lights) {
    if (lights->size() >= sceneblock::kMaxLights) break;
    SceneLight l;
    l.type = uint32_t(LightType::Point);
    for (int i = 0; i < 3; ++i) {
      l.position[i] = pl.position[i];
      l.radiance[i] = pl.radiance[i];
    }
    l.range = pl.range;
    lights->push_back(l);
  }
}

SkinPalette build_skin_palette(World& world, const SceneAssets& assets) {
  SkinPalette pal;
  pal.offset.assign(assets.skins.size(), ~0u);
  pal.joints.assign(assets.skins.size(), 0);
  std::vector<uint8_t> used(assets.skins.size(), 0);
  world.each<SkinRef>([&](Entity, SkinRef& sr) { if (sr.skin < used.size()) used[sr.skin] = 1; });
  for (size_t i = 0; i < assets.skins.size(); ++i) {
    if (!used[i]) continue;
    const SkinInstance& si = assets.skins[i];
    pal.offset[i] = uint32_t(pal.data.size() / 4);
    pal.joints[i] = uint32_t(si.joints.size());
    for (size_t j = 0; j < si.joints.size(); ++j) {
      Mat4 m = si.inverse_bind[j];
      if (si.joints[j].valid() && world.alive(si.joints[j]))
        if (const WorldMatrix* wm = world.get<WorldMatrix>(si.joints[j])) m = wm->m * si.inverse_bind[j];
      for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) pal.data.push_back(m.at(r, c));
    }
  }
  pal.prev = pal.data;
  return pal;
}

void MotionHistory::apply(DrawList* list, SkinPalette* palette) {
  if (palette) {
    std::unordered_map<uint32_t, std::vector<float>> next;
    for (size_t i = 0; i < palette->offset.size(); ++i) {
      if (palette->offset[i] == ~0u) continue;
      const size_t first = size_t(palette->offset[i]) * 4, n = size_t(palette->joints[i]) * 12;
      auto f = prev_skin_.find(uint32_t(i));
      if (f != prev_skin_.end() && f->second.size() == n) std::copy(f->second.begin(), f->second.end(), palette->prev.begin() + std::ptrdiff_t(first));
      next[uint32_t(i)] = std::vector<float>(palette->data.begin() + std::ptrdiff_t(first), palette->data.begin() + std::ptrdiff_t(first + n));
    }
    prev_skin_ = std::move(next);
  } else {
    prev_skin_.clear();
  }
  std::unordered_map<uint64_t, Mat4> next;
  for (auto* items : {&list->opaque, &list->blend})
    for (DrawItem& it : *items) {
      if (it.key == 0) continue;
      auto f = prev_.find(it.key);
      if (f != prev_.end()) it.prev_model = f->second;
      next[it.key] = it.model;
    }
  prev_ = std::move(next);
}

PrepassConstants make_prepass_constants(const DrawItem& item, uint32_t material) {
  PrepassConstants c{};
  for (int col = 0; col < 4; ++col)
    for (int row = 0; row < 3; ++row) {
      c.model[col * 3 + row] = item.model.at(row, col);
      c.prev_model[col * 3 + row] = item.prev_model.at(row, col);
    }
  c.material = material;
  c.skin = item.skin_offset;
  return c;
}

DrawConstants make_draw_constants(const DrawItem& item, uint32_t material, uint32_t tile) {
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
  c.tile = tile;
  c.aux = ~0u;
  return c;
}

// ---- lights ----------------------------------------------------------------------------------------------------------------------
static void normalize3(float v[3]) {
  const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (l > 1e-20f) for (int i = 0; i < 3; ++i) v[i] /= l;
}
static float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void cross3(const float a[3], const float b[3], float o[3]) {
  o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0];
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
      const float outer = std::clamp(l.outer_cone, 0.01f, 1.3f);
      const float inner = std::clamp(l.inner_cone, 0.f, outer - 0.001f);
      const float co = std::cos(outer), ci = std::cos(inner);
      s.outer_cone = outer;
      s.spot_scale = 1.f / std::max(ci - co, 1e-4f);
      s.spot_offset = -co * s.spot_scale;
    }
    s.shadow = want_shadows && l.cast_shadows;
    out.push_back(s);
  });
  if (out.empty() && env.implicit_sun) {
    SceneLight s;
    const float to_light[3] = {0.4f, 0.8f, 0.5f};
    for (int i = 0; i < 3; ++i) s.direction[i] = -to_light[i];
    normalize3(s.direction);
    s.radiance[0] = 3.f; s.radiance[1] = 2.85f; s.radiance[2] = 2.55f;
    if (env.sun_override_set) {
      for (int i = 0; i < 3; ++i) { s.direction[i] = env.sun_override_dir[i]; s.radiance[i] = env.sun_override_radiance[i]; }
      normalize3(s.direction);
    }
    s.shadow = want_shadows;
    out.push_back(s);
  }
  return out;
}

std::vector<DrawItem> build_shadow_casters(World& world, const SceneAssets& assets, const SkinPalette* palette, const ViewSpec* lod_view) {
  std::vector<DrawItem> out;
  world.each<MeshRenderer, WorldMatrix>([&](Entity ent, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size() || world.has<EditorHidden>(ent)) return;
    const MeshData& mesh = assets.meshes[mr.mesh];
    const float screen = lod_view && !mesh.lods.empty() ? screen_size(mesh, wm.m, *lod_view) : 0.f;
    for (uint32_t si = 0; si < mesh.submeshes.size(); ++si) {
      const uint32_t mat = mr.material != kNoAsset ? mr.material : mesh.submeshes[si].material;
      if (mat >= assets.materials.size() || assets.materials[mat].alpha == MaterialAlpha::Blend || assets.materials[mat].unlit) continue;
      DrawItem it;
      it.mesh = mr.mesh;
      it.submesh = si;
      if (lod_view) it.lod = view_lod(mesh, mesh.submeshes[si], screen, *lod_view);
      it.material = mat;
      it.model = wm.m;
      if (mesh.submeshes[si].skinned && palette)
        if (const SkinRef* sr = world.get<SkinRef>(ent); sr && sr->skin < palette->offset.size()) it.skin_offset = palette->offset[sr->skin];
      out.push_back(it);
    }
  });
  return out;
}

static void world_corners(const DrawItem& it, const SubMesh& sm, float c[8][3]) {
  for (int k = 0; k < 8; ++k) {
    const float p[3] = {(k & 1) ? sm.bmax[0] : sm.bmin[0], (k & 2) ? sm.bmax[1] : sm.bmin[1], (k & 4) ? sm.bmax[2] : sm.bmin[2]};
    for (int a = 0; a < 3; ++a) c[k][a] = it.model.at(a, 0) * p[0] + it.model.at(a, 1) * p[1] + it.model.at(a, 2) * p[2] + it.model.at(a, 3);
  }
}

std::vector<DrawItem> cull_casters(const std::vector<DrawItem>& casters, const SceneAssets& assets, const Mat4& vp) {
  Plane planes[6];
  frustum_planes(vp, planes);
  std::vector<DrawItem> out;
  for (const DrawItem& it : casters) {
    if (it.mesh >= assets.meshes.size() || it.submesh >= assets.meshes[it.mesh].submeshes.size()) continue;
    if (it.skin_offset != ~0u) { out.push_back(it); continue; }  // skinned: bounds unknown
    float c[8][3];
    world_corners(it, assets.meshes[it.mesh].submeshes[it.submesh], c);
    if (!aabb_outside(planes, c)) out.push_back(it);
  }
  return out;
}

// Light basis: view = rotation with rows (r, u, -f) + translation; returns the rotation only (translation set by callers).
static Mat4 light_rotation(const float f[3]) {
  const float up[3] = {std::fabs(f[1]) > 0.99f ? 1.f : 0.f, std::fabs(f[1]) > 0.99f ? 0.f : 1.f, 0.f};
  float r[3], u[3];
  cross3(f, up, r);
  normalize3(r);
  cross3(r, f, u);
  Mat4 view;
  for (int c = 0; c < 3; ++c) {
    view.at(0, c) = r[c];
    view.at(1, c) = u[c];
    view.at(2, c) = -f[c];
  }
  return view;
}

static bool unproject(const Mat4& inv, float x, float y, float z, float out[3]) {
  float v[4] = {x, y, z, 1}, r[4] = {0, 0, 0, 0};
  for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) r[i] += inv.at(i, j) * v[j];
  if (std::fabs(r[3]) < 1e-20f) return false;
  for (int i = 0; i < 3; ++i) out[i] = r[i] / r[3];
  return true;
}

bool compute_cascades(World& world, const SceneAssets& assets, const float travel[3], const ViewSpec& view, uint32_t cascades, float max_distance,
                      ShadowSetup* out) {
  cascades = std::clamp(cascades, 1u, sceneblock::kMaxCascades);
  float f[3] = {travel[0], travel[1], travel[2]};
  normalize3(f);
  Mat4 rot = light_rotation(f);
  // light-space extent of all casters along the light axis (z) and the xy bounds (to avoid oversized slices)
  float zmin = 1e30f, zmax = -1e30f;
  bool any = false;
  world.each<MeshRenderer, WorldMatrix>([&](Entity, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= assets.meshes.size()) return;
    for (const SubMesh& sm : assets.meshes[mr.mesh].submeshes) {
      DrawItem it;
      it.model = wm.m;
      float c[8][3];
      world_corners(it, sm, c);
      for (int k = 0; k < 8; ++k) {
        const float z = rot.at(2, 0) * c[k][0] + rot.at(2, 1) * c[k][1] + rot.at(2, 2) * c[k][2];
        zmin = std::min(zmin, z);
        zmax = std::max(zmax, z);
      }
      any = true;
    }
  });
  if (!any) return false;

  Mat4 vp = view.proj * view.view, inv;
  if (!invert(vp, &inv)) return false;
  float nc[4][3], fc[4][3];  // frustum corners at the near / far planes
  const float xs[4] = {-1, 1, 1, -1}, ys[4] = {-1, -1, 1, 1};
  for (int i = 0; i < 4; ++i)
    if (!unproject(inv, xs[i], ys[i], 0.f, nc[i]) || !unproject(inv, xs[i], ys[i], 1.f, fc[i])) return false;
  float fwd[3] = {-view.view.at(2, 0), -view.view.at(2, 1), -view.view.at(2, 2)};
  float cn[3] = {0, 0, 0}, cf[3] = {0, 0, 0};
  for (int i = 0; i < 4; ++i) for (int a = 0; a < 3; ++a) { cn[a] += nc[i][a] * 0.25f; cf[a] += fc[i][a] * 0.25f; }
  const float dn = (cn[0] - view.position[0]) * fwd[0] + (cn[1] - view.position[1]) * fwd[1] + (cn[2] - view.position[2]) * fwd[2];
  const float df = (cf[0] - view.position[0]) * fwd[0] + (cf[1] - view.position[1]) * fwd[1] + (cf[2] - view.position[2]) * fwd[2];
  if (!(df > dn)) return false;
  const float dmax = std::min(df, std::max(max_distance, dn + 0.5f));

  out->tiles.clear();
  out->cascades = cascades;
  float prev = dn;
  for (uint32_t ci = 0; ci < cascades; ++ci) {
    // practical split: blend of logarithmic and uniform
    const float t = float(ci + 1) / float(cascades);
    const float lg = dn * std::pow(dmax / std::max(dn, 1e-3f), t), un = dn + (dmax - dn) * t;
    const float split = ci + 1 == cascades ? dmax : 0.7f * lg + 0.3f * un;
    out->splits[ci] = split;
    // slice corners = lerp of the near/far corners at the slice's depth fractions
    const float t0 = (prev - dn) / (df - dn), t1 = (split - dn) / (df - dn);
    float pts[8][3];
    for (int i = 0; i < 4; ++i)
      for (int a = 0; a < 3; ++a) {
        const float d = fc[i][a] - nc[i][a];
        pts[i][a] = nc[i][a] + d * t0;
        pts[i + 4][a] = nc[i][a] + d * t1;
      }
    prev = split;
    // bounding sphere (rotation-stable) of the slice
    float ctr[3] = {0, 0, 0};
    for (auto& p : pts) for (int a = 0; a < 3; ++a) ctr[a] += p[a] * 0.125f;
    float radius = 0;
    for (auto& p : pts) {
      const float d[3] = {p[0] - ctr[0], p[1] - ctr[1], p[2] - ctr[2]};
      radius = std::max(radius, std::sqrt(dot3(d, d)));
    }
    radius = std::ceil(radius * 16.f) / 16.f;
    radius = std::max(radius, 0.25f);
    const float texel = 2.f * radius / float(sceneblock::kShadowTileSize);
    float lc[3];
    for (int a = 0; a < 3; ++a) lc[a] = rot.at(a, 0) * ctr[0] + rot.at(a, 1) * ctr[1] + rot.at(a, 2) * ctr[2];
    lc[0] = std::floor(lc[0] / texel) * texel;  // snap to texel steps so the map does not shimmer
    lc[1] = std::floor(lc[1] / texel) * texel;
    // depth range along the light axis (view-space z is negative in front): reach back to the nearest caster
    const float zfar_ls = lc[2] + radius, znear_ls = std::min(lc[2] - radius, std::max(zmin, lc[2] - 400.f));
    const float n = -zfar_ls - 1.f, fa = -znear_ls + 1.f;  // distances along the light direction (positive)
    (void)zmax;
    Mat4 proj;
    proj.at(0, 0) = 1.f / radius;
    proj.at(0, 3) = -lc[0] / radius;
    proj.at(1, 1) = 1.f / radius;
    proj.at(1, 3) = -lc[1] / radius;
    proj.at(2, 2) = -1.f / (fa - n);
    proj.at(2, 3) = -n / (fa - n);
    ShadowTile tile;
    tile.view_proj = proj * rot;
    tile.near_plane = n;
    tile.far_plane = fa;
    tile.perspective = 0;
    tile.texel = texel;
    tile.rect[0] = ci * sceneblock::kShadowTileSize;
    tile.rect[1] = 0;
    tile.rect[2] = sceneblock::kShadowTileSize;
    out->tiles.push_back(tile);
  }
  return true;
}

ShadowTile compute_spot_tile(const SceneLight& l) {
  float f[3] = {l.direction[0], l.direction[1], l.direction[2]};
  normalize3(f);
  Mat4 view = light_rotation(f);
  for (int a = 0; a < 3; ++a) view.at(a, 3) = -(view.at(a, 0) * l.position[0] + view.at(a, 1) * l.position[1] + view.at(a, 2) * l.position[2]);
  const float fov = std::clamp(2.f * l.outer_cone + 0.05f, 0.1f, 2.6f);
  const float n = 0.1f, fa = l.range > 0 ? std::max(l.range, 1.f) : 60.f;
  ShadowTile t;
  t.view_proj = perspective(fov, 1.f, n, fa) * view;
  t.near_plane = n;
  t.far_plane = fa;
  t.perspective = 1;
  t.texel = 2.f * std::tan(fov * 0.5f) / float(sceneblock::kShadowTileSize);
  t.rect[0] = 3 * sceneblock::kShadowTileSize;
  t.rect[1] = 0;
  t.rect[2] = sceneblock::kShadowTileSize;
  return t;
}

void compute_point_tiles(const SceneLight& l, ShadowTile out[6]) {
  static const float dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  const float fov = 1.5707963f + 0.0698f;  // 90 + 4 degrees
  const float n = 0.1f, fa = l.range > 0 ? std::max(l.range, 1.f) : 50.f;
  for (int f = 0; f < 6; ++f) {
    Mat4 view = light_rotation(dirs[f]);
    for (int a = 0; a < 3; ++a) view.at(a, 3) = -(view.at(a, 0) * l.position[0] + view.at(a, 1) * l.position[1] + view.at(a, 2) * l.position[2]);
    ShadowTile& t = out[f];
    t.view_proj = perspective(fov, 1.f, n, fa) * view;
    t.near_plane = n;
    t.far_plane = fa;
    t.perspective = 1;
    t.texel = 2.f * std::tan(fov * 0.5f) / float(sceneblock::kPointTileSize);
    t.rect[0] = uint32_t(f) * sceneblock::kPointTileSize;
    t.rect[1] = sceneblock::kShadowTileSize;
    t.rect[2] = sceneblock::kPointTileSize;
  }
}

ShadowSetup build_shadow_setup(World& world, const SceneAssets& assets, const std::vector<SceneLight>& lights, const ViewSpec& view,
                               const std::vector<DrawItem>& casters, bool want) {
  ShadowSetup s;
  if (!want || casters.empty()) return s;
  for (size_t i = 0; i < lights.size(); ++i) {
    if (!lights[i].shadow) continue;
    if (lights[i].type == uint32_t(LightType::Directional) && s.sun_light < 0) {
      ShadowSetup c;
      if (compute_cascades(world, assets, lights[i].direction, view, sceneblock::kMaxCascades, 120.f, &c)) {
        s.tiles = c.tiles;
        s.cascades = c.cascades;
        for (int k = 0; k < 3; ++k) s.splits[k] = c.splits[k];
        s.sun_light = int(i);
      }
    } else if (lights[i].type == uint32_t(LightType::Spot) && s.spot_light < 0) {
      s.spot_light = int(i);
    } else if (lights[i].type == uint32_t(LightType::Point) && s.point_light < 0) {
      s.point_light = int(i);
    }
  }
  if (s.spot_light >= 0) {
    if (s.tiles.size() >= sceneblock::kMaxShadowTiles) {
      s.spot_light = -1;
    } else {
      s.spot_tile = int(s.tiles.size());
      s.tiles.push_back(compute_spot_tile(lights[size_t(s.spot_light)]));
    }
  }
  if (s.point_light >= 0) {
    if (s.tiles.size() + 6 > sceneblock::kMaxShadowTiles) {
      s.point_light = -1;
    } else {
      s.point_tile = int(s.tiles.size());
      ShadowTile faces[6];
      compute_point_tiles(lights[size_t(s.point_light)], faces);
      for (const ShadowTile& f : faces) s.tiles.push_back(f);
    }
  }
  return s;
}

float halton(uint32_t index, uint32_t base) {
  float f = 1.f, r = 0.f;
  for (uint32_t i = index + 1; i > 0; i /= base) {
    f /= float(base);
    r += f * float(i % base);
  }
  return r;
}

bool light_shafts_params(const SkyFrame& sky, const Mat4& view_proj, uint32_t width, uint32_t height, float out[8]) {
  if (!(sky.light_shafts > 0.f) || width == 0 || height == 0) return false;
  const float* L = sky.v + 52;   // [13].xyz: towards the driven light (the sun, or the moon at night)
  if (!(L[1] > -0.02f)) return false;
  float c[4];
  for (int r = 0; r < 4; ++r) c[r] = view_proj.at(r, 0) * L[0] + view_proj.at(r, 1) * L[1] + view_proj.at(r, 2) * L[2];   // a point at infinity
  if (!(c[3] > 1e-6f)) return false;
  const float u = 0.5f + 0.5f * c[0] / c[3], v = 0.5f - 0.5f * c[1] / c[3];
  const float off = std::max(std::max(-u, u - 1.f), std::max(-v, v - 1.f));
  const float x = std::min(std::max(off / 0.35f, 0.f), 1.f), fade = x * x * (3.f - 2.f * x);
  const float horizon = std::min(std::max(L[1] / 0.05f + 0.4f, 0.f), 1.f);   // sinking into the horizon
  const float strength = std::min(sky.light_shafts, 1.f) * horizon;
  if (fade >= 1.f || !(strength > 0.f) || !std::isfinite(u) || !std::isfinite(v)) return false;
  out[0] = u;
  out[1] = v;
  out[2] = strength;
  out[3] = fade;
  out[4] = float(width) / float(height);
  for (int i = 0; i < 3; ++i) out[5 + i] = 0.6f * std::max(sky.v[48 + i], 0.f);   // [12]: the light on the clouds
  return true;
}

Mat4 jitter_projection(const Mat4& proj, float jx, float jy) {
  Mat4 r = proj;
  if (proj.at(3, 3) > 0.5f) {  // orthographic: w = 1
    r.at(0, 3) += jx;
    r.at(1, 3) += jy;
  } else {  // perspective: w = -z, so adding j * w means subtracting j from the z coefficient
    r.at(0, 2) -= jx;
    r.at(1, 2) -= jy;
  }
  return r;
}

bool projection_near_far(const Mat4& proj, float* n, float* f) {
  const float a = proj.m[10], b = proj.m[14];  // column-major: m[col * 4 + row]
  if (std::fabs(a) < 1e-12f || std::fabs(a + 1.f) < 1e-12f || proj.m[11] > -0.5f) return false;
  *n = b / a;
  *f = b / (a + 1.f);
  return *n > 0.f && *f > *n;
}

void pack_scene_block(const SceneBlockInputs& in, const std::function<uint32_t(const MaterialData&, int)>& slot, std::vector<float>* out) {
  using namespace sceneblock;
  const size_t nbase = in.assets->materials.size();
  const size_t nmat = std::min<size_t>(nbase + (in.extra_materials ? in.extra_materials->size() : 0), kMaxBlockMaterials);
  const size_t pal_f4 = in.palette ? in.palette->data.size() / 4 : 0;
  const size_t pal_base = kMaterials + nmat * kMaterialStride;
  const size_t map_f4 = in.wind && in.wind->map_nx * in.wind->map_nz > 0 && in.wind->map.size() >= size_t(in.wind->map_nx) * in.wind->map_nz * 2 ? (size_t(in.wind->map_nx) * in.wind->map_nz * 2 + 3) / 4 : 0;
  const size_t map_base = pal_base + 2 * pal_f4;
  size_t layer_f4 = 0;   // texture-layer tables (kFlagLayers) follow the wind map
  for (size_t i = 0; i < nmat; ++i) {
    const MaterialData& m = i < nbase ? in.assets->materials[i] : (*in.extra_materials)[i - nbase];
    if (m.layer_count > 0 && m.splat_texture >= 0) layer_f4 += 1 + std::min<size_t>(m.layer_count, MaterialData::kMaxLayers);
  }
  size_t layer_base = map_base + map_f4;
  // material-graph parameter blocks follow the layer tables
  auto graph_of = [&](const MaterialData& m) -> const matgraph::Compiled* {
    if (m.graph < 0 || size_t(m.graph) >= in.assets->material_graphs.size()) return nullptr;
    const matgraph::Compiled& c = in.assets->material_graphs[size_t(m.graph)].compiled;
    return c.ok ? &c : nullptr;
  };
  size_t param_f4 = 0;
  for (size_t i = 0; i < nmat; ++i)
    if (const matgraph::Compiled* c = graph_of(i < nbase ? in.assets->materials[i] : (*in.extra_materials)[i - nbase])) param_f4 += c->param_vec4s;
  size_t param_base = layer_base + layer_f4;
  out->assign((param_base + param_f4) * 4, 0.f);
  float* b = out->data();
  auto v4 = [&](uint32_t idx) { return b + size_t(idx) * 4; };
  auto put_u32 = [](float* dst, uint32_t v) { std::memcpy(dst, &v, 4); };
  std::memcpy(v4(kViewProj), in.list->view_proj.m, 64);
  Mat4 inv;
  if (invert(in.list->view_proj, &inv)) std::memcpy(v4(kSkyInv), inv.m, 64);
  for (int i = 0; i < 3; ++i) {
    v4(kCamera)[i] = in.list->camera_position[i];
    v4(kCameraFwd)[i] = -in.list->view.at(2, i);
  }
  const Environment& e = *in.env;
  v4(kCameraFwd)[3] = e.intensity;
  for (int i = 0; i < 3; ++i) {
    v4(kEnvTop)[i] = e.sky_top[i] * e.intensity;
    v4(kEnvHorizon)[i] = e.sky_horizon[i] * e.intensity;
    v4(kEnvGround)[i] = e.ground[i] * e.intensity;
  }
  const ShadowSetup* sh = in.shadow && !in.shadow->empty() ? in.shadow : nullptr;
  int spot_light = -1, sun_light = -1, point_light = -1;
  if (sh) {
    sun_light = sh->sun_light;
    spot_light = sh->spot_light;
    point_light = sh->point_light;
    for (size_t t = 0; t < sh->tiles.size() && t < kMaxShadowTiles; ++t) {
      std::memcpy(v4(kShadowVP + uint32_t(t) * 4), sh->tiles[t].view_proj.m, 64);
      float* tp = v4(kTileParams + uint32_t(t));
      tp[0] = sh->tiles[t].near_plane;
      tp[1] = sh->tiles[t].far_plane;
      tp[2] = sh->tiles[t].perspective;
      tp[3] = sh->tiles[t].texel;
      float* rp = v4(kTileRects + uint32_t(t));
      for (int k = 0; k < 3; ++k) rp[k] = float(sh->tiles[t].rect[k]);
    }
    float* sp = v4(kShadowParams);
    sp[0] = float(sh->cascades);
    sp[1] = float(kShadowTileSize);
    sp[2] = float(kShadowAtlasW);
    sp[3] = float(kShadowAtlasH);
    for (int k = 0; k < 3; ++k) v4(kCascadeSplits)[k] = sh->splits[k];
  }
  put_u32(v4(kCounts) + 0, uint32_t(in.lights->size()));
  put_u32(v4(kCounts) + 1, sh ? in.shadow_slot : ~0u);
  put_u32(v4(kCounts) + 2, sun_light >= 0 ? uint32_t(sun_light) : ~0u);
  put_u32(v4(kCounts) + 3, spot_light >= 0 ? uint32_t(spot_light) : ~0u);
  {
    const Mat4& cur = in.unjit_vp ? *in.unjit_vp : in.list->view_proj;
    std::memcpy(v4(kMotion), cur.m, 64);
    std::memcpy(v4(kMotion + 4), (in.prev_vp ? *in.prev_vp : cur).m, 64);
  }
  if (pal_f4) {
    std::memcpy(v4(uint32_t(pal_base)), in.palette->data.data(), pal_f4 * 16);
    std::memcpy(v4(uint32_t(pal_base + pal_f4)), in.palette->prev.data(), pal_f4 * 16);
    put_u32(v4(kPost) + 3, uint32_t(pal_base));
    put_u32(v4(kPost) + 0, uint32_t(pal_base + pal_f4));
  }
  v4(kPost)[1] = in.ao_strength;
  v4(kPost)[2] = in.shadow_softness;
  put_u32(v4(kCascadeSplits) + 3, point_light >= 0 ? uint32_t(point_light) : ~0u);
  // environment
  {
    float* ep = v4(kEnvParams);
    const bool map = e.map && in.env_slot != ~0u;
    put_u32(ep + 0, map ? in.env_slot : ~0u);
    ep[1] = map ? float(e.map->mips() - 1) : 0.f;
    ep[2] = e.rotation;
    put_u32(ep + 3, (map ? 1u : 0u) | (e.draw_background ? 2u : 0u));
    if (map) {
      float* shp = v4(kEnvSH);
      for (int i = 0; i < 27; ++i) shp[i] = e.map->sh[i] * e.intensity;
    }
  }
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
    p[14] = !sh ? -1.f : (int(i) == spot_light ? float(sh->spot_tile) : (int(i) == point_light ? float(sh->point_tile) : -1.f));
  }
  if (in.sky && in.sky_view_slot != ~0u && in.sky_aerial_slot != ~0u) {
    std::memcpy(v4(kSky), in.sky->v, sizeof in.sky->v);
    put_u32(v4(kSky + 1) + 3, 1u);
    put_u32(v4(kSky + 4) + 0, in.sky_view_slot);
    put_u32(v4(kSky + 4) + 1, in.sky_aerial_slot);
    if (in.sky_noise_slot != ~0u) put_u32(v4(kSky + 8) + 3, in.sky_noise_slot);
    else v4(kSky + 8)[0] = 0.f;   // no noise texture: no clouds
    put_u32(v4(kSky + 11) + 3, in.sky_detail_slot);   // ~0u: no 3D noise (the shaders skip the billows)
  }
  if (in.gi && in.gi_irradiance_slot != ~0u && in.gi_distance_slot != ~0u) {
    std::memcpy(v4(kGi), in.gi->v, sizeof in.gi->v);
    uint32_t flags;
    std::memcpy(&flags, &in.gi->v[0], 4);
    put_u32(v4(kGi) + 0, flags | 1u);
    put_u32(v4(kGi) + 2, in.gi_irradiance_slot);
    put_u32(v4(kGi) + 3, in.gi_distance_slot);
  }
  if (in.wind) {
    std::memcpy(v4(kWind), in.wind->v, sizeof in.wind->v);
    if (map_f4) {
      std::memcpy(v4(uint32_t(map_base)), in.wind->map.data(), size_t(in.wind->map_nx) * in.wind->map_nz * 8);
      put_u32(v4(kWind + 2) + 2, in.wind->map_nx);
      put_u32(v4(kWind + 2) + 3, in.wind->map_nz);
      put_u32(v4(kWind + 3) + 3, uint32_t(map_base));
    }
  }
  if (v4(kWind + 1)[3] == 0.f) v4(kWind + 1)[3] = in.time;   // the time (material graphs): the wind frame's, else the frame's
  for (size_t i = 0; i < nmat; ++i) {
    const MaterialData& m = i < nbase ? in.assets->materials[i] : (*in.extra_materials)[i - nbase];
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
    const bool detail = m.detail_strength > 0.f && m.detail_texture >= 0 && m.splat_texture >= 0;
    MaterialData rep = m, clamped = m;  // the detail pattern tiles, the weights do not
    rep.wrap = WrapMode::Repeat;
    clamped.wrap = WrapMode::Clamp;
    const uint32_t ds = detail ? slot(rep, m.detail_texture) : 0u, ss = detail ? slot(clamped, m.splat_texture) : 0u;
    put_u32(p + 17, flags | (detail && ds != ~0u && ss != ~0u ? kFlagDetail : 0u) | (m.wind_strength > 0.f ? kFlagWind : 0u));
    put_u32(p + 18, ds);
    put_u32(p + 19, ss);
    p[20] = m.detail_scale; p[21] = m.detail_strength; p[22] = m.wind_strength; p[23] = 0.f;
    put_u32(p + 25, ~0u);
    if (const matgraph::Compiled* c = graph_of(m)) {   // the parameter block: the graph's defaults, then the material's overrides
      put_u32(p + 24, uint32_t(param_base));
      put_u32(p + 25, uint32_t(m.graph));
      const std::vector<int>* deftex = size_t(m.graph) < in.assets->material_graphs.size() ? &in.assets->material_graphs[size_t(m.graph)].textures : nullptr;
      for (size_t pi = 0; pi < c->params.size(); ++pi) {
        const matgraph::Param& gp = c->params[pi];
        float* d = v4(uint32_t(param_base + gp.slot));
        const size_t o = size_t(gp.slot) * 4;
        const bool given = m.graph_params.size() >= o + 4;
        if (gp.kind == matgraph::ParamKind::Texture) {
          const int t = given ? int(std::lround(m.graph_params[o])) : (deftex && pi < deftex->size() ? (*deftex)[pi] : -1);
          put_u32(d, slot(m, t >= 0 && size_t(t) < in.assets->textures.size() ? t : -1));
        } else {
          for (int k = 0; k < 4; ++k) d[k] = given ? m.graph_params[o + size_t(k)] : gp.value[size_t(k)];
        }
      }
      param_base += c->param_vec4s;
    }
    if (m.layer_count > 0 && m.splat_texture >= 0) {
      const uint32_t n = std::min<uint32_t>(m.layer_count, MaterialData::kMaxLayers);
      const uint32_t ss = slot(clamped, m.splat_texture), ss2 = m.splat_texture2 >= 0 ? slot(clamped, m.splat_texture2) : ~0u;
      float* t = v4(uint32_t(layer_base));
      put_u32(t, n); put_u32(t + 1, ss); put_u32(t + 2, ss2); put_u32(t + 3, 0u);
      for (uint32_t l = 0; l < n; ++l) {
        const MaterialData::Layer& L = m.layers[l];
        float* q = v4(uint32_t(layer_base + 1 + l));
        put_u32(q, L.albedo >= 0 ? slot(rep, L.albedo) : ~0u);
        put_u32(q + 1, L.normal >= 0 ? slot(rep, L.normal) : ~0u);
        q[2] = 1.f / std::max(L.tile, 0.01f);
        q[3] = L.normal_strength;
      }
      if (ss != ~0u) {
        put_u32(p + 17, (flags & ~kFlagNormalMap) | kFlagLayers | (m.wind_strength > 0.f ? kFlagWind : 0u));
        put_u32(p + 23, uint32_t(layer_base));
      }
      layer_base += 1 + n;
    }
  }
}

void auto_exposure_constants(const SceneRenderOptions& o, float p[16]) {
  auto fin = [](float v, float d) { return std::isfinite(v) ? v : d; };
  float lo = std::clamp(fin(o.ae_min_ev, -4.f), -20.f, 20.f), hi = std::clamp(fin(o.ae_max_ev, 6.f), -20.f, 20.f);
  if (hi < lo) std::swap(lo, hi);
  p[0] = kAutoExposureKey;
  p[1] = lo;
  p[2] = hi;
  p[3] = std::clamp(fin(o.ae_bias, 0.f), -20.f, 20.f);
  p[4] = std::clamp(fin(o.frame_dt, 0.f), 0.f, 10.f);
  p[5] = std::clamp(fin(o.ae_speed, 1.5f), 0.01f, 100.f);
}

}  // namespace ignis
