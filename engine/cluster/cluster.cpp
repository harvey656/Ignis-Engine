#include "cluster/cluster.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace ignis::cluster {

namespace {

uint32_t part1by2(uint32_t x) {
  x &= 0x3ff;
  x = (x | (x << 16)) & 0x030000ff;
  x = (x | (x << 8)) & 0x0300f00f;
  x = (x | (x << 4)) & 0x030c30c3;
  x = (x | (x << 2)) & 0x09249249;
  return x;
}
uint32_t morton(const float p[3], const float lo[3], const float inv[3]) {
  uint32_t q[3];
  for (int a = 0; a < 3; ++a) q[a] = uint32_t(std::clamp((p[a] - lo[a]) * inv[a], 0.f, 1.f) * 1023.f);
  return part1by2(q[0]) | (part1by2(q[1]) << 1) | (part1by2(q[2]) << 2);
}

struct Sphere { float c[3] = {}, r = 0.f; };
Sphere merge(const Sphere& a, const Sphere& b) {
  float d[3] = {b.c[0] - a.c[0], b.c[1] - a.c[1], b.c[2] - a.c[2]};
  const float dl = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (dl + b.r <= a.r) return a;
  if (dl + a.r <= b.r) return b;
  Sphere s;
  s.r = 0.5f * (dl + a.r + b.r);
  const float t = dl > 1e-12f ? (s.r - a.r) / dl : 0.f;
  for (int i = 0; i < 3; ++i) s.c[i] = a.c[i] + d[i] * t;
  return s;
}

// ---- quadric edge-collapse simplification of one group (border and seam vertices stay where they are) ----------------------------------
struct Quadric {
  double a[10] = {};  // symmetric 4x4: xx xy xz xw yy yz yw zz zw ww
  void add_plane(double nx, double ny, double nz, double d) {
    a[0] += nx * nx; a[1] += nx * ny; a[2] += nx * nz; a[3] += nx * d;
    a[4] += ny * ny; a[5] += ny * nz; a[6] += ny * d;
    a[7] += nz * nz; a[8] += nz * d; a[9] += d * d;
    w += 1.0;
  }
  Quadric operator+(const Quadric& o) const { Quadric r; for (int i = 0; i < 10; ++i) r.a[i] = a[i] + o.a[i]; r.w = w + o.w; return r; }
  double eval(const double p[3]) const {
    return a[0] * p[0] * p[0] + 2 * a[1] * p[0] * p[1] + 2 * a[2] * p[0] * p[2] + 2 * a[3] * p[0] + a[4] * p[1] * p[1] + 2 * a[5] * p[1] * p[2] + 2 * a[6] * p[1] +
           a[7] * p[2] * p[2] + 2 * a[8] * p[2] + a[9];
  }
  double w = 0.0;
};

struct Simplified { std::vector<uint32_t> tris; float error = 0.f; };

Simplified simplify(const std::vector<Vertex>& verts, const std::vector<uint32_t>& tris, const std::vector<char>& seam, size_t target_tris) {
  Simplified out;
  // local vertex ids
  std::unordered_map<uint32_t, uint32_t> local;
  std::vector<uint32_t> global;
  std::vector<uint32_t> lt(tris.size());
  for (size_t i = 0; i < tris.size(); ++i) {
    auto it = local.find(tris[i]);
    if (it == local.end()) { it = local.emplace(tris[i], uint32_t(global.size())).first; global.push_back(tris[i]); }
    lt[i] = it->second;
  }
  const size_t n = global.size(), T = tris.size() / 3;
  std::vector<std::array<double, 3>> pos(n);
  for (size_t i = 0; i < n; ++i) for (int a = 0; a < 3; ++a) pos[i][size_t(a)] = verts[global[i]].pos[a];
  // locked: border of the group (edge used once) or seam vertex
  std::vector<char> locked(n, 0);
  {
    std::map<std::pair<uint32_t, uint32_t>, int> ec;
    for (size_t t = 0; t < T; ++t)
      for (int e = 0; e < 3; ++e) {
        uint32_t a = lt[t * 3 + size_t(e)], b = lt[t * 3 + size_t((e + 1) % 3)];
        if (a > b) std::swap(a, b);
        ++ec[{a, b}];
      }
    for (const auto& kv : ec) if (kv.second != 2) locked[kv.first.first] = locked[kv.first.second] = 1;  // border, or non-manifold: do not touch
    for (size_t i = 0; i < n; ++i) if (seam[global[i]]) locked[i] = 1;
  }
  std::vector<char> alive(T, 1);
  std::vector<std::vector<uint32_t>> vt(n);
  std::vector<Quadric> Q(n);
  for (size_t t = 0; t < T; ++t) {
    const auto &p0 = pos[lt[t * 3]], &p1 = pos[lt[t * 3 + 1]], &p2 = pos[lt[t * 3 + 2]];
    const double e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]}, e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
    double nrm[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const double len = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
    for (int k = 0; k < 3; ++k) vt[lt[t * 3 + size_t(k)]].push_back(uint32_t(t));
    if (len < 1e-18) continue;
    for (double& c : nrm) c /= len;
    const double d = -(nrm[0] * p0[0] + nrm[1] * p0[1] + nrm[2] * p0[2]);
    for (int k = 0; k < 3; ++k) Q[lt[t * 3 + size_t(k)]].add_plane(nrm[0], nrm[1], nrm[2], d);
  }
  struct Cand { double cost; uint32_t from, to, vf, vto; bool operator<(const Cand& o) const { return cost > o.cost; } };
  std::vector<uint32_t> version(n, 0);
  std::vector<char> removed(n, 0);
  std::priority_queue<Cand> heap;
  auto push_edge = [&](uint32_t u, uint32_t v) {
    double best = 1e300;
    uint32_t from = 0, to = 0;
    const Quadric s = Q[u] + Q[v];
    if (!locked[u]) { const double c = s.eval(pos[v].data()); if (c < best) { best = c; from = u; to = v; } }
    if (!locked[v]) { const double c = s.eval(pos[u].data()); if (c < best) { best = c; from = v; to = u; } }
    if (best < 1e299) heap.push({std::max(best, 0.0), from, to, version[from], version[to]});
  };
  {
    std::unordered_set<uint64_t> seen;
    for (size_t t = 0; t < T; ++t)
      for (int e = 0; e < 3; ++e) {
        uint32_t a = lt[t * 3 + size_t(e)], b = lt[t * 3 + size_t((e + 1) % 3)];
        if (a > b) std::swap(a, b);
        if (seen.insert((uint64_t(a) << 32) | b).second) push_edge(a, b);
      }
  }
  size_t alive_tris = T;
  double max_cost = 0.0;
  auto tri_has = [&](uint32_t t, uint32_t v) { return lt[t * 3] == v || lt[t * 3 + 1] == v || lt[t * 3 + 2] == v; };
  while (alive_tris > target_tris && !heap.empty()) {
    const Cand c = heap.top();
    heap.pop();
    if (removed[c.from] || removed[c.to] || c.vf != version[c.from] || c.vto != version[c.to]) continue;
    const uint32_t from = c.from, to = c.to;
    // link condition: the triangles around `from` and `to` share exactly the vertices opposite the shared edge
    std::unordered_set<uint32_t> nf, nt;
    size_t shared_tris = 0;
    bool flips = false;
    for (uint32_t t : vt[from]) {
      if (!alive[t]) continue;
      if (tri_has(t, to)) { ++shared_tris; continue; }
      for (int k = 0; k < 3; ++k) if (lt[t * 3 + size_t(k)] != from) nf.insert(lt[t * 3 + size_t(k)]);
      // the triangle after moving `from` onto `to` must keep its orientation
      double p[3][3];
      for (int k = 0; k < 3; ++k) { const uint32_t v = lt[t * 3 + size_t(k)] == from ? to : lt[t * 3 + size_t(k)]; for (int a = 0; a < 3; ++a) p[k][a] = pos[v][size_t(a)]; }
      const double o0[3] = {pos[lt[t * 3 + 1]][0] - pos[lt[t * 3]][0], pos[lt[t * 3 + 1]][1] - pos[lt[t * 3]][1], pos[lt[t * 3 + 1]][2] - pos[lt[t * 3]][2]};
      const double o1[3] = {pos[lt[t * 3 + 2]][0] - pos[lt[t * 3]][0], pos[lt[t * 3 + 2]][1] - pos[lt[t * 3]][1], pos[lt[t * 3 + 2]][2] - pos[lt[t * 3]][2]};
      const double n0[3] = {o0[1] * o1[2] - o0[2] * o1[1], o0[2] * o1[0] - o0[0] * o1[2], o0[0] * o1[1] - o0[1] * o1[0]};
      const double q0[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]}, q1[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
      const double n1[3] = {q0[1] * q1[2] - q0[2] * q1[1], q0[2] * q1[0] - q0[0] * q1[2], q0[0] * q1[1] - q0[1] * q1[0]};
      const double l0 = std::sqrt(n0[0] * n0[0] + n0[1] * n0[1] + n0[2] * n0[2]), l1 = std::sqrt(n1[0] * n1[0] + n1[1] * n1[1] + n1[2] * n1[2]);
      if (l1 < 1e-14 || (l0 > 1e-14 && (n0[0] * n1[0] + n0[1] * n1[1] + n0[2] * n1[2]) / (l0 * l1) < 0.2)) { flips = true; break; }
    }
    if (flips) continue;
    for (uint32_t t : vt[to]) {
      if (!alive[t] || tri_has(t, from)) continue;
      for (int k = 0; k < 3; ++k) if (lt[t * 3 + size_t(k)] != to) nt.insert(lt[t * 3 + size_t(k)]);
    }
    size_t common = 0;
    for (uint32_t v : nf) if (nt.count(v)) ++common;
    // vertices adjacent to both, excluding the edge's own tris: the opposite vertices of the shared triangles are in nf/nt only via the other tris, so allow <= shared_tris
    if (shared_tris == 0 || common > shared_tris) continue;
    // collapse
    max_cost = std::max(max_cost, c.cost / std::max(1.0, (Q[from] + Q[to]).w));
    for (uint32_t t : vt[from]) {
      if (!alive[t]) continue;
      if (tri_has(t, to)) { alive[t] = 0; --alive_tris; continue; }
      for (int k = 0; k < 3; ++k) if (lt[t * 3 + size_t(k)] == from) lt[t * 3 + size_t(k)] = to;
      vt[to].push_back(t);
    }
    removed[from] = 1;
    Q[to] = Q[to] + Q[from];
    ++version[to];
    std::unordered_set<uint32_t> nb;
    for (uint32_t t : vt[to]) if (alive[t]) for (int k = 0; k < 3; ++k) if (lt[t * 3 + size_t(k)] != to) nb.insert(lt[t * 3 + size_t(k)]);
    for (uint32_t v : nb) push_edge(to, v);
  }
  for (size_t t = 0; t < T; ++t)
    if (alive[t]) for (int k = 0; k < 3; ++k) out.tris.push_back(global[lt[t * 3 + size_t(k)]]);
  out.error = float(std::sqrt(max_cost));
  return out;
}

