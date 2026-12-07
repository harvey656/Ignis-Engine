#include "physics/hull.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <array>
#include <numeric>

namespace ignis {
namespace {
struct D3 {
  double x = 0, y = 0, z = 0;
  D3 operator+(D3 o) const { return {x + o.x, y + o.y, z + o.z}; }
  D3 operator-(D3 o) const { return {x - o.x, y - o.y, z - o.z}; }
  D3 operator*(double s) const { return {x * s, y * s, z * s}; }
};
double dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
D3 cross(D3 a, D3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(D3 a) { return std::sqrt(dot(a, a)); }

struct Tri { int a, b, c; D3 n; double d; bool alive = true; };

// Symmetric 3x3 eigen decomposition (Jacobi). m row-major; vals ascending not required.
void jacobi(double m[3][3], double vals[3], double vecs[3][3]) {
  for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) vecs[i][j] = i == j ? 1.0 : 0.0;
  for (int sweep = 0; sweep < 32; ++sweep) {
    double off = std::fabs(m[0][1]) + std::fabs(m[0][2]) + std::fabs(m[1][2]);
    if (off < 1e-14) break;
    for (int p = 0; p < 2; ++p)
      for (int q = p + 1; q < 3; ++q) {
        if (std::fabs(m[p][q]) < 1e-300) continue;
        const double theta = (m[q][q] - m[p][p]) / (2 * m[p][q]);
        const double t = (theta >= 0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1));
        const double c = 1 / std::sqrt(t * t + 1), s = t * c;
        for (int k = 0; k < 3; ++k) {  // rotate columns p,q
          const double a = m[k][p], b = m[k][q];
          m[k][p] = c * a - s * b;
          m[k][q] = s * a + c * b;
        }
        for (int k = 0; k < 3; ++k) {  // rotate rows p,q
          const double a = m[p][k], b = m[q][k];
          m[p][k] = c * a - s * b;
          m[q][k] = s * a + c * b;
        }
        for (int k = 0; k < 3; ++k) {
          const double a = vecs[k][p], b = vecs[k][q];
          vecs[k][p] = c * a - s * b;
          vecs[k][q] = s * a + c * b;
        }
      }
  }
  for (int i = 0; i < 3; ++i) vals[i] = m[i][i];
}
}  // namespace

void principal_axes(const float m[9], float vals[3], float axes[9]) {
  double a[3][3], v[3][3], d[3];
  for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) a[i][j] = m[i * 3 + j];
  jacobi(a, d, v);
  for (int k = 0; k < 3; ++k) {
    vals[k] = float(d[k]);
    for (int r = 0; r < 3; ++r) axes[k * 3 + r] = float(v[r][k]);
  }
}

