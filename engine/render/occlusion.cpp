#include "render/occlusion.h"

#include <algorithm>
#include <cmath>

namespace ignis {

namespace {
constexpr float kNear = 1e-4f;  // clip w below this: the point is at / behind the camera plane

struct Clip { float x, y, z, w; };
Clip project(const Mat4& vp, const float p[3]) {
  return {vp.at(0, 0) * p[0] + vp.at(0, 1) * p[1] + vp.at(0, 2) * p[2] + vp.at(0, 3), vp.at(1, 0) * p[0] + vp.at(1, 1) * p[1] + vp.at(1, 2) * p[2] + vp.at(1, 3),
          vp.at(2, 0) * p[0] + vp.at(2, 1) * p[1] + vp.at(2, 2) * p[2] + vp.at(2, 3), vp.at(3, 0) * p[0] + vp.at(3, 1) * p[1] + vp.at(3, 2) * p[2] + vp.at(3, 3)};
}
void world_box(const Mat4& m, const SubMesh& sm, float bmin[3], float bmax[3]) {
  for (int a = 0; a < 3; ++a) { bmin[a] = 1e30f; bmax[a] = -1e30f; }
  for (int k = 0; k < 8; ++k) {
    const float lx = (k & 1) ? sm.bmax[0] : sm.bmin[0], ly = (k & 2) ? sm.bmax[1] : sm.bmin[1], lz = (k & 4) ? sm.bmax[2] : sm.bmin[2];
    for (int a = 0; a < 3; ++a) {
      const float v = m.at(a, 0) * lx + m.at(a, 1) * ly + m.at(a, 2) * lz + m.at(a, 3);
      bmin[a] = std::min(bmin[a], v); bmax[a] = std::max(bmax[a], v);
    }
  }
}
}  // namespace

void SoftwareOcclusion::raster_triangle(const float a[3], const float b[3], const float c[3]) {
  // a, b, c: screen x, y (pixels) and depth
  const float W = float(opt_.width), H = float(opt_.height);
  const float minx = std::min({a[0], b[0], c[0]}), maxx = std::max({a[0], b[0], c[0]});
  const float miny = std::min({a[1], b[1], c[1]}), maxy = std::max({a[1], b[1], c[1]});
  if (maxx < 0.f || maxy < 0.f || minx > W || miny > H) return;
  const float area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
  if (std::fabs(area) < 1e-6f) return;
  const int x0 = std::max(int(std::floor(minx)), 0), x1 = std::min(int(std::ceil(maxx)), int(opt_.width) - 1);
  const int y0 = std::max(int(std::floor(miny)), 0), y1 = std::min(int(std::ceil(maxy)), int(opt_.height) - 1);
  const float inv = 1.f / area;
  // depth plane z = a.z + dzdx * (x - a.x) + dzdy * (y - a.y)
  const float dzdx = ((b[2] - a[2]) * (c[1] - a[1]) - (c[2] - a[2]) * (b[1] - a[1])) * inv;
  const float dzdy = ((c[2] - a[2]) * (b[0] - a[0]) - (b[2] - a[2]) * (c[0] - a[0])) * inv;
  const float slack = 0.5f * (std::fabs(dzdx) + std::fabs(dzdy));  // farthest depth inside a pixel
  std::vector<float>& d = pyramid_[0];
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      const float px = float(x) + 0.5f, py = float(y) + 0.5f;
      const float w0 = ((b[0] - px) * (c[1] - py) - (b[1] - py) * (c[0] - px)) * inv;
      const float w1 = ((c[0] - px) * (a[1] - py) - (c[1] - py) * (a[0] - px)) * inv;
      const float w2 = 1.f - w0 - w1;
      if (w0 < 0.f || w1 < 0.f || w2 < 0.f) continue;
      const float z = a[2] + dzdx * (px - a[0]) + dzdy * (py - a[1]) + slack + opt_.depth_bias;
      float& cell = d[size_t(y) * opt_.width + size_t(x)];
      if (z < cell) cell = std::min(z, 1.f);
    }
}

