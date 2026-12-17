#include "editor/picking.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ignis::editor {
namespace {
void transform_point(const Mat4& m, const float p[3], float out[3], float w = 1.f) {
  for (int r = 0; r < 3; ++r) out[r] = m.at(r, 0) * p[0] + m.at(r, 1) * p[1] + m.at(r, 2) * p[2] + m.at(r, 3) * w;
}
void unproject(const Mat4& inv, float x, float y, float z, float out[3]) {
  float v[4];
  const float in[4] = {x, y, z, 1};
  for (int r = 0; r < 4; ++r) v[r] = inv.at(r, 0) * in[0] + inv.at(r, 1) * in[1] + inv.at(r, 2) * in[2] + inv.at(r, 3) * in[3];
  const float w = v[3] != 0 ? v[3] : 1.f;
  for (int i = 0; i < 3; ++i) out[i] = v[i] / w;
}
}  // namespace

bool ray_from_viewport(const Mat4& view, const Mat4& proj, float x, float y, Ray* out) {
  Mat4 inv;
  if (!invert(proj * view, &inv)) return false;
  const float nx = x * 2.f - 1.f, ny = 1.f - y * 2.f;  // Y-up NDC
  float n[3], f[3];
  unproject(inv, nx, ny, 0.f, n);  // clip depth [0,1]
  unproject(inv, nx, ny, 1.f, f);
  float d[3] = {f[0] - n[0], f[1] - n[1], f[2] - n[2]};
  const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (!(len > 0) || !std::isfinite(len)) return false;
  for (int i = 0; i < 3; ++i) {
    out->origin[i] = n[i];
    out->dir[i] = d[i] / len;
  }
  return true;
}

bool ray_triangle(const float o[3], const float d[3], const float a[3], const float b[3], const float c[3], float* t) {
  const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
  const float p[3] = {d[1] * e2[2] - d[2] * e2[1], d[2] * e2[0] - d[0] * e2[2], d[0] * e2[1] - d[1] * e2[0]};
  const float det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2];
  if (std::fabs(det) < 1e-12f) return false;
  const float inv = 1.f / det;
  const float s[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
  const float u = (s[0] * p[0] + s[1] * p[1] + s[2] * p[2]) * inv;
  if (u < 0.f || u > 1.f) return false;
  const float q[3] = {s[1] * e1[2] - s[2] * e1[1], s[2] * e1[0] - s[0] * e1[2], s[0] * e1[1] - s[1] * e1[0]};
  const float v = (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]) * inv;
  if (v < 0.f || u + v > 1.f) return false;
  const float tt = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv;
  if (tt < 0.f) return false;
  *t = tt;
  return true;
}

static bool ray_aabb(const float o[3], const float d[3], const float lo[3], const float hi[3], float tmax) {
  float t0 = 0, t1 = tmax;
  for (int i = 0; i < 3; ++i) {
    if (std::fabs(d[i]) < 1e-20f) {
      if (o[i] < lo[i] || o[i] > hi[i]) return false;
      continue;
    }
    float a = (lo[i] - o[i]) / d[i], b = (hi[i] - o[i]) / d[i];
    if (a > b) std::swap(a, b);
    t0 = std::max(t0, a);
    t1 = std::min(t1, b);
    if (t0 > t1) return false;
  }
  return true;
}

PickHit pick(Document& doc, const Ray& ray, const std::function<bool(uint64_t)>& skip) {
  PickHit best;
  best.distance = std::numeric_limits<float>::max();
  World& w = doc.world;
  for (uint64_t uid : doc.all_uids()) {
    if (skip && skip(uid)) continue;
    Entity e = doc.find(uid);
    auto* wm = w.get<WorldMatrix>(e);
    if (!wm) continue;
    float t_hit = std::numeric_limits<float>::max();
    if (const brush::Brush* br = w.get<brush::Brush>(e); br && brush::brush_valid(*br)) {   // brushes: their solid (from inside: where the ray leaves it)
      brush::BrushRayHit bh;
      if (brush::ray_brush(*br, wm->m, ray.origin, ray.dir, &bh)) {
        const float t = bh.t_enter > 0.f ? bh.t_enter : bh.t_exit;
        if (t < best.distance) { best.distance = t; best.uid = uid; }
      }
      continue;
    }
    auto* mr = w.get<MeshRenderer>(e);
    const bool has_mesh = mr && mr->mesh < doc.assets.meshes.size();
    if (has_mesh) {
      Mat4 inv;
      if (!invert(wm->m, &inv)) continue;
      float o[3], d[3];
      transform_point(inv, ray.origin, o);
      transform_point(inv, ray.dir, d, 0.f);  // object-space direction is not normalised, so t stays in world units
      const MeshData& m = doc.assets.meshes[mr->mesh];
      for (const SubMesh& sm : m.submeshes) {
        if (!ray_aabb(o, d, sm.bmin, sm.bmax, std::min(t_hit, best.distance))) continue;
        for (uint32_t i = 0; i + 2 < sm.index_count; i += 3) {
          const uint32_t i0 = m.indices[sm.first_index + i] + sm.base_vertex, i1 = m.indices[sm.first_index + i + 1] + sm.base_vertex,
                         i2 = m.indices[sm.first_index + i + 2] + sm.base_vertex;
          if (i0 >= m.vertices.size() || i1 >= m.vertices.size() || i2 >= m.vertices.size()) continue;
          float t;
          if (ray_triangle(o, d, m.vertices[i0].pos, m.vertices[i1].pos, m.vertices[i2].pos, &t)) t_hit = std::min(t_hit, t);
        }
      }
    } else {
      // proxy sphere at the entity's origin, radius 3% of the distance to the eye (min 0.05)
      const float c[3] = {wm->m.at(0, 3), wm->m.at(1, 3), wm->m.at(2, 3)};
      const float oc[3] = {c[0] - ray.origin[0], c[1] - ray.origin[1], c[2] - ray.origin[2]};
      const float tc = oc[0] * ray.dir[0] + oc[1] * ray.dir[1] + oc[2] * ray.dir[2];
      if (tc < 0) continue;
      const float dist2 = oc[0] * oc[0] + oc[1] * oc[1] + oc[2] * oc[2];
      const float radius = std::max(0.05f, 0.03f * std::sqrt(dist2));
      if (dist2 - tc * tc <= radius * radius) t_hit = tc;
    }
    if (t_hit < best.distance) {
      best.distance = t_hit;
      best.uid = uid;
    }
  }
  if (best.uid == 0) best.distance = 0;
  return best;
}

}  // namespace ignis::editor
