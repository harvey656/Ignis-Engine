#include "asset/mesh_lod.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace ignis {

namespace {

struct Quadric {
  double a[10] = {};  // symmetric 4x4: xx xy xz xw yy yz yw zz zw ww
  void add_plane(const double n[3], double d, double w) {
    a[0] += w * n[0] * n[0]; a[1] += w * n[0] * n[1]; a[2] += w * n[0] * n[2]; a[3] += w * n[0] * d;
    a[4] += w * n[1] * n[1]; a[5] += w * n[1] * n[2]; a[6] += w * n[1] * d;
    a[7] += w * n[2] * n[2]; a[8] += w * n[2] * d; a[9] += w * d * d;
  }
  void add(const Quadric& o) { for (int i = 0; i < 10; ++i) a[i] += o.a[i]; }
  double eval(const double p[3]) const {
    return a[0] * p[0] * p[0] + 2 * a[1] * p[0] * p[1] + 2 * a[2] * p[0] * p[2] + 2 * a[3] * p[0] + a[4] * p[1] * p[1] + 2 * a[5] * p[1] * p[2] + 2 * a[6] * p[1] +
           a[7] * p[2] * p[2] + 2 * a[8] * p[2] + a[9];
  }
};

uint64_t edge_key(uint32_t a, uint32_t b) { return a < b ? (uint64_t(a) << 32 | b) : (uint64_t(b) << 32 | a); }

class Simplifier {
 public:
  Simplifier(const float* pos, size_t nv, const std::vector<uint32_t>& idx) : corner_(idx) {
    // weld positions (bit-exact: exporters write seam copies with identical coordinates)
    struct Key { float x, y, z; bool operator==(const Key& o) const { return std::memcmp(this, &o, sizeof *this) == 0; } };
    struct Hash { size_t operator()(const Key& k) const { uint32_t b[3]; std::memcpy(b, &k, 12); return size_t(b[0] * 73856093u ^ b[1] * 19349663u ^ b[2] * 83492791u); } };
    std::unordered_map<Key, uint32_t, Hash> weld;
    pid_.resize(nv);
    for (size_t v = 0; v < nv; ++v) {
      Key k{pos[v * 3] + 0.f, pos[v * 3 + 1] + 0.f, pos[v * 3 + 2] + 0.f};   // + 0.f: -0 and +0 weld
      auto [it, fresh] = weld.emplace(k, uint32_t(p_.size()));
      if (fresh) p_.push_back({double(k.x), double(k.y), double(k.z)});
      pid_[v] = it->second;
    }
    const size_t np = p_.size(), T = idx.size() / 3;
    // topology on positions
    alive_.assign(T, 1);
    tris_.resize(np);
    Q_.resize(np);
    std::unordered_map<uint64_t, int> use;
    for (size_t t = 0; t < T; ++t) {
      const uint32_t a = P(t, 0), b = P(t, 1), c = P(t, 2);
      if (a == b || b == c || a == c) { alive_[t] = 0; continue; }   // degenerate in the file: dropped
      ++alive_count_;
      for (int k = 0; k < 3; ++k) tris_[P(t, k)].push_back(uint32_t(t));
      ++use[edge_key(a, b)]; ++use[edge_key(b, c)]; ++use[edge_key(c, a)];
      double n[3];
      const double area2 = normal(a, b, c, n);
      if (area2 <= 0) continue;
      const double d = -(n[0] * p_[a][0] + n[1] * p_[a][1] + n[2] * p_[a][2]);
      for (int k = 0; k < 3; ++k) Q_[P(t, k)].add_plane(n, d, area2 * 0.5);
    }
    locked_.assign(np, 0);
    border_.assign(np, 0);
    double diag2 = 0;
    {
      double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
      for (const auto& q : p_) for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], q[size_t(a)]); hi[a] = std::max(hi[a], q[size_t(a)]); }
      for (int a = 0; a < 3; ++a) diag2 += (hi[a] - lo[a]) * (hi[a] - lo[a]);
    }
    for (const auto& [key, n] : use) {
      const uint32_t a = uint32_t(key >> 32), b = uint32_t(key);
      if (n > 2) locked_[a] = locked_[b] = 1;          // non-manifold: leave alone
      else if (n == 1) { border_[a] = border_[b] = 1; border_edges_.insert(key); }
    }
    // border edges keep their place: a plane through the edge, perpendicular to its face, weighted heavily
    for (size_t t = 0; t < T; ++t) {
      if (!alive_[t]) continue;
      double fn[3];
      if (normal(P(t, 0), P(t, 1), P(t, 2), fn) <= 0) continue;
      for (int k = 0; k < 3; ++k) {
        const uint32_t a = P(t, k), b = P(t, (k + 1) % 3);
        if (!border_edges_.count(edge_key(a, b))) continue;
        const double e[3] = {p_[b][0] - p_[a][0], p_[b][1] - p_[a][1], p_[b][2] - p_[a][2]};
        double n[3] = {e[1] * fn[2] - e[2] * fn[1], e[2] * fn[0] - e[0] * fn[2], e[0] * fn[1] - e[1] * fn[0]};
        const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l <= 0) continue;
        for (double& c : n) c /= l;
        const double d = -(n[0] * p_[a][0] + n[1] * p_[a][1] + n[2] * p_[a][2]);
        const double w = (e[0] * e[0] + e[1] * e[1] + e[2] * e[2]) * 10.0 + diag2 * 1e-12;
        Q_[a].add_plane(n, d, w);
        Q_[b].add_plane(n, d, w);
      }
    }
    version_.assign(np, 0);
    removed_.assign(np, 0);
    std::unordered_set<uint64_t> seen;
    for (size_t t = 0; t < T; ++t) {
      if (!alive_[t]) continue;
      for (int k = 0; k < 3; ++k) {
        const uint32_t a = P(t, k), b = P(t, (k + 1) % 3);
        if (seen.insert(edge_key(a, b)).second) push(a, b);
      }
    }
  }

  size_t alive() const { return alive_count_; }
  double max_error() const { return std::sqrt(std::max(max_cost_, 0.0)); }

  // Collapses until at most `target` triangles are left or nothing more is allowed.
  void run(size_t target) {
    while (alive_count_ > target && !heap_.empty()) {
      const Cand c = heap_.top();
      heap_.pop();
      if (removed_[c.from] || removed_[c.to] || c.vf != version_[c.from] || c.vt != version_[c.to]) continue;
      collapse(c);
    }
  }

  std::vector<uint32_t> indices() const {
    std::vector<uint32_t> out;
    out.reserve(alive_count_ * 3);
    for (size_t t = 0; t < alive_.size(); ++t)
      if (alive_[t]) for (int k = 0; k < 3; ++k) out.push_back(corner_[t * 3 + size_t(k)]);
    return out;
  }

 private:
  struct Cand {
    double cost;
    uint32_t from, to, vf, vt;
    bool operator<(const Cand& o) const { return cost > o.cost; }
  };

  uint32_t P(size_t t, int k) const { return pid_[corner_[t * 3 + size_t(k)]]; }

  double normal(uint32_t a, uint32_t b, uint32_t c, double n[3]) const {
    const double e1[3] = {p_[b][0] - p_[a][0], p_[b][1] - p_[a][1], p_[b][2] - p_[a][2]};
    const double e2[3] = {p_[c][0] - p_[a][0], p_[c][1] - p_[a][1], p_[c][2] - p_[a][2]};
    n[0] = e1[1] * e2[2] - e1[2] * e2[1];
    n[1] = e1[2] * e2[0] - e1[0] * e2[2];
    n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l < 1e-30) return 0;
    for (int i = 0; i < 3; ++i) n[i] /= l;
    return l;
  }

  bool movable(uint32_t u, uint32_t v) const {
    if (locked_[u]) return false;
    if (border_[u] && !border_edges_.count(edge_key(u, v))) return false;   // a border vertex only slides along the border
    return true;
  }

  void push(uint32_t a, uint32_t b) {
    Quadric s = Q_[a];
    s.add(Q_[b]);
    if (movable(a, b)) heap_.push({std::max(s.eval(p_[b].data()), 0.0), a, b, version_[a], version_[b]});
    if (movable(b, a)) heap_.push({std::max(s.eval(p_[a].data()), 0.0), b, a, version_[b], version_[a]});
  }

  bool has(size_t t, uint32_t p) const { return P(t, 0) == p || P(t, 1) == p || P(t, 2) == p; }

  void collapse(const Cand& c) {
    const uint32_t u = c.from, v = c.to;
    // corner remapping: a vertex at u goes to the vertex at v it shares a triangle on the edge with (the same side of any UV or normal
    // seam). A vertex at u with no such partner, or with two different ones, would carry its triangles across a seam: refused.
    std::unordered_map<uint32_t, uint32_t> remap;
    size_t shared = 0;
    for (uint32_t t : tris_[u]) {
      if (!alive_[t] || !has(t, v)) continue;
      ++shared;
      uint32_t a = ~0u, b = ~0u;
      for (int k = 0; k < 3; ++k) {
        const uint32_t cv = corner_[t * 3 + size_t(k)];
        if (pid_[cv] == u) a = cv; else if (pid_[cv] == v) b = cv;
      }
      auto [it, fresh] = remap.emplace(a, b);
      if (!fresh && it->second != b) return;
    }
    if (shared == 0) return;   // u and v are no longer joined by a triangle
    {
      std::unordered_set<uint32_t> targets;
      for (const auto& [from, to] : remap) if (!targets.insert(to).second) return;   // two seam copies would merge into one
    }
    std::unordered_set<uint32_t> nu, nv;
    for (uint32_t t : tris_[u]) {
      if (!alive_[t] || has(t, v)) continue;
      for (int k = 0; k < 3; ++k) {
        const uint32_t cv = corner_[t * 3 + size_t(k)];
        if (pid_[cv] == u) { if (!remap.count(cv)) return; }
        else nu.insert(pid_[cv]);
      }
      // no flips: the triangle with u moved to v keeps its facing
      double n0[3], n1[3];
      const uint32_t q[3] = {P(t, 0), P(t, 1), P(t, 2)};
      const double a0 = normal(q[0], q[1], q[2], n0);
      const uint32_t r[3] = {q[0] == u ? v : q[0], q[1] == u ? v : q[1], q[2] == u ? v : q[2]};
      const double a1 = normal(r[0], r[1], r[2], n1);
      if (a1 <= 0 || (a0 > 0 && n0[0] * n1[0] + n0[1] * n1[1] + n0[2] * n1[2] < 0.25)) return;
    }
    for (uint32_t t : tris_[v]) {
      if (!alive_[t] || has(t, u)) continue;
      for (int k = 0; k < 3; ++k) if (P(t, k) != v) nv.insert(P(t, k));
    }
    // link condition: the only neighbours u and v share are the far corners of the triangles on the edge
    size_t common = 0;
    for (uint32_t w : nu) if (nv.count(w)) ++common;
    if (common > shared) return;
    // apply
    max_cost_ = std::max(max_cost_, c.cost / std::max(1e-30, area_of(u) + area_of(v)));
    for (uint32_t t : tris_[u]) {
      if (!alive_[t]) continue;
      if (has(t, v)) { alive_[t] = 0; --alive_count_; continue; }
      for (int k = 0; k < 3; ++k) {
        uint32_t& cv = corner_[t * 3 + size_t(k)];
        if (pid_[cv] == u) cv = remap[cv];
      }
      tris_[v].push_back(t);
    }
    removed_[u] = 1;
    Q_[v].add(Q_[u]);
    area_[v] = area_of(u) + area_of(v);
    if (border_[u]) {   // the border edges of u now run from v
      for (uint32_t w : nu) if (border_edges_.erase(edge_key(u, w))) border_edges_.insert(edge_key(v, w));
      border_edges_.erase(edge_key(u, v));
    }
    ++version_[v];
    std::unordered_set<uint32_t> nb;
    std::vector<uint32_t> keep;
    for (uint32_t t : tris_[v]) {
      if (!alive_[t]) continue;
      keep.push_back(t);
      for (int k = 0; k < 3; ++k) if (P(t, k) != v) nb.insert(P(t, k));
    }
    tris_[v].swap(keep);
    for (uint32_t w : nb) push(v, w);
  }

  double area_of(uint32_t p) {
    if (area_.empty()) {   // the summed face area around each position (normalises the quadric error to a distance)
      area_.assign(p_.size(), 0.0);
      for (size_t t = 0; t < alive_.size(); ++t) {
        double n[3];
        const double a2 = normal(P(t, 0), P(t, 1), P(t, 2), n);
        for (int k = 0; k < 3; ++k) area_[P(t, k)] += a2 * 0.5;
      }
    }
    return area_[p];
  }

  std::vector<uint32_t> corner_;            // current vertex of every triangle corner
  std::vector<uint32_t> pid_;               // per vertex: welded position
  std::vector<std::array<double, 3>> p_;    // per position
  std::vector<std::vector<uint32_t>> tris_; // triangles touching each position (may hold dead ones)
  std::vector<Quadric> Q_;
  std::vector<double> area_;
  std::vector<char> alive_, locked_, border_, removed_;
  std::unordered_set<uint64_t> border_edges_;
  std::vector<uint32_t> version_;
  std::priority_queue<Cand> heap_;
  size_t alive_count_ = 0;
  double max_cost_ = 0.0;
};

}  // namespace