bool SoftwareOcclusion::box_hidden(const float bmin[3], const float bmax[3]) const {
  if (pyramid_.empty()) return false;
  float lo_x = 1e30f, lo_y = 1e30f, hi_x = -1e30f, hi_y = -1e30f, zmin = 1e30f;
  for (int k = 0; k < 8; ++k) {
    const float p[3] = {(k & 1) ? bmax[0] : bmin[0], (k & 2) ? bmax[1] : bmin[1], (k & 4) ? bmax[2] : bmin[2]};
    const Clip c = project(vp_, p);
    if (c.w <= kNear) return false;  // crosses the camera plane: cannot be bounded on screen
    const float iw = 1.f / c.w;
    const float sx = (c.x * iw * 0.5f + 0.5f) * float(opt_.width), sy = (c.y * iw * 0.5f + 0.5f) * float(opt_.height);
    lo_x = std::min(lo_x, sx); hi_x = std::max(hi_x, sx);
    lo_y = std::min(lo_y, sy); hi_y = std::max(hi_y, sy);
    zmin = std::min(zmin, c.z * iw);
  }
  if (zmin < 0.f) return false;  // in front of the near plane
  // dilate by one pixel: the rasteriser samples pixel centres
  const int x0 = std::max(int(std::floor(lo_x)) - 1, 0), x1 = std::min(int(std::floor(hi_x)) + 1, int(opt_.width) - 1);
  const int y0 = std::max(int(std::floor(lo_y)) - 1, 0), y1 = std::min(int(std::floor(hi_y)) + 1, int(opt_.height) - 1);
  if (x1 < x0 || y1 < y0) return false;  // off screen (the frustum test owns that)
  if (lo_x < 0.f || lo_y < 0.f || hi_x > float(opt_.width) || hi_y > float(opt_.height)) {
    // partly off screen: only the visible part matters, handled by the clamp above
  }
  uint32_t l = 0;
  while (l + 1 < pyramid_.size() && ((x1 >> l) - (x0 >> l) > 1 || (y1 >> l) - (y0 >> l) > 1)) ++l;
  const uint32_t lw = level_width(l), lh = level_height(l);
  const int ye = std::min(y1 >> l, int(lh) - 1), xe = std::min(x1 >> l, int(lw) - 1);   // the last texel of a level also covers an odd leftover row / column
  const std::vector<float>& lv = pyramid_[l];
  for (int y = std::min(y0 >> l, ye); y <= ye; ++y)
    for (int x = std::min(x0 >> l, xe); x <= xe; ++x)
      if (!(lv[size_t(y) * lw + size_t(x)] < zmin)) return false;  // something here is empty or farther than the box's nearest point
  return true;
}