struct Work {
  uint32_t first_index = 0, index_count = 0;  // in the output index array
  Sphere sphere;
  float error = 0.f;
  uint32_t material = 0;
  uint32_t slot = 0;                          // index in ClusterMesh::clusters
};

Sphere sphere_of(const std::vector<Vertex>& v, const uint32_t* idx, size_t n) {
  float c[3] = {};
  for (size_t i = 0; i < n; ++i) for (int a = 0; a < 3; ++a) c[a] += v[idx[i]].pos[a];
  Sphere s;
  for (int a = 0; a < 3; ++a) s.c[a] = n ? c[a] / float(n) : 0.f;
  for (size_t i = 0; i < n; ++i) {
    float d2 = 0.f;
    for (int a = 0; a < 3; ++a) { const float d = v[idx[i]].pos[a] - s.c[a]; d2 += d * d; }
    s.r = std::max(s.r, std::sqrt(d2));
  }
  s.r *= 1.0001f;
  s.r += 1e-6f;
  return s;
}

// Splits triangles (flattened indices) into clusters of at most kMaxClusterTris by Morton order of the centroids.
void split_tris(const std::vector<Vertex>& v, const std::vector<uint32_t>& tris, std::vector<std::vector<uint32_t>>* out) {
  const size_t T = tris.size() / 3;
  if (!T) return;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  std::vector<std::array<float, 3>> cen(T);
  for (size_t t = 0; t < T; ++t)
    for (int a = 0; a < 3; ++a) {
      float c = 0.f;
      for (int k = 0; k < 3; ++k) c += v[tris[t * 3 + size_t(k)]].pos[a];
      cen[t][size_t(a)] = c / 3.f;
      lo[a] = std::min(lo[a], cen[t][size_t(a)]); hi[a] = std::max(hi[a], cen[t][size_t(a)]);
    }
  float inv[3];
  for (int a = 0; a < 3; ++a) inv[a] = hi[a] > lo[a] ? 1.f / (hi[a] - lo[a]) : 0.f;
  std::vector<std::pair<uint32_t, uint32_t>> order(T);
  for (size_t t = 0; t < T; ++t) order[t] = {morton(cen[t].data(), lo, inv), uint32_t(t)};
  std::sort(order.begin(), order.end());
  const size_t nc = (T + kMaxClusterTris - 1) / kMaxClusterTris, per = (T + nc - 1) / nc;
  for (size_t c = 0; c < nc; ++c) {
    std::vector<uint32_t> cl;
    for (size_t i = c * per; i < std::min(T, (c + 1) * per); ++i) for (int k = 0; k < 3; ++k) cl.push_back(tris[order[i].second * 3 + size_t(k)]);
    out->push_back(std::move(cl));
  }
}
}  // namespace