std::vector<LodLevel> simplify_lods(const float* positions, const float* /*normals*/, const float* /*uvs*/, size_t vertex_count, const std::vector<uint32_t>& indices,
                                    const LodOptions& opt) {
  std::vector<LodLevel> out;
  if (!positions || vertex_count == 0 || indices.size() < 3 || opt.levels == 0) return out;
  for (uint32_t i : indices) if (i >= vertex_count) return out;
  const float reduction = std::clamp(opt.reduction, 0.05f, 0.95f);
  Simplifier s(positions, vertex_count, std::vector<uint32_t>(indices.begin(), indices.end() - std::ptrdiff_t(indices.size() % 3)));
  const size_t full = s.alive();
  size_t prev = full;
  double target = double(full);
  for (uint32_t l = 0; l < std::min(opt.levels, 8u); ++l) {
    target *= reduction;
    const size_t want = std::max<size_t>(size_t(target), opt.min_triangles);
    if (want >= prev) break;
    s.run(want);
    if (double(s.alive()) > double(prev) * 0.85) break;   // stuck: no worthwhile level left
    LodLevel lv;
    lv.indices = s.indices();
    lv.error = float(s.max_error());
    prev = s.alive();
    out.push_back(std::move(lv));
  }
  return out;
}

size_t generate_lods(gltf::Asset& asset, const LodOptions& opt) {
  size_t made = 0;
  for (gltf::Mesh& m : asset.meshes)
    for (gltf::Primitive& p : m.primitives) {
      p.lods.clear();
      const size_t nv = p.vertex_count();
      if (nv == 0 || p.indices.size() < 3) continue;
      const std::vector<LodLevel> levels = simplify_lods(p.positions.data(), p.normals.size() == nv * 3 ? p.normals.data() : nullptr,
                                                         p.uv0.size() == nv * 2 ? p.uv0.data() : nullptr, nv, p.indices, opt);
      float screen = opt.screen_size;
      for (const LodLevel& lv : levels) {
        gltf::Primitive::Lod l;
        l.indices = lv.indices;
        l.screen_size = screen;
        l.error = lv.error;
        p.lods.push_back(std::move(l));
        screen *= 0.5f;
        ++made;
      }
    }
  return made;
}

}  // namespace ignis