void finish_hull(HullGeom& h) {
  const size_t nv = h.vertex_count(), nf = h.face_count();
  auto V = [&](uint32_t i) { return D3{h.v[i * 3], h.v[i * 3 + 1], h.v[i * 3 + 2]}; };
  h.fn.assign(nf * 3, 0);
  h.fd.assign(nf, 0);
  h.inradius = 1e30f;
  for (size_t f = 0; f < nf; ++f) {  // Newell normals
    D3 n;
    const uint32_t s = h.fstart[f], e = h.fstart[f + 1];
    for (uint32_t i = s; i < e; ++i) {
      const D3 p = V(h.fidx[i]), q = V(h.fidx[i + 1 < e ? i + 1 : s]);
      n.x += (p.y - q.y) * (p.z + q.z);
      n.y += (p.z - q.z) * (p.x + q.x);
      n.z += (p.x - q.x) * (p.y + q.y);
    }
    const double l = length(n);
    if (l > 0) n = n * (1 / l);
    D3 mid;
    for (uint32_t i = s; i < e; ++i) mid = mid + V(h.fidx[i]);
    mid = mid * (1.0 / double(e - s));
    h.fn[f * 3] = float(n.x); h.fn[f * 3 + 1] = float(n.y); h.fn[f * 3 + 2] = float(n.z);
    h.fd[f] = float(dot(n, mid));
    h.inradius = std::min(h.inradius, h.fd[f]);
  }
  // edges: unique pairs of the loops
  h.edges.clear();
  std::map<std::pair<uint32_t, uint32_t>, size_t> seen;
  for (size_t f = 0; f < nf; ++f) {
    const uint32_t s = h.fstart[f], e = h.fstart[f + 1];
    for (uint32_t i = s; i < e; ++i) {
      const uint32_t a = h.fidx[i], b = h.fidx[i + 1 < e ? i + 1 : s];
      const auto key = std::make_pair(std::min(a, b), std::max(a, b));
      const auto it = seen.find(key);
      if (it == seen.end()) {
        seen[key] = h.edges.size();
        h.edges.push_back({a, b, int32_t(f), -1});
      } else {
        HullGeom::Edge& ed = h.edges[it->second];
        if (ed.a == a && ed.f1 < 0 && ed.f0 != int32_t(f)) { /* same direction twice: not a proper manifold edge; keep first */ }
        else if (ed.f1 < 0) ed.f1 = int32_t(f);
      }
    }
  }
  // bounds, radius
  for (int k = 0; k < 3; ++k) { h.lo[k] = 1e30f; h.hi[k] = -1e30f; }
  h.radius = 0;
  for (size_t i = 0; i < nv; ++i) {
    for (int k = 0; k < 3; ++k) { h.lo[k] = std::min(h.lo[k], h.v[i * 3 + k]); h.hi[k] = std::max(h.hi[k], h.v[i * 3 + k]); }
    h.radius = std::max(h.radius, float(length(V(uint32_t(i)))));
  }
  // volume and inertia (tetrahedra from the COM)
  double vol = 0, C[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
  for (size_t f = 0; f < nf; ++f) {
    const uint32_t s = h.fstart[f], e = h.fstart[f + 1];
    const D3 p0 = V(h.fidx[s]);
    for (uint32_t i = s + 1; i + 1 < e; ++i) {
      const D3 p1 = V(h.fidx[i]), p2 = V(h.fidx[i + 1]);
      const double tv = dot(p0, cross(p1, p2)) / 6.0;
      vol += tv;
      const D3 pts[3] = {p0, p1, p2};
      const D3 sum = p0 + p1 + p2;
      const double sv[3] = {sum.x, sum.y, sum.z};
      for (int a = 0; a < 3; ++a)
        for (int b = 0; b < 3; ++b) {
          double acc = sv[a] * sv[b];
          for (int k = 0; k < 3; ++k) {
            const double pa = a == 0 ? pts[k].x : a == 1 ? pts[k].y : pts[k].z, pb = b == 0 ? pts[k].x : b == 1 ? pts[k].y : pts[k].z;
            acc += pa * pb;
          }
          C[a][b] += tv / 20.0 * acc;
        }
    }
  }
  h.volume = float(vol);
  double I[3][3];
  const double tr = C[0][0] + C[1][1] + C[2][2];
  for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) I[a][b] = (a == b ? tr : 0.0) - C[a][b];
  double vals[3], vecs[3][3];
  jacobi(I, vals, vecs);
  for (int k = 0; k < 3; ++k) {
    h.principal[k] = float(std::max(vals[k], 1e-12));
    for (int r = 0; r < 3; ++r) h.axes[k * 3 + r] = float(vecs[r][k]);  // column k
  }
}