float projected_error(float error, const float center[3], float radius, const float camera[3], float scale) {
  const float d[3] = {camera[0] - center[0], camera[1] - center[1], camera[2] - center[2]};
  const float dist = std::max(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) - radius, 1e-4f);
  return error / dist * scale;
}

ClusterMesh build_cluster_mesh(const MeshData& mesh, const BuildOptions& opt) {
  ClusterMesh out;
  out.vertices = mesh.vertices;
  const std::vector<Vertex>& V = out.vertices;
  if (V.empty() || mesh.indices.size() < 3) return out;
  for (int a = 0; a < 3; ++a) { out.bmin[a] = 1e30f; out.bmax[a] = -1e30f; }
  for (const Vertex& v : V) for (int a = 0; a < 3; ++a) { out.bmin[a] = std::min(out.bmin[a], v.pos[a]); out.bmax[a] = std::max(out.bmax[a], v.pos[a]); }
  // seam vertices: the same position under several indices (uv / normal splits) are never moved, so the surface stays closed where attributes differ
  std::vector<char> seam(V.size(), 0);
  {
    std::map<std::array<float, 3>, uint32_t> first;
    for (uint32_t i = 0; i < V.size(); ++i) {
      const std::array<float, 3> k = {V[i].pos[0], V[i].pos[1], V[i].pos[2]};
      auto it = first.find(k);
      if (it == first.end()) first.emplace(k, i);
      else seam[i] = seam[it->second] = 1;
    }
  }
  std::vector<Work> cur;
  auto add_cluster = [&](const std::vector<uint32_t>& tris, const Sphere& s, float error, uint32_t level, uint32_t material, std::vector<Cluster>* dst_clusters,
                         std::vector<uint32_t>* dst_idx, size_t idx_base, std::vector<Work>* dst_work) {
    Cluster c;
    c.first_index = uint32_t(idx_base + dst_idx->size());
    c.index_count = uint32_t(tris.size());
    std::memcpy(c.center, s.c, 12);
    c.radius = s.r;
    c.error = error;
    c.level = level;
    c.material = material;
    dst_idx->insert(dst_idx->end(), tris.begin(), tris.end());
    Work w;
    w.first_index = c.first_index; w.index_count = c.index_count; w.sphere = s; w.error = error; w.material = material;
    w.slot = uint32_t(dst_clusters->size());
    dst_clusters->push_back(c);
    if (dst_work) dst_work->push_back(w);
  };
  // level 0: per submesh (or the whole mesh) Morton-ordered clusters
  {
    std::vector<std::pair<size_t, size_t>> ranges;  // [first index, count)
    std::vector<uint32_t> mats;
    std::vector<int32_t> bases;
    if (mesh.submeshes.empty()) { ranges.push_back({0, mesh.indices.size()}); mats.push_back(0); bases.push_back(0); }
    for (const SubMesh& sm : mesh.submeshes) { ranges.push_back({sm.first_index, sm.index_count}); mats.push_back(sm.material); bases.push_back(sm.base_vertex); }
    for (size_t r = 0; r < ranges.size(); ++r) {
      const size_t lo_i = std::min(mesh.indices.size(), ranges[r].first), hi_i = std::min(mesh.indices.size(), ranges[r].first + ranges[r].second);
      std::vector<uint32_t> tris(mesh.indices.begin() + long(lo_i), mesh.indices.begin() + long(hi_i));
      tris.resize(tris.size() / 3 * 3);
      for (uint32_t& i : tris) i = uint32_t(int64_t(i) + bases[r]);
      std::vector<std::vector<uint32_t>> cls;
      split_tris(V, tris, &cls);
      for (auto& cl : cls) add_cluster(cl, sphere_of(V, cl.data(), cl.size()), 0.f, 0, mats[r], &out.clusters, &out.indices, 0, &cur);
    }
  }
  out.leaf_clusters = uint32_t(out.clusters.size());
  out.levels = 1;
  uint32_t level = 0;
  while (cur.size() > 1) {
    ++level;
    // ---- group clusters of one material that touch (greedy by shared vertices) ----
    std::unordered_map<uint32_t, std::vector<uint32_t>> by_vertex;  // vertex -> cluster work ids
    for (uint32_t w = 0; w < cur.size(); ++w) {
      std::unordered_set<uint32_t> vs(out.indices.begin() + cur[w].first_index, out.indices.begin() + cur[w].first_index + cur[w].index_count);
      for (uint32_t v : vs) by_vertex[v].push_back(w);
    }
    std::vector<std::map<uint32_t, uint32_t>> adj(cur.size());
    for (const auto& kv : by_vertex)
      for (uint32_t a : kv.second) for (uint32_t b : kv.second) if (a != b && cur[a].material == cur[b].material) ++adj[a][b];
    std::vector<char> taken(cur.size(), 0);
    std::vector<std::vector<uint32_t>> groups;
    for (uint32_t s = 0; s < cur.size(); ++s) {
      if (taken[s]) continue;
      std::vector<uint32_t> g = {s};
      taken[s] = 1;
      while (g.size() < opt.group_size) {
        uint32_t best = ~0u, best_w = 0;
        for (uint32_t m : g) for (const auto& kv : adj[m]) if (!taken[kv.first] && kv.second > best_w) { best_w = kv.second; best = kv.first; }
        if (best == ~0u) break;
        taken[best] = 1;
        g.push_back(best);
      }
      groups.push_back(std::move(g));
    }
    // ---- simplify each group, split into new clusters (built aside: a level that does not shrink is dropped) ----
    std::vector<Cluster> new_clusters;
    std::vector<uint32_t> new_idx;
    std::vector<Work> next;
    struct ParentInfo { Sphere s; float err; };
    std::vector<std::pair<std::vector<uint32_t>, ParentInfo>> parents_of;  // children work ids -> their group's sphere / error
    size_t tris_before = 0, tris_after = 0;
    for (const auto& g : groups) {
      std::vector<uint32_t> tris;
      Sphere gs = cur[g[0]].sphere;
      float child_err = 0.f;
      for (uint32_t w : g) {
        tris.insert(tris.end(), out.indices.begin() + cur[w].first_index, out.indices.begin() + cur[w].first_index + cur[w].index_count);
        gs = merge(gs, cur[w].sphere);
        child_err = std::max(child_err, cur[w].error);
      }
      gs.r = gs.r * 1.0001f + 1e-6f;
      tris_before += tris.size() / 3;
      std::vector<uint32_t> out_tris = tris;
      float err = 0.f;
      if (g.size() > 1) {
        Simplified sres = simplify(V, tris, seam, std::max<size_t>(1, size_t(std::ceil(double(tris.size() / 3) * opt.simplify_ratio))));
        if (sres.tris.size() < tris.size()) { out_tris = std::move(sres.tris); err = sres.error; }
      }
      const float group_err = child_err + err;
      tris_after += out_tris.size() / 3;
      std::vector<std::vector<uint32_t>> cls;
      split_tris(V, out_tris, &cls);
      for (auto& cl : cls) add_cluster(cl, gs, group_err, level, cur[g[0]].material, &new_clusters, &new_idx, out.indices.size(), &next);
      parents_of.push_back({g, {gs, group_err}});
    }
    if (tris_after * 10 > tris_before * 9 || next.size() >= cur.size()) break;  // no real reduction (locked borders): stop, the current clusters are the roots
    for (const auto& pg : parents_of)
      for (uint32_t w : pg.first) {
        Cluster& c = out.clusters[cur[w].slot];
        std::memcpy(c.parent_center, pg.second.s.c, 12);
        c.parent_radius = pg.second.s.r;
        c.parent_error = pg.second.err;
      }
    const uint32_t slot_base = uint32_t(out.clusters.size());
    out.indices.insert(out.indices.end(), new_idx.begin(), new_idx.end());
    for (Cluster& c : new_clusters) out.clusters.push_back(c);
    for (Work& w : next) w.slot += slot_base;
    cur = std::move(next);
    out.levels = level + 1;
  }
  return out;
}

