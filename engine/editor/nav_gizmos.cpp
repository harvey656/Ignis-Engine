#include "editor/nav_gizmos.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ignis::editor {

namespace {
void rotate(const float q[4], const float v[3], float out[3]) {
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  const float tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
  out[0] = v[0] + w * tx + (y * tz - z * ty);
  out[1] = v[1] + w * ty + (z * tx - x * tz);
  out[2] = v[2] + w * tz + (x * ty - y * tx);
}
float col_len(const Mat4& m, int c) { return std::sqrt(m.m[c * 4] * m.m[c * 4] + m.m[c * 4 + 1] * m.m[c * 4 + 1] + m.m[c * 4 + 2] * m.m[c * 4 + 2]); }
void quat_of(const Mat4& m, float q[4]) {
  const float s0 = std::max(col_len(m, 0), 1e-9f), s1 = std::max(col_len(m, 1), 1e-9f), s2 = std::max(col_len(m, 2), 1e-9f);
  float r[3][3];
  for (int k = 0; k < 3; ++k) { r[k][0] = m.m[k] / s0; r[k][1] = m.m[4 + k] / s1; r[k][2] = m.m[8 + k] / s2; }
  const float tr = r[0][0] + r[1][1] + r[2][2];
  if (tr > 0) { const float s = std::sqrt(tr + 1.f) * 2.f; q[3] = 0.25f * s; q[0] = (r[2][1] - r[1][2]) / s; q[1] = (r[0][2] - r[2][0]) / s; q[2] = (r[1][0] - r[0][1]) / s; }
  else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) { const float s = std::sqrt(1.f + r[0][0] - r[1][1] - r[2][2]) * 2.f; q[3] = (r[2][1] - r[1][2]) / s; q[0] = 0.25f * s; q[1] = (r[0][1] + r[1][0]) / s; q[2] = (r[0][2] + r[2][0]) / s; }
  else if (r[1][1] > r[2][2]) { const float s = std::sqrt(1.f + r[1][1] - r[0][0] - r[2][2]) * 2.f; q[3] = (r[0][2] - r[2][0]) / s; q[0] = (r[0][1] + r[1][0]) / s; q[1] = 0.25f * s; q[2] = (r[1][2] + r[2][1]) / s; }
  else { const float s = std::sqrt(1.f + r[2][2] - r[0][0] - r[1][1]) * 2.f; q[3] = (r[1][0] - r[0][1]) / s; q[0] = (r[0][2] + r[2][0]) / s; q[1] = (r[1][2] + r[2][1]) / s; q[2] = 0.25f * s; }
}
void box_lines(const float c[3], const float h[3], const float q[4], LineSink& out, const float col[4], float w) {
  float p[8][3];
  for (int i = 0; i < 8; ++i) {
    const float l[3] = {(i & 1 ? h[0] : -h[0]), (i & 2 ? h[1] : -h[1]), (i & 4 ? h[2] : -h[2])};
    rotate(q, l, p[i]);
    for (int k = 0; k < 3; ++k) p[i][k] += c[k];
  }
  static const int E[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
  for (const auto& e : E) out.line(p[e[0]], p[e[1]], col, w);
}
void circle(const float c[3], float r, float y_off, LineSink& out, const float col[4], float w) {
  float prev[3] = {c[0] + r, c[1] + y_off, c[2]};
  for (int i = 1; i <= 24; ++i) {
    const float a = 6.2831853f * float(i) / 24.f;
    const float cur[3] = {c[0] + r * std::cos(a), c[1] + y_off, c[2] + r * std::sin(a)};
    out.line(prev, cur, col, w);
    std::memcpy(prev, cur, sizeof prev);
  }
}
}  // namespace

void nav_area_colour(uint32_t area, float rgba[4]) {
  static const float C[8][3] = {{0.5f, 0.5f, 0.5f}, {0.2f, 0.8f, 0.45f}, {0.25f, 0.55f, 1.f}, {0.7f, 0.5f, 0.25f}, {1.f, 0.4f, 0.3f}, {0.9f, 0.8f, 0.2f}, {0.75f, 0.4f, 0.9f}, {0.3f, 0.9f, 0.9f}};
  const float* c = C[area & 7];
  rgba[0] = c[0]; rgba[1] = c[1]; rgba[2] = c[2]; rgba[3] = 0.85f;
}

size_t draw_navmesh(const nav::NavMesh& mesh, LineSink& out, size_t max_polys) {
  if (!mesh.valid()) return 0;
  std::vector<nav::NavMesh::PolyInfo> polys;
  mesh.polygons(&polys);
  size_t n = 0;
  for (const auto& p : polys) {
    if (n++ >= max_polys) break;
    float col[4];
    nav_area_colour(p.area, col);
    float c[4][3];
    for (int k = 0; k < 4; ++k) { std::memcpy(c[k], p.corner[k], sizeof c[k]); c[k][1] += 0.04f; }
    for (int k = 0; k < 4; ++k) out.line(c[k], c[(k + 1) & 3], col, 1.f);
  }
  return std::min(n, polys.size());
}