bool build_convex_hull(const float* xyz, size_t count, HullGeom& out) {
  out = HullGeom{};
  if (!xyz || count < 4) return false;
  std::vector<D3> pts(count);
  D3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
  for (size_t i = 0; i < count; ++i) {
    pts[i] = {xyz[i * 3], xyz[i * 3 + 1], xyz[i * 3 + 2]};
    lo = {std::min(lo.x, pts[i].x), std::min(lo.y, pts[i].y), std::min(lo.z, pts[i].z)};
    hi = {std::max(hi.x, pts[i].x), std::max(hi.y, pts[i].y), std::max(hi.z, pts[i].z)};
  }
  const double extent = std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
  if (!(extent > 1e-9)) return false;
  const double eps = 1e-6 * extent;
  // initial tetrahedron
  int ext[6] = {0, 0, 0, 0, 0, 0};
  for (size_t i = 1; i < count; ++i) {
    if (pts[i].x < pts[ext[0]].x) ext[0] = int(i);
    if (pts[i].x > pts[ext[1]].x) ext[1] = int(i);
    if (pts[i].y < pts[ext[2]].y) ext[2] = int(i);
    if (pts[i].y > pts[ext[3]].y) ext[3] = int(i);
    if (pts[i].z < pts[ext[4]].z) ext[4] = int(i);
    if (pts[i].z > pts[ext[5]].z) ext[5] = int(i);
  }
  int i0 = 0, i1 = 0;
  double best = -1;
  for (int a = 0; a < 6; ++a)
    for (int b = a + 1; b < 6; ++b) {
      const double d = length(pts[ext[a]] - pts[ext[b]]);
      if (d > best) { best = d; i0 = ext[a]; i1 = ext[b]; }
    }
  if (best < 10 * eps) return false;
  int i2 = -1;
  best = 0;
  const D3 e01 = pts[i1] - pts[i0];
  for (size_t i = 0; i < count; ++i) {
    const double d = length(cross(pts[i] - pts[i0], e01)) / length(e01);
    if (d > best) { best = d; i2 = int(i); }
  }
  if (i2 < 0 || best < 10 * eps) return false;
  int i3 = -1;
  best = 0;
  const D3 n012 = cross(pts[i1] - pts[i0], pts[i2] - pts[i0]);
  for (size_t i = 0; i < count; ++i) {
    const double d = std::fabs(dot(pts[i] - pts[i0], n012)) / length(n012);
    if (d > best) { best = d; i3 = int(i); }
  }
  if (i3 < 0 || best < 10 * eps) return false;
  std::vector<Tri> tris;
  const D3 inside = (pts[i0] + pts[i1] + pts[i2] + pts[i3]) * 0.25;
  auto add_tri = [&](int a, int b, int c) {
    Tri t{a, b, c, {}, 0};
    D3 n = cross(pts[b] - pts[a], pts[c] - pts[a]);
    const double l = length(n);
    if (l < 1e-300) return;
    n = n * (1 / l);
    t.n = n;
    t.d = dot(n, pts[a]);
    tris.push_back(t);
  };
  auto add_oriented = [&](int a, int b, int c) {
    D3 n = cross(pts[b] - pts[a], pts[c] - pts[a]);
    if (dot(n, inside - pts[a]) > 0) std::swap(b, c);
    add_tri(a, b, c);
  };
  add_oriented(i0, i1, i2);
  add_oriented(i0, i1, i3);
  add_oriented(i0, i2, i3);
  add_oriented(i1, i2, i3);
  std::vector<char> used(count, 0);
  used[i0] = used[i1] = used[i2] = used[i3] = 1;
  for (size_t pi = 0; pi < count; ++pi) {
    if (used[pi]) continue;
    const D3 p = pts[pi];
    std::vector<size_t> visible;
    for (size_t t = 0; t < tris.size(); ++t)
      if (tris[t].alive && dot(tris[t].n, p) - tris[t].d > eps) visible.push_back(t);
    if (visible.empty()) continue;
    std::map<std::pair<int, int>, int> dir;  // directed edges of visible faces
    for (size_t t : visible) {
      const Tri& tr = tris[t];
      ++dir[{tr.a, tr.b}]; ++dir[{tr.b, tr.c}]; ++dir[{tr.c, tr.a}];
    }
    std::vector<std::pair<int, int>> horizon;
    for (const auto& [e, c] : dir) if (!dir.count({e.second, e.first})) horizon.push_back(e);
    for (size_t t : visible) tris[t].alive = false;
    for (const auto& e : horizon) add_tri(e.first, e.second, int(pi));
    used[pi] = 1;
  }
  std::vector<Tri> alive;
  for (const Tri& t : tris) if (t.alive) alive.push_back(t);
  if (alive.size() < 4) return false;
  // cluster coplanar triangles into faces
  const size_t nt = alive.size();
  std::vector<int> group(nt);
  std::iota(group.begin(), group.end(), 0);
  auto find = [&](int x) { while (group[x] != x) { group[x] = group[group[x]]; x = group[x]; } return x; };
  for (size_t i = 0; i < nt; ++i)
    for (size_t j = i + 1; j < nt; ++j) {
      if (dot(alive[i].n, alive[j].n) < 1.0 - 1e-6) continue;
      const int ja[3] = {alive[j].a, alive[j].b, alive[j].c};
      bool coplanar = true;
      for (int k : ja) if (std::fabs(dot(alive[i].n, pts[k]) - alive[i].d) > 4 * eps) coplanar = false;
      if (coplanar) group[find(int(i))] = find(int(j));
    }
  std::map<int, std::vector<int>> clusters;
  for (size_t i = 0; i < nt; ++i) clusters[find(int(i))].push_back(int(i));
  std::vector<std::vector<int>> loops;
  for (const auto& [root, members] : clusters) {
    std::map<std::pair<int, int>, int> es;
    for (int m : members) { const Tri& t = alive[m]; ++es[{t.a, t.b}]; ++es[{t.b, t.c}]; ++es[{t.c, t.a}]; }
    std::map<int, int> next;
    bool ok = true;
    for (const auto& [e, c] : es) {
      if (es.count({e.second, e.first})) continue;
      if (next.count(e.first)) ok = false;
      next[e.first] = e.second;
    }
    std::vector<int> loop;
    if (ok && !next.empty()) {
      int start = next.begin()->first, cur = start;
      do {
        loop.push_back(cur);
        const auto it = next.find(cur);
        if (it == next.end()) { ok = false; break; }
        cur = it->second;
      } while (cur != start && loop.size() <= next.size());
      if (loop.size() != next.size()) ok = false;
    } else {
      ok = false;
    }
    if (ok && loop.size() >= 3) {
      // drop collinear vertices
      for (size_t i = 0; i < loop.size() && loop.size() > 3;) {
        const D3 a = pts[loop[(i + loop.size() - 1) % loop.size()]], b = pts[loop[i]], c = pts[loop[(i + 1) % loop.size()]];
        if (length(cross(b - a, c - b)) < 1e-9 * extent * extent) loop.erase(loop.begin() + long(i)); else ++i;
      }
      loops.push_back(loop);
    } else {
      for (int m : members) loops.push_back({alive[m].a, alive[m].b, alive[m].c});
    }
  }
  // compact vertices and centre on the centre of mass
  std::map<int, uint32_t> remap;
  std::vector<D3> verts;
  for (auto& loop : loops)
    for (int& v : loop) {
      const auto it = remap.find(v);
      if (it == remap.end()) { remap[v] = uint32_t(verts.size()); verts.push_back(pts[v]); v = int(verts.size()) - 1; }
      else v = int(it->second);
    }
  D3 ref;
  for (const D3& v : verts) ref = ref + v;
  ref = ref * (1.0 / double(verts.size()));
  double vol = 0;
  D3 com;
  for (const auto& loop : loops) {
    for (size_t i = 1; i + 1 < loop.size(); ++i) {
      const D3 a = verts[loop[0]] - ref, b = verts[loop[i]] - ref, c = verts[loop[i + 1]] - ref;
      const double tv = dot(a, cross(b, c)) / 6.0;
      vol += tv;
      com = com + (a + b + c) * (tv / 4.0);
    }
  }
  if (!(vol > 1e-12 * extent * extent * extent)) return false;
  com = com * (1.0 / vol) + ref;
  out.centroid[0] = float(com.x); out.centroid[1] = float(com.y); out.centroid[2] = float(com.z);
  for (const D3& v : verts) { out.v.push_back(float(v.x - com.x)); out.v.push_back(float(v.y - com.y)); out.v.push_back(float(v.z - com.z)); }
  out.fstart.push_back(0);
  for (const auto& loop : loops) {
    for (int v : loop) out.fidx.push_back(uint32_t(v));
    out.fstart.push_back(uint32_t(out.fidx.size()));
  }
  finish_hull(out);
  return out.volume > 0;
}