void SoftwareOcclusion::cull(DrawList* list, const SceneAssets& assets, uint32_t, uint32_t) {
  stats_ = {};
  if (!list->has_camera || opt_.width < 2 || opt_.height < 2) return;
  vp_ = list->view_proj;
  pyramid_.assign(1, std::vector<float>(size_t(opt_.width) * opt_.height, 1.f));

  // ---- pick occluders: nearest first, big enough on screen, within the triangle budget ----
  struct Cand { const DrawItem* it; float depth; };
  std::vector<Cand> cands;
  for (const DrawItem& it : list->opaque) {
    if (it.mesh >= assets.meshes.size() || it.skin_offset != ~0u) continue;
    const MeshData& mesh = assets.meshes[it.mesh];
    if (it.submesh >= mesh.submeshes.size()) continue;
    const SubMesh& sm = mesh.submeshes[it.submesh];
    const MaterialData& mat = it.material < assets.materials.size() ? assets.materials[it.material] : MaterialData{};
    if (opt_.is_occluder ? !opt_.is_occluder(it, mesh, mat) : (mat.alpha != MaterialAlpha::Opaque || mat.wind_strength > 0.f)) continue;
    if (sm.index_count / 3 > opt_.max_tris_per_occluder || sm.index_count == 0) continue;
    float bmin[3], bmax[3];
    world_box(it.model, sm, bmin, bmax);
    float lo_x = 1e30f, lo_y = 1e30f, hi_x = -1e30f, hi_y = -1e30f;
    bool ok = true;
    for (int k = 0; k < 8 && ok; ++k) {
      const float p[3] = {(k & 1) ? bmax[0] : bmin[0], (k & 2) ? bmax[1] : bmin[1], (k & 4) ? bmax[2] : bmin[2]};
      const Clip c = project(vp_, p);
      if (c.w <= kNear) { ok = false; break; }
      lo_x = std::min(lo_x, c.x / c.w); hi_x = std::max(hi_x, c.x / c.w);
      lo_y = std::min(lo_y, c.y / c.w); hi_y = std::max(hi_y, c.y / c.w);
    }
    if (!ok) { cands.push_back({&it, it.view_depth}); continue; }  // large objects around the camera still occlude: rasterised with their clipped triangles skipped
    const float px = (std::min(hi_x, 1.f) - std::max(lo_x, -1.f)) * 0.5f * float(opt_.width) * (std::min(hi_y, 1.f) - std::max(lo_y, -1.f)) * 0.5f * float(opt_.height);
    if (px >= opt_.min_occluder_pixels) cands.push_back({&it, it.view_depth});
  }
  std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.depth < b.depth; });

  std::vector<Clip> clip;
  for (const Cand& cd : cands) {
    const DrawItem& it = *cd.it;
    const MeshData& mesh = assets.meshes[it.mesh];
    const SubMesh& sm = mesh.submeshes[it.submesh];
    if (stats_.occluder_tris + sm.index_count / 3 > opt_.max_occluder_tris) continue;
    // transform the vertices this submesh uses
    clip.assign(mesh.vertices.size(), {});
    Mat4 mvp = list->view_proj * it.model;
    for (size_t v = 0; v < mesh.vertices.size(); ++v) clip[v] = project(mvp, mesh.vertices[v].pos);
    for (uint32_t i = 0; i + 2 < sm.index_count; i += 3) {
      const int64_t base = sm.base_vertex;
      const uint32_t i0 = mesh.indices[sm.first_index + i], i1 = mesh.indices[sm.first_index + i + 1], i2 = mesh.indices[sm.first_index + i + 2];
      const int64_t v0 = base + i0, v1 = base + i1, v2 = base + i2;
      if (v0 < 0 || v1 < 0 || v2 < 0 || size_t(v0) >= clip.size() || size_t(v1) >= clip.size() || size_t(v2) >= clip.size()) continue;
      const Clip& a = clip[size_t(v0)]; const Clip& b = clip[size_t(v1)]; const Clip& c = clip[size_t(v2)];
      if (a.w <= kNear || b.w <= kNear || c.w <= kNear) continue;  // touches the camera plane: does not occlude
      float s[3][3];
      const Clip* cs[3] = {&a, &b, &c};
      bool near_clip = false;
      for (int k = 0; k < 3; ++k) {
        const float iw = 1.f / cs[k]->w;
        s[k][0] = (cs[k]->x * iw * 0.5f + 0.5f) * float(opt_.width);
        s[k][1] = (cs[k]->y * iw * 0.5f + 0.5f) * float(opt_.height);
        s[k][2] = cs[k]->z * iw;
        near_clip = near_clip || s[k][2] < 0.f;
      }
      if (near_clip) continue;
      raster_triangle(s[0], s[1], s[2]);
    }
    ++stats_.occluders;
    stats_.occluder_tris += sm.index_count / 3;
  }
  // ---- pyramid ----
  while (pyramid_.back().size() > 1 && (level_width(uint32_t(pyramid_.size())) > 0)) {
    const uint32_t l = uint32_t(pyramid_.size());
    const uint32_t pw = level_width(l - 1), ph = level_height(l - 1), w = level_width(l), h = level_height(l);
    std::vector<float> next(size_t(w) * h, 0.f);
    const std::vector<float>& prev = pyramid_[l - 1];
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        // 2x2 texels of the level before; the last texel of a row / column also takes an odd leftover one (levels are rounded down)
        float m = 0.f;
        const uint32_t xe = x + 1 == w ? pw - 1 : std::min(x * 2 + 1, pw - 1), ye = y + 1 == h ? ph - 1 : std::min(y * 2 + 1, ph - 1);
        for (uint32_t sy = std::min(y * 2, ph - 1); sy <= ye; ++sy)
          for (uint32_t sx = std::min(x * 2, pw - 1); sx <= xe; ++sx) m = std::max(m, prev[size_t(sy) * pw + sx]);
        next[size_t(y) * w + x] = m;
      }
    pyramid_.push_back(std::move(next));
    if (w == 1 && h == 1) break;
  }
  if (stats_.occluders == 0) return;

  // ---- test everything else ----
  std::vector<DrawItem> kept;
  kept.reserve(list->opaque.size());
  for (const DrawItem& it : list->opaque) {
    if (it.mesh >= assets.meshes.size() || it.skin_offset != ~0u || it.submesh >= assets.meshes[it.mesh].submeshes.size()) { kept.push_back(it); continue; }
    ++stats_.tested;
    float bmin[3], bmax[3];
    world_box(it.model, assets.meshes[it.mesh].submeshes[it.submesh], bmin, bmax);
    if (box_hidden(bmin, bmax)) { ++stats_.culled; continue; }
    kept.push_back(it);
  }
  list->opaque = std::move(kept);
}

bool SoftwareOcclusion::depth_pyramid(OcclusionDepth* out) const {
  if (pyramid_.empty() || stats_.occluders == 0) return false;
  out->view_proj = vp_;
  out->width = opt_.width; out->height = opt_.height;
  out->levels = uint32_t(pyramid_.size());
  out->data.clear();
  for (const auto& l : pyramid_) out->data.insert(out->data.end(), l.begin(), l.end());
  return true;
}

void OcclusionPipeline::cull(DrawList* list, const SceneAssets& assets, uint32_t w, uint32_t h) {
  for (auto& s : stages_) s->cull(list, assets, w, h);
}
bool OcclusionPipeline::depth_pyramid(OcclusionDepth* out) const {
  for (const auto& s : stages_) if (s->depth_pyramid(out)) return true;
  return false;
}
OcclusionStats OcclusionPipeline::stats() const {
  OcclusionStats t;
  for (const auto& s : stages_) {
    const OcclusionStats o = s->stats();
    t.occluders += o.occluders; t.occluder_tris += o.occluder_tris; t.tested += o.tested; t.culled += o.culled;
  }
  return t;
}

void FunctionOcclusion::cull(DrawList* list, const SceneAssets& assets, uint32_t, uint32_t) {
  stats_ = {};
  std::vector<DrawItem> kept;
  kept.reserve(list->opaque.size());
  for (const DrawItem& it : list->opaque) {
    ++stats_.tested;
    if (fn_ && fn_(it, assets)) { ++stats_.culled; continue; }
    kept.push_back(it);
  }
  list->opaque = std::move(kept);
}

}  // namespace ignis