void draw_nav_components(const Document& d, uint64_t uid, LineSink& out, bool selected) {
  Entity e = d.find(uid);
  const WorldMatrix* wm = const_cast<World&>(d.world).get<WorldMatrix>(e);
  if (!wm) return;
  const float sel[4] = {1.f, 0.7f, 0.2f, 1.f}, dim[4] = {0.55f, 0.85f, 1.f, 0.8f};
  const float* col = selected ? sel : dim;
  const float centre[3] = {wm->m.m[12], wm->m.m[13], wm->m.m[14]};
  float q[4];
  quat_of(wm->m, q);
  const float sx = col_len(wm->m, 0), sy = col_len(wm->m, 1), sz = col_len(wm->m, 2);
  if (const nav::NavMeshVolume* v = const_cast<World&>(d.world).get<nav::NavMeshVolume>(e)) {
    const float h[3] = {v->size[0] * 0.5f, v->size[1] * 0.5f, v->size[2] * 0.5f};
    const float ident[4] = {0, 0, 0, 1};
    const float vc[4] = {0.3f, 1.f, 0.5f, selected ? 1.f : 0.6f};
    box_lines(centre, h, ident, out, vc, 1.5f);
  }
  if (const nav::NavObstacle* o = const_cast<World&>(d.world).get<nav::NavObstacle>(e)) {
    const float oc[4] = {1.f, 0.35f, 0.3f, selected ? 1.f : 0.7f};
    if (o->shape == 1) {
      const float r = o->size[0] * std::max(sx, sz), hh = o->size[1] * sy;
      circle(centre, r, -hh, out, oc, 1.5f);
      circle(centre, r, hh, out, oc, 1.5f);
      for (int k = 0; k < 4; ++k) {
        const float a = 1.5707963f * float(k);
        const float p0[3] = {centre[0] + r * std::cos(a), centre[1] - hh, centre[2] + r * std::sin(a)}, p1[3] = {p0[0], centre[1] + hh, p0[2]};
        out.line(p0, p1, oc, 1.f);
      }
    } else {
      const float h[3] = {o->size[0] * sx, o->size[1] * sy, o->size[2] * sz};
      box_lines(centre, h, q, out, oc, 1.5f);
    }
  }
  if (const nav::NavArea* a = const_cast<World&>(d.world).get<nav::NavArea>(e)) {
    float ac[4];
    nav_area_colour(a->area, ac);
    if (selected) { ac[3] = 1.f; }
    const float h[3] = {a->size[0] * sx, a->size[1] * sy, a->size[2] * sz};
    box_lines(centre, h, q, out, ac, 1.5f);
  }
  if (const nav::NavLink* l = const_cast<World&>(d.world).get<nav::NavLink>(e)) {
    const float lc[4] = {0.9f, 0.5f, 1.f, selected ? 1.f : 0.75f};
    const float* end = l->end;
    out.line(centre, end, lc, 1.5f);
    circle(centre, l->radius, 0.f, out, lc, 1.f);
    circle(end, l->radius, 0.f, out, lc, 1.f);
    // an arc to show the jump
    float prev[3] = {centre[0], centre[1], centre[2]};
    const float len = std::sqrt((end[0] - centre[0]) * (end[0] - centre[0]) + (end[1] - centre[1]) * (end[1] - centre[1]) + (end[2] - centre[2]) * (end[2] - centre[2]));
    for (int i = 1; i <= 12; ++i) {
      const float t = float(i) / 12.f;
      const float cur[3] = {centre[0] + (end[0] - centre[0]) * t, centre[1] + (end[1] - centre[1]) * t + std::sin(t * 3.14159265f) * std::min(1.f, len * 0.15f), centre[2] + (end[2] - centre[2]) * t};
      out.line(prev, cur, lc, 1.f);
      std::memcpy(prev, cur, sizeof prev);
    }
  }
}

void draw_nav_path(const nav::Path& path, LineSink& out) {
  const float walk[4] = {1.f, 0.95f, 0.2f, 1.f}, jump[4] = {0.9f, 0.4f, 1.f, 1.f}, partial[4] = {1.f, 0.4f, 0.3f, 1.f};
  for (size_t i = 0; i + 1 < path.points.size(); ++i) {
    const nav::PathPoint &a = path.points[i], &b = path.points[i + 1];
    float p0[3] = {a.p[0], a.p[1] + 0.1f, a.p[2]}, p1[3] = {b.p[0], b.p[1] + 0.1f, b.p[2]};
    const bool link = a.flag == nav::kPathLinkStart && b.flag == nav::kPathLinkEnd;
    out.line(p0, p1, link ? jump : path.complete ? walk : partial, 3.f);
  }
  for (const nav::PathPoint& p : path.points) {
    const float c[3] = {p.p[0], p.p[1] + 0.1f, p.p[2]};
    circle(c, 0.15f, 0.f, out, p.flag ? jump : walk, 2.f);
  }
}

void draw_nav_agent(const nav::NavSystem& sys, const Document& d, uint64_t uid, LineSink& out) {
  Entity e = d.find(uid);
  const uint32_t id = sys.agent_of(e);
  const nav::AgentInfo* info = id ? sys.crowd.info(id) : nullptr;
  if (!info || info->state != nav::AgentState::Moving) return;
  const float col[4] = {0.3f, 1.f, 0.6f, 1.f};
  const float from[3] = {info->position[0], info->position[1] + 0.15f, info->position[2]};
  const float to[3] = {info->next_corner[0], info->next_corner[1] + 0.15f, info->next_corner[2]};
  out.line(from, to, col, 2.f);
  const float dest[3] = {info->destination[0], info->destination[1] + 0.1f, info->destination[2]};
  circle(dest, 0.3f, 0.f, out, col, 2.f);
}

}  // namespace ignis::editor