HullGeom scale_hull(const HullGeom& h, const float s[3]) {
  HullGeom r = h;
  for (size_t i = 0; i < r.vertex_count(); ++i)
    for (int k = 0; k < 3; ++k) r.v[i * 3 + k] *= s[k];
  for (int k = 0; k < 3; ++k) r.centroid[k] *= s[k];
  finish_hull(r);
  return r;
}

const HullGeom& unit_box_hull() {
  static const HullGeom box = [] {
    HullGeom h;
    for (int i = 0; i < 8; ++i) { h.v.push_back(i & 1 ? 1.f : -1.f); h.v.push_back(i & 2 ? 1.f : -1.f); h.v.push_back(i & 4 ? 1.f : -1.f); }
    // corner index = x | y<<1 | z<<2
    const uint32_t loops[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};
    h.fstart.push_back(0);
    for (const auto& l : loops) {
      for (uint32_t v : l) h.fidx.push_back(v);
      h.fstart.push_back(uint32_t(h.fidx.size()));
    }
    finish_hull(h);
    return h;
  }();
  return box;
}

}  // namespace ignis

namespace ignis {
namespace {
// Hull of a voxel part from its boundary corners (pre-filtered to the extremes of ~120 directions, which keeps the hull builder fast).
bool part_hull(const std::vector<std::array<float, 3>>& corners, HullGeom& out) {
  static const std::vector<std::array<float, 3>> dirs = [] {
    std::vector<std::array<float, 3>> d;
    for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) for (int z = -1; z <= 1; ++z) {
      if (!x && !y && !z) continue;
      const float l = std::sqrt(float(x * x + y * y + z * z));
      d.push_back({x / l, y / l, z / l});
    }
    const int n = 96;
    for (int i = 0; i < n; ++i) {  // Fibonacci sphere
      const float yy = 1.f - 2.f * (float(i) + 0.5f) / float(n), r = std::sqrt(std::max(0.f, 1.f - yy * yy)), a = 2.39996323f * float(i);
      d.push_back({r * std::cos(a), yy, r * std::sin(a)});
    }
    return d;
  }();
  std::vector<float> pts;
  std::vector<char> taken(corners.size(), 0);
  for (const auto& d : dirs) {
    size_t best = 0;
    float bv = -1e30f;
    for (size_t i = 0; i < corners.size(); ++i) {
      const float v = corners[i][0] * d[0] + corners[i][1] * d[1] + corners[i][2] * d[2];
      if (v > bv) { bv = v; best = i; }
    }
    if (!taken[best]) { taken[best] = 1; pts.insert(pts.end(), corners[best].begin(), corners[best].end()); }
  }
  return build_convex_hull(pts.data(), pts.size() / 3, out);
}
}  // namespace