void select_clusters(const ClusterMesh& m, const float camera[3], float scale, float max_pixels, std::vector<uint32_t>* out) {
  out->clear();
  for (uint32_t i = 0; i < m.clusters.size(); ++i) {
    const Cluster& c = m.clusters[i];
    if (projected_error(c.error, c.center, c.radius, camera, scale) > max_pixels) continue;
    if (c.parent_error != std::numeric_limits<float>::max() && projected_error(c.parent_error, c.parent_center, c.parent_radius, camera, scale) <= max_pixels) continue;
    out->push_back(i);
  }
}

bool clusterize(MeshData* mesh, const BuildOptions& opt) {
  if (!mesh || mesh->vertices.empty() || mesh->indices.size() < 3 || !mesh->skin.empty() || !mesh->morphs.empty()) return false;
  if (!mesh->clusters.empty()) return true;  // already done
  std::vector<SubMesh> subs = mesh->submeshes;
  if (subs.empty()) {
    SubMesh s;
    s.index_count = uint32_t(mesh->indices.size());
    for (int a = 0; a < 3; ++a) { s.bmin[a] = 1e30f; s.bmax[a] = -1e30f; }
    for (const Vertex& v : mesh->vertices) for (int a = 0; a < 3; ++a) { s.bmin[a] = std::min(s.bmin[a], v.pos[a]); s.bmax[a] = std::max(s.bmax[a], v.pos[a]); }
    subs.push_back(s);
  }
  std::vector<uint32_t> indices;
  std::vector<ClusterInfo> infos;
  std::vector<uint8_t> levels;
  for (SubMesh& sm : subs) {
    MeshData part;
    part.vertices = mesh->vertices;
    part.indices = mesh->indices;
    part.submeshes.assign(1, sm);
    const ClusterMesh cm = build_cluster_mesh(part, opt);
    const uint32_t base = uint32_t(indices.size());
    sm.cluster_first = uint32_t(infos.size());
    sm.cluster_count = uint32_t(cm.clusters.size());
    sm.first_index = base;
    sm.base_vertex = 0;
    uint32_t leaf = 0;
    for (uint32_t i = 0; i < cm.clusters.size(); ++i) {
      const Cluster& c = cm.clusters[i];
      if (i < cm.leaf_clusters) leaf += c.index_count;
      ClusterInfo ci{};
      std::memcpy(ci.center, c.center, 12);
      ci.radius = c.radius;
      std::memcpy(ci.parent_center, c.parent_center, 12);
      ci.parent_radius = c.parent_radius;
      ci.error = c.error;
      ci.parent_error = c.parent_error;
      ci.first_index = base + c.first_index;
      ci.index_count = c.index_count;
      infos.push_back(ci);
      levels.push_back(uint8_t(std::min<uint32_t>(c.level, 255)));
    }
    sm.index_count = leaf;
    indices.insert(indices.end(), cm.indices.begin(), cm.indices.end());
  }
  mesh->indices = std::move(indices);
  mesh->submeshes = std::move(subs);
  clear_lods(*mesh);   // the cluster hierarchy is its own level of detail
  mesh->clusters = std::move(infos);
  mesh->cluster_level = std::move(levels);
  return true;
}

size_t clusterize_assets(SceneAssets* assets, uint32_t min_triangles, const BuildOptions& opt) {
  size_t n = 0;
  for (MeshData& m : assets->meshes)
    if (m.indices.size() / 3 >= min_triangles && clusterize(&m, opt)) ++n;
  return n;
}

}  // namespace ignis::cluster