bool decompose_mesh(const float* xyz, size_t nv, const uint32_t* idx, size_t nt, const DecomposeSettings& st, std::vector<HullPart>& out) {
  out.clear();
  if (!xyz || !idx || nv == 0 || nt == 0) return false;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  for (size_t i = 0; i < nv; ++i) for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], xyz[i * 3 + k]); hi[k] = std::max(hi[k], xyz[i * 3 + k]); }
  const float ext = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
  if (!(ext > 1e-9f)) return false;
  const int res = std::clamp(st.resolution, 6, 64);
  const float h = ext / float(res);
  int dim[3];
  for (int k = 0; k < 3; ++k) dim[k] = int(std::ceil((hi[k] - lo[k]) / h)) + 4;  // two empty voxels of padding on each side
  const size_t total = size_t(dim[0]) * size_t(dim[1]) * size_t(dim[2]);
  auto at = [&](int x, int y, int z) { return (size_t(z) * size_t(dim[1]) + size_t(y)) * size_t(dim[0]) + size_t(x); };
  auto cell = [&](float v, int k) { return std::clamp(int(std::floor((v - lo[k]) / h)) + 2, 0, dim[k] - 1); };
  std::vector<char> surf(total, 0);
  auto mark = [&](const float p[3]) {
    for (int c = 0; c < 8; ++c) {
      const float q[3] = {p[0] + ((c & 1) ? 0.2f : -0.2f) * h, p[1] + ((c & 2) ? 0.2f : -0.2f) * h, p[2] + ((c & 4) ? 0.2f : -0.2f) * h};
      surf[at(cell(q[0], 0), cell(q[1], 1), cell(q[2], 2))] = 1;
    }
  };
  for (size_t t = 0; t < nt; ++t) {
    const float *a = xyz + size_t(idx[t * 3]) * 3, *b = xyz + size_t(idx[t * 3 + 1]) * 3, *c = xyz + size_t(idx[t * 3 + 2]) * 3;
    float me = 0;
    for (const float* e : {a, b, c}) for (const float* f : {a, b, c}) { const float dx = e[0] - f[0], dy = e[1] - f[1], dz = e[2] - f[2]; me = std::max(me, std::sqrt(dx * dx + dy * dy + dz * dz)); }
    const int n = std::max(1, int(std::ceil(me / (0.3f * h))));
    for (int i = 0; i <= n; ++i)
      for (int j = 0; i + j <= n; ++j) {
        const float u = float(i) / float(n), v = float(j) / float(n), w = 1.f - u - v;
        const float p[3] = {a[0] * w + b[0] * u + c[0] * v, a[1] * w + b[1] * u + c[1] * v, a[2] * w + b[2] * u + c[2] * v};
        mark(p);
      }
  }
  // flood the outside from the corner; whatever it cannot reach is solid
  std::vector<char> outside(total, 0);
  std::vector<uint32_t> stack = {uint32_t(at(0, 0, 0))};
  outside[at(0, 0, 0)] = 1;
  while (!stack.empty()) {
    const uint32_t cur = stack.back();
    stack.pop_back();
    const int x = int(cur % size_t(dim[0])), y = int((cur / size_t(dim[0])) % size_t(dim[1])), z = int(cur / (size_t(dim[0]) * size_t(dim[1])));
    const int nb[6][3] = {{x - 1, y, z}, {x + 1, y, z}, {x, y - 1, z}, {x, y + 1, z}, {x, y, z - 1}, {x, y, z + 1}};
    for (const auto& q : nb) {
      if (q[0] < 0 || q[1] < 0 || q[2] < 0 || q[0] >= dim[0] || q[1] >= dim[1] || q[2] >= dim[2]) continue;
      const size_t qi = at(q[0], q[1], q[2]);
      if (outside[qi] || surf[qi]) continue;
      outside[qi] = 1;
      stack.push_back(uint32_t(qi));
    }
  }
  std::vector<int> owner(total, -1);  // part id of each solid voxel
  std::vector<std::vector<uint32_t>> parts(1);
  for (size_t i = 0; i < total; ++i) if (!outside[i]) { owner[i] = 0; parts[0].push_back(uint32_t(i)); }
  if (parts[0].empty()) return false;
  auto coords = [&](uint32_t i, int c[3]) { c[0] = int(i % size_t(dim[0])); c[1] = int((i / size_t(dim[0])) % size_t(dim[1])); c[2] = int(i / (size_t(dim[0]) * size_t(dim[1]))); };
  auto corner_pos = [&](int x, int y, int z) { return std::array<float, 3>{lo[0] + float(x - 2) * h, lo[1] + float(y - 2) * h, lo[2] + float(z - 2) * h}; };
  // hull of the voxels currently owned by `id` (boundary voxels only)
  auto hull_of = [&](const std::vector<uint32_t>& vox, int id, HullGeom& hg) {
    std::vector<std::array<float, 3>> corners;
    std::vector<uint64_t> keys;
    for (uint32_t v : vox) {
      int c[3];
      coords(v, c);
      bool boundary = false;
      const int nb[6][3] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
      for (const auto& d : nb) {
        const int x = c[0] + d[0], y = c[1] + d[1], z = c[2] + d[2];
        if (x < 0 || y < 0 || z < 0 || x >= dim[0] || y >= dim[1] || z >= dim[2] || owner[at(x, y, z)] != id) { boundary = true; break; }
      }
      if (!boundary) continue;
      for (int k = 0; k < 8; ++k) keys.push_back((uint64_t(c[2] + ((k >> 2) & 1)) << 40) | (uint64_t(c[1] + ((k >> 1) & 1)) << 20) | uint64_t(c[0] + (k & 1)));
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    for (uint64_t k : keys) corners.push_back(corner_pos(int(k & 0xFFFFF), int((k >> 20) & 0xFFFFF), int(k >> 40)));
    return part_hull(corners, hg);
  };
  struct PartInfo { HullGeom hull; bool ok = false; float waste = 0, ratio = 0; };
  std::vector<PartInfo> info(1);
  const float vox = h * h * h;
  auto evaluate = [&](int id) {
    PartInfo& pi = info[size_t(id)];
    pi.ok = hull_of(parts[size_t(id)], id, pi.hull);
    const float vv = float(parts[size_t(id)].size()) * vox;
    pi.waste = pi.ok ? std::max(pi.hull.volume - vv, 0.f) : 0.f;
    pi.ratio = pi.ok && pi.hull.volume > 0 ? pi.waste / pi.hull.volume : 0.f;
  };
  evaluate(0);
  while (int(parts.size()) < st.max_hulls) {
    int worst = -1;
    for (size_t i = 0; i < parts.size(); ++i)
      if (info[i].ok && info[i].ratio > st.concavity && parts[i].size() >= 2 && (worst < 0 || info[i].waste > info[size_t(worst)].waste)) worst = int(i);
    if (worst < 0) break;
    const std::vector<uint32_t> vox_list = parts[size_t(worst)];
    int bmin[3] = {1 << 30, 1 << 30, 1 << 30}, bmax[3] = {-1, -1, -1};
    for (uint32_t v : vox_list) { int c[3]; coords(v, c); for (int k = 0; k < 3; ++k) { bmin[k] = std::min(bmin[k], c[k]); bmax[k] = std::max(bmax[k], c[k]); } }
    const int nid = int(parts.size());
    float best_score = 1e30f;
    int best_axis = -1, best_cut = 0;
    for (int axis = 0; axis < 3; ++axis) {
      const int span = bmax[axis] - bmin[axis];
      if (span < 1) continue;
      const int ncand = std::min(span, 8);
      int last = -1;
      for (int ci = 1; ci <= ncand; ++ci) {
        const int cut = bmin[axis] + std::max(1, int(std::lround(float(span) * float(ci) / float(ncand + 1))));
        if (cut == last || cut > bmax[axis]) continue;
        last = cut;
        std::vector<uint32_t> left, right;
        for (uint32_t v : vox_list) { int c[3]; coords(v, c); (c[axis] < cut ? left : right).push_back(v); }
        if (left.empty() || right.empty()) continue;
        for (uint32_t v : right) owner[v] = nid;
        HullGeom hl, hr;
        const bool okl = hull_of(left, worst, hl), okr = hull_of(right, nid, hr);
        for (uint32_t v : right) owner[v] = worst;
        if (!okl || !okr) continue;
        const float score = hl.volume + hr.volume;
        if (score < best_score) { best_score = score; best_axis = axis; best_cut = cut; }
      }
    }
    if (best_axis < 0) { info[size_t(worst)].ratio = 0; continue; }  // cannot be split: give up on this one
    std::vector<uint32_t> left, right;
    for (uint32_t v : vox_list) { int c[3]; coords(v, c); (c[best_axis] < best_cut ? left : right).push_back(v); }
    parts[size_t(worst)] = left;
    parts.push_back(right);
    info.emplace_back();
    for (uint32_t v : right) owner[v] = nid;
    evaluate(worst);
    evaluate(nid);
  }
  for (size_t i = 0; i < parts.size(); ++i) {
    if (!info[i].ok) continue;
    out.push_back({std::move(info[i].hull), float(parts[i].size()) * vox});
  }
  return !out.empty();
}
}  // namespace ignis
