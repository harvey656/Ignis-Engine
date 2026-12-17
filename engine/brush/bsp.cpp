#include "brush/bsp.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <numeric>
#include <unordered_map>

namespace ignis::brush {

namespace {

using W = std::vector<Vec3d>;

Vec3d operator+(Vec3d a, Vec3d b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3d operator-(Vec3d a, Vec3d b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3d operator*(Vec3d a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(Vec3d a, Vec3d b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3d cross(Vec3d a, Vec3d b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(Vec3d a) { return std::sqrt(dot(a, a)); }

struct Pl { Vec3d n; double d; };
double dist(const Pl& p, const Vec3d& v) { return dot(p.n, v) - p.d; }
Pl flip(const Pl& p) { return {p.n * -1.0, -p.d}; }

constexpr double kBuildEps = 1e-5;   // metres: vertices this close to a splitting plane count as on it
constexpr double kVisEps = 1e-3;     // metres: the portal flow keeps this much extra (errs on the visible side)

double now_ms() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Keeps the part of a convex polygon with dist <= eps.
W keep_back(const W& w, const Pl& p, double eps) {
  W out;
  const size_t n = w.size();
  if (n < 3) return out;
  out.reserve(n + 2);
  for (size_t i = 0; i < n; ++i) {
    const Vec3d a = w[i], b = w[(i + 1) % n];
    const double da = dist(p, a) - eps, db = dist(p, b) - eps;
    if (da <= 0) out.push_back(a);
    if ((da < 0 && db > 0) || (da > 0 && db < 0)) out.push_back(a + (b - a) * (da / (da - db)));
  }
  if (out.size() < 3) out.clear();
  return out;
}
W keep_front(const W& w, const Pl& p, double eps) { return keep_back(w, flip(p), eps); }

// 1 front, 2 back, 3 both, 0 on the plane (every vertex within eps).
int classify(const W& w, const Pl& p, double eps) {
  int s = 0;
  for (const Vec3d& v : w) {
    const double d = dist(p, v);
    if (d > eps) s |= 1;
    else if (d < -eps) s |= 2;
  }
  return s;
}

// Splits a polygon that spans the plane; vertices within eps go to both sides.
void split2(const W& w, const Pl& p, double eps, W* front, W* back) {
  front->clear();
  back->clear();
  const size_t n = w.size();
  for (size_t i = 0; i < n; ++i) {
    const Vec3d a = w[i], b = w[(i + 1) % n];
    const double da = dist(p, a), db = dist(p, b);
    if (da >= -eps) front->push_back(a);
    if (da <= eps) back->push_back(a);
    if ((da < -eps && db > eps) || (da > eps && db < -eps)) {
      const Vec3d x = a + (b - a) * (da / (da - db));
      front->push_back(x);
      back->push_back(x);
    }
  }
  if (front->size() < 3) front->clear();
  if (back->size() < 3) back->clear();
}

Vec3d newell(const W& p) {
  Vec3d n{};
  for (size_t i = 0; i < p.size(); ++i) {
    const Vec3d a = p[i], b = p[(i + 1) % p.size()];
    n.x += (a.y - b.y) * (a.z + b.z);
    n.y += (a.z - b.z) * (a.x + b.x);
    n.z += (a.x - b.x) * (a.y + b.y);
  }
  return n;
}

// A big square on the plane round the projection of `c` (counter-clockwise seen from the front).
W base_winding(const Pl& p, Vec3d c, double size) {
  const Vec3d ax = std::fabs(p.n.x) < 0.6 ? Vec3d{1, 0, 0} : Vec3d{0, 1, 0};
  Vec3d u = cross(p.n, ax);
  u = u * (1.0 / length(u));
  const Vec3d v = cross(p.n, u);
  const Vec3d o = c - p.n * dist(p, c);
  return {o + (u * -size) + (v * -size), o + (u * size) + (v * -size), o + (u * size) + (v * size), o + (u * -size) + (v * size)};
}

// Clips `target` to the side of every separating plane that the pass portal lies on. A separating plane holds an edge of one of `source` / `pass` and a
// corner of the other, with the two polygons on opposite sides; every line from source through pass stays on pass's side of it beyond pass.
W clip_to_separators(const W& source, const W& pass, W target) {
  for (int family = 0; family < 2; ++family) {
    const W& x = family == 0 ? source : pass;   // the polygon giving the edge
    const W& y = family == 0 ? pass : source;   // the polygon giving the corner
    for (size_t i = 0; i < x.size(); ++i) {
      const Vec3d e0 = x[i], e1 = x[(i + 1) % x.size()];
      for (const Vec3d& v : y) {
        Vec3d n = cross(e1 - e0, v - e0);
        const double len = length(n);
        if (len < 1e-9) continue;
        n = n * (1.0 / len);
        const Pl pl{n, dot(n, e0)};
        int xs = 0;
        bool bad = false;
        for (const Vec3d& q : x) {
          const double d = dist(pl, q);
          if (std::fabs(d) <= kVisEps) continue;
          const int s = d > 0 ? 1 : -1;
          if (xs == 0) xs = s;
          else if (s != xs) { bad = true; break; }
        }
        if (bad || xs == 0) continue;
        bool ok = true, strict = false;
        for (const Vec3d& q : y) {
          const double d = dist(pl, q) * xs;
          if (d > kVisEps) { ok = false; break; }
          if (d < -kVisEps) strict = true;
        }
        if (!ok || !strict) continue;
        // pass is on the x side in family 1 (x = pass), on the other side in family 0
        const Pl keep = family == 0 ? Pl{n * double(xs), pl.d * xs} : Pl{n * double(-xs), -pl.d * xs};
        target = keep_back(target, keep, kVisEps);
        if (target.empty()) return target;
      }
    }
  }
  return target;
}

struct Builder {
  const BspOptions& opt;
  std::vector<Pl> planes;
  struct Frag { uint32_t plane; W w; };
  struct BN { uint32_t plane = ~0u; int32_t child[2] = {-1, -1}; bool leaf = false; std::vector<uint32_t> portals; };
  struct BP { Pl pl; W w; int32_t node[2]; };
  std::vector<BN> nodes;
  std::vector<BP> portals;
  Vec3d centre{};
  double size = 1;

  explicit Builder(const BspOptions& o) : opt(o) {}

  uint32_t plane_id(Vec3d n, double d) {
    const double ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
    const double big = ax >= ay && ax >= az ? n.x : (ay >= az ? n.y : n.z);
    if (big < 0) { n = n * -1.0; d = -d; }
    for (uint32_t i = 0; i < planes.size(); ++i)
      if (dot(planes[i].n, n) > 1.0 - 1e-9 && std::fabs(planes[i].d - d) < kBuildEps) return i;
    planes.push_back({n, d});
    return uint32_t(planes.size() - 1);
  }

  static bool axial(const Pl& p) {
    return std::fabs(p.n.x) > 1.0 - 1e-9 || std::fabs(p.n.y) > 1.0 - 1e-9 || std::fabs(p.n.z) > 1.0 - 1e-9;
  }

  uint32_t choose(const std::vector<Frag>& frags) {
    std::unordered_map<uint32_t, uint32_t> count;
    for (const Frag& f : frags) ++count[f.plane];
    std::vector<std::pair<uint32_t, uint32_t>> cand(count.begin(), count.end());
    std::sort(cand.begin(), cand.end(), [](auto a, auto b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
    if (cand.size() > opt.max_candidates) cand.resize(std::max(opt.max_candidates, 1u));
    uint32_t best = cand[0].first;
    double best_score = 1e300;
    for (const auto& [id, on] : cand) {
      const Pl& p = planes[id];
      long front = 0, back = 0, splits = 0;
      for (const Frag& f : frags) {
        if (f.plane == id) continue;
        const int s = classify(f.w, p, kBuildEps);
        if (s == 1) ++front;
        else if (s == 2) ++back;
        else if (s == 3) ++splits;
      }
      const double score = 8.0 * double(splits) + double(std::labs(front - back)) - 2.0 * double(on) + (axial(p) ? 0.0 : 4.0);
      if (score < best_score) { best_score = score; best = id; }
    }
    return best;
  }

  void erase_portal(int32_t node, uint32_t pid) {
    auto& v = nodes[size_t(node)].portals;
    v.erase(std::remove(v.begin(), v.end(), pid), v.end());
  }

  void add_portal(const Pl& pl, W w, int32_t front, int32_t back) {
    const uint32_t id = uint32_t(portals.size());
    portals.push_back({pl, std::move(w), {front, back}});
    nodes[size_t(front)].portals.push_back(id);
    nodes[size_t(back)].portals.push_back(id);
  }

  void split_node(int32_t ni, uint32_t pid_plane) {
    const int32_t f = int32_t(nodes.size());
    nodes.emplace_back();
    const int32_t b = int32_t(nodes.size());
    nodes.emplace_back();
    nodes[size_t(ni)].plane = pid_plane;
    nodes[size_t(ni)].child[0] = f;
    nodes[size_t(ni)].child[1] = b;
    const Pl P = planes[pid_plane];
    // the new portal: the plane, clipped to the node's cell
    W w = base_winding(P, centre, size);
    for (uint32_t pid : nodes[size_t(ni)].portals) {
      const BP& q = portals[pid];
      w = q.node[0] == ni ? keep_front(w, q.pl, 0) : keep_back(w, q.pl, 0);
      if (w.empty()) break;
    }
    // the node's portals go to the children (split where they cross)
    const std::vector<uint32_t> old = std::move(nodes[size_t(ni)].portals);
    nodes[size_t(ni)].portals.clear();
    for (uint32_t pid : old) {
      const int s = portals[pid].node[0] == ni ? 0 : 1;
      const int32_t other = portals[pid].node[1 - s];
      erase_portal(other, pid);
      W fw, bw;
      const int side = classify(portals[pid].w, P, kBuildEps);
      if (side == 1 || side == 0) fw = portals[pid].w;
      else if (side == 2) bw = portals[pid].w;
      else split2(portals[pid].w, P, kBuildEps, &fw, &bw);
      if (!fw.empty()) {
        portals[pid].w = std::move(fw);
        portals[pid].node[s] = f;
        nodes[size_t(f)].portals.push_back(pid);
        nodes[size_t(other)].portals.push_back(pid);
      }
      if (!bw.empty()) {
        if (portals[pid].node[s] == ni) {   // reuse the portal
          portals[pid].w = std::move(bw);
          portals[pid].node[s] = b;
          nodes[size_t(b)].portals.push_back(pid);
          nodes[size_t(other)].portals.push_back(pid);
        } else {
          BP q = portals[pid];
          q.w = std::move(bw);
          q.node[s] = b;
          const uint32_t id = uint32_t(portals.size());
          portals.push_back(std::move(q));
          nodes[size_t(b)].portals.push_back(id);
          nodes[size_t(other)].portals.push_back(id);
        }
      }
    }
    if (w.size() >= 3 && length(newell(w)) > 1e-10) add_portal(P, std::move(w), f, b);
  }

  void build(int32_t ni, std::vector<Frag> frags) {
    if (frags.empty()) { nodes[size_t(ni)].leaf = true; return; }
    const uint32_t pid = choose(frags);
    split_node(ni, pid);
    const Pl P = planes[pid];
    std::vector<Frag> ff, bf;
    for (Frag& fr : frags) {
      if (fr.plane == pid) continue;   // lies on the plane: done
      const int s = classify(fr.w, P, kBuildEps);
      if (s == 1) ff.push_back(std::move(fr));
      else if (s == 2) bf.push_back(std::move(fr));
      else if (s == 3) {
        W a, b;
        split2(fr.w, P, kBuildEps, &a, &b);
        if (!a.empty()) ff.push_back({fr.plane, std::move(a)});
        if (!b.empty()) bf.push_back({fr.plane, std::move(b)});
      }
    }
    frags.clear();
    frags.shrink_to_fit();
    const int32_t f = nodes[size_t(ni)].child[0], b = nodes[size_t(ni)].child[1];
    build(f, std::move(ff));
    build(b, std::move(bf));
  }
};

// The world matrix applied to a point, in doubles.
Vec3d xform(const Mat4& m, Vec3d p) {
  return {m.m[0] * p.x + m.m[4] * p.y + m.m[8] * p.z + m.m[12], m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13],
          m.m[2] * p.x + m.m[6] * p.y + m.m[10] * p.z + m.m[14]};
}

struct Flow {
  const BspTree* tree;
  const std::vector<BspLeaf>* leaves;
  const std::vector<BspPortal>* portals;
  uint64_t* row;
  std::vector<char> in_stack;
  uint64_t steps = 0, budget = 0;
  bool over = false;
  // For each portal seen from either side (2 * portal + (the leaf it leads into == leaf[1])), every leaf a line through it could reach at all
  // (portal_flood); the flow narrows the set along its path and stops where nothing new is left in it.
  const uint64_t* might_see = nullptr;
  size_t words = 0;
  std::vector<std::vector<uint64_t>> might_stack;   // one set per recursion depth

  static Pl oriented(const BspPortal& p, uint32_t into) {
    const Pl pl{{p.plane[0], p.plane[1], p.plane[2]}, p.plane[3]};
    return p.leaf[0] == into ? pl : flip(pl);
  }
  static size_t directed(const BspPortal& p, uint32_t pid, uint32_t into) { return size_t(pid) * 2 + (p.leaf[0] == into ? 0 : 1); }
  void mark(uint32_t leaf) { row[leaf >> 6] |= uint64_t(1) << (leaf & 63); }
  static bool has(const uint64_t* set, uint32_t leaf) { return (set[leaf >> 6] >> (leaf & 63)) & 1; }
  // `out` = `might` narrowed to what the directed portal can reach; false when that holds nothing `row` does not already have
  bool narrow(const uint64_t* might, size_t dp, uint64_t* out) const {
    const uint64_t* m = might_see + dp * words;
    uint64_t fresh = 0;
    for (size_t w = 0; w < words; ++w) { out[w] = might[w] & m[w]; fresh |= out[w] & ~row[w]; }
    return fresh != 0;
  }

  // Everything seen from `source` (a portal into `leaf`, plane `srcpl` facing into the flow) through `pass` (the last portal crossed, plane `passpl`),
  // among the leaves of `might`.
  void run(uint32_t leaf, const W& source, const Pl& srcpl, const W* pass, const Pl* passpl, const uint64_t* might, size_t depth) {
    if (might_stack.size() <= depth) might_stack.resize(depth + 1);
    for (uint32_t pid : (*leaves)[leaf].portals) {
      if (over) return;
      const BspPortal& p = (*portals)[pid];
      const uint32_t next = p.leaf[0] == leaf ? p.leaf[1] : p.leaf[0];
      if (in_stack[next] || !has(might, next)) continue;
      if (++steps > budget) { over = true; return; }
      const Pl q = oriented(p, next);
      W t(p.winding.begin(), p.winding.end());
      t = keep_front(t, srcpl, kVisEps);
      if (t.empty()) continue;
      W s = keep_back(source, q, kVisEps);   // the part of the source behind this portal can look through it
      if (s.empty()) continue;
      if (pass) {
        t = keep_front(t, *passpl, kVisEps);
        if (t.empty()) continue;
        t = clip_to_separators(s, *pass, std::move(t));
        if (t.empty()) continue;
        s = clip_to_separators(t, *pass, std::move(s));
        if (s.empty()) continue;
      }
      mark(next);
      std::vector<uint64_t>& child = might_stack[depth];
      child.resize(words);
      if (!narrow(might, directed(p, pid, next), child.data())) continue;   // nothing beyond it that is not seen already
      in_stack[next] = 1;
      run(next, s, srcpl, &t, &q, child.data(), depth + 1);
      in_stack[next] = 0;
    }
  }
};

// The leaves a line entering `into` through portal `pid` could reach: flood through every portal with some part in front of the entry portal whose
// far side the entry portal partly lies behind. A line through a chain of portals crosses each plane once, forwards, so it passes these tests for
// the entry portal and every portal after it: the flow may intersect the sets of all the portals it crosses.
void portal_flood(const std::vector<BspLeaf>& leaves, const std::vector<BspPortal>& portals, uint32_t pid, uint32_t into, uint64_t* out,
                  std::vector<uint32_t>& stack) {
  const BspPortal& src = portals[pid];
  const Pl srcpl = Flow::oriented(src, into);
  const W& sw = src.winding;
  auto set = [&](uint32_t l) { out[l >> 6] |= uint64_t(1) << (l & 63); };
  set(into);
  stack.assign(1, into);
  while (!stack.empty()) {
    const uint32_t leaf = stack.back();
    stack.pop_back();
    for (uint32_t qid : leaves[leaf].portals) {
      if (qid == pid) continue;
      const BspPortal& q = portals[qid];
      const uint32_t next = q.leaf[0] == leaf ? q.leaf[1] : q.leaf[0];
      if (Flow::has(out, next)) continue;
      if (keep_front(q.winding, srcpl, kVisEps).empty()) continue;
      if (keep_back(sw, Flow::oriented(q, next), kVisEps).empty()) continue;
      set(next);
      stack.push_back(next);
    }
  }
}

}  // namespace

void BspTree::clear() {
  nodes_.clear();
  root_ = -1;
  leaves_.clear();
  portals_.clear();
  areas_.clear();
  pvs_.clear();
  words_ = 0;
  stats_ = {};
}

bool BspTree::build(const std::vector<CsgBrush>& brushes, const BspOptions& opt) {
  clear();
  const double t0 = now_ms();
  // every brush's visible faces: the boundary between solid and empty space
  std::vector<CsgBrush> all = brushes;
  for (CsgBrush& b : all) b.want = true;
  const std::vector<std::vector<CsgPolygon>> polys = csg(all);
  Builder bld(opt);
  std::vector<Builder::Frag> frags;
  double mn[3] = {1e300, 1e300, 1e300}, mx[3] = {-1e300, -1e300, -1e300};
  for (const auto& list : polys)
    for (const CsgPolygon& p : list) {
      if (p.world.size() < 3) continue;
      Vec3d n = newell(p.world);
      const double len = length(n);
      if (len < 1e-10) continue;
      n = n * (1.0 / len);
      Builder::Frag f{bld.plane_id(n, dot(n, p.world[0])), p.world};
      for (const Vec3d& v : p.world) {
        const double c[3] = {v.x, v.y, v.z};
        for (int a = 0; a < 3; ++a) { mn[a] = std::min(mn[a], c[a]); mx[a] = std::max(mx[a], c[a]); }
      }
      frags.push_back(std::move(f));
    }
  stats_.polygons = uint32_t(frags.size());
  if (frags.empty()) return false;
  for (int a = 0; a < 3; ++a) { mn_[a] = mn[a] - opt.margin; mx_[a] = mx[a] + opt.margin; }
  bld.centre = {(mn_[0] + mx_[0]) * 0.5, (mn_[1] + mx_[1]) * 0.5, (mn_[2] + mx_[2]) * 0.5};
  bld.size = (mx_[0] - mn_[0]) + (mx_[1] - mn_[1]) + (mx_[2] - mn_[2]);
  // node 0: the outside; node 1: the root, bounded by the box's six faces
  bld.nodes.resize(2);
  bld.nodes[0].leaf = true;
  for (int a = 0; a < 3; ++a)
    for (int s = 0; s < 2; ++s) {
      Vec3d n{};
      (a == 0 ? n.x : a == 1 ? n.y : n.z) = s == 0 ? 1.0 : -1.0;
      const Pl face{n, s == 0 ? mx_[a] : -mn_[a]};
      W w = base_winding(face, bld.centre, bld.size);
      for (int b = 0; b < 3; ++b)
        for (int t = 0; t < 2; ++t) {
          if (b == a) continue;
          Vec3d m{};
          (b == 0 ? m.x : b == 1 ? m.y : m.z) = t == 0 ? 1.0 : -1.0;
          w = keep_back(w, Pl{m, t == 0 ? mx_[b] : -mn_[b]}, 0);
        }
      bld.add_portal(face, std::move(w), 0, 1);
    }
  bld.build(1, std::move(frags));

  // flatten the tree; leaves get their cells' bounds and a point inside
  std::vector<int32_t> leaf_of_node(bld.nodes.size(), -1);
  std::vector<int32_t> node_of(bld.nodes.size(), -1);
  for (size_t i = 1; i < bld.nodes.size(); ++i) {
    if (bld.nodes[i].leaf) {
      leaf_of_node[i] = int32_t(leaves_.size());
      leaves_.emplace_back();
    } else if (bld.nodes[i].child[0] >= 0) {
      node_of[i] = int32_t(nodes_.size());
      nodes_.emplace_back();
    }
  }
  auto ref = [&](int32_t bn) { return bld.nodes[size_t(bn)].leaf ? ~leaf_of_node[size_t(bn)] : node_of[size_t(bn)]; };
  for (size_t i = 1; i < bld.nodes.size(); ++i) {
    if (node_of[i] < 0) continue;
    Node& n = nodes_[size_t(node_of[i])];
    const Pl& p = bld.planes[bld.nodes[i].plane];
    n.n[0] = p.n.x; n.n[1] = p.n.y; n.n[2] = p.n.z; n.d = p.d;
    n.child[0] = ref(bld.nodes[i].child[0]);
    n.child[1] = ref(bld.nodes[i].child[1]);
  }
  root_ = ref(1);
  // which brush space is solid: the last brush (in CSG order) holding a point decides
  struct Inv { const Brush* b; Mat4 inv; bool ok; };
  std::vector<Inv> inv;
  for (const CsgBrush& b : brushes) {
    Inv v{b.brush, {}, b.brush && brush_valid(*b.brush)};
    if (v.ok) v.ok = invert(b.world, &v.inv);
    inv.push_back(v);
  }
  auto solid_at = [&](Vec3d p) {
    bool solid = false;
    for (const Inv& v : inv) {
      if (!v.ok) continue;
      const Vec3d l = xform(v.inv, p);
      const float lp[3] = {float(l.x), float(l.y), float(l.z)};
      if (point_inside(*v.b, lp, 0.f)) solid = v.b->op == uint32_t(BrushOp::Add);
    }
    return solid;
  };
  for (size_t i = 1; i < bld.nodes.size(); ++i) {
    if (leaf_of_node[i] < 0) continue;
    BspLeaf& L = leaves_[size_t(leaf_of_node[i])];
    Vec3d sum{};
    size_t count = 0;
    double lmn[3] = {1e300, 1e300, 1e300}, lmx[3] = {-1e300, -1e300, -1e300};
    for (uint32_t pid : bld.nodes[i].portals) {
      const Builder::BP& p = bld.portals[pid];
      if (p.node[0] == 0 || p.node[1] == 0) L.outside = true;
      for (const Vec3d& v : p.w) {
        sum = sum + v;
        ++count;
        const double c[3] = {v.x, v.y, v.z};
        for (int a = 0; a < 3; ++a) { lmn[a] = std::min(lmn[a], c[a]); lmx[a] = std::max(lmx[a], c[a]); }
      }
    }
    if (count == 0) { L.solid = true; continue; }
    sum = sum * (1.0 / double(count));
    L.centre[0] = float(sum.x); L.centre[1] = float(sum.y); L.centre[2] = float(sum.z);
    for (int a = 0; a < 3; ++a) { L.mn[a] = float(lmn[a]); L.mx[a] = float(lmx[a]); }
    L.solid = solid_at(sum);
  }
  // portals between two empty leaves
  for (const Builder::BP& p : bld.portals) {
    if (p.node[0] <= 0 || p.node[1] <= 0) continue;
    const int32_t a = leaf_of_node[size_t(p.node[0])], b = leaf_of_node[size_t(p.node[1])];
    if (a < 0 || b < 0 || leaves_[size_t(a)].solid || leaves_[size_t(b)].solid) continue;
    BspPortal out;
    out.leaf[0] = uint32_t(a);
    out.leaf[1] = uint32_t(b);
    out.plane[0] = float(p.pl.n.x); out.plane[1] = float(p.pl.n.y); out.plane[2] = float(p.pl.n.z); out.plane[3] = float(p.pl.d);
    out.winding = p.w;
    const uint32_t id = uint32_t(portals_.size());
    portals_.push_back(std::move(out));
    leaves_[size_t(a)].portals.push_back(id);
    leaves_[size_t(b)].portals.push_back(id);
  }
  // areas: connected empty leaves
  std::vector<uint32_t> parent(leaves_.size());
  std::iota(parent.begin(), parent.end(), 0u);
  auto find = [&](uint32_t x) { while (parent[x] != x) x = parent[x] = parent[parent[x]]; return x; };
  for (const BspPortal& p : portals_) parent[find(p.leaf[0])] = find(p.leaf[1]);
  std::unordered_map<uint32_t, uint32_t> area_of_root;
  for (uint32_t i = 0; i < leaves_.size(); ++i) {
    BspLeaf& L = leaves_[i];
    if (L.solid) { ++stats_.solid_leaves; continue; }
    ++stats_.empty_leaves;
    auto [it, fresh] = area_of_root.emplace(find(i), uint32_t(areas_.size()));
    if (fresh) areas_.emplace_back();
    L.area = it->second;
    ++areas_[L.area].leaves;
    areas_[L.area].leaked |= L.outside;
  }
  stats_.nodes = uint32_t(nodes_.size());
  stats_.leaves = uint32_t(leaves_.size());
  stats_.portals = uint32_t(portals_.size());
  stats_.areas = uint32_t(areas_.size());
  for (const BspArea& a : areas_) stats_.leaked_areas += a.leaked ? 1 : 0;
  const double t1 = now_ms();
  stats_.tree_ms = t1 - t0;

  // the PVS
  words_ = (leaves_.size() + 63) / 64;
  pvs_.assign(leaves_.size() * words_, 0);
  std::vector<std::vector<uint32_t>> area_leaves(areas_.size());
  for (uint32_t i = 0; i < leaves_.size(); ++i)
    if (!leaves_[i].solid) area_leaves[leaves_[i].area].push_back(i);
  Flow flow{this, &leaves_, &portals_, nullptr, std::vector<char>(leaves_.size(), 0), 0, opt.vis_budget, false};
  std::vector<uint64_t> might_see;
  if (opt.vis) {
    might_see.assign(portals_.size() * 2 * words_, 0);
    std::vector<uint32_t> stack;
    for (uint32_t pid = 0; pid < portals_.size(); ++pid)
      for (int side = 0; side < 2; ++side) {
        const uint32_t into = portals_[pid].leaf[side];
        if (areas_[leaves_[into].area].leaked) continue;   // a leaked area sees all of itself without the flow
        portal_flood(leaves_, portals_, pid, into, &might_see[(size_t(pid) * 2 + side) * words_], stack);
      }
  }
  flow.might_see = might_see.data();
  flow.words = words_;
  for (uint32_t i = 0; i < leaves_.size(); ++i) {
    const BspLeaf& L = leaves_[i];
    if (L.solid) continue;
    uint64_t* row = &pvs_[size_t(i) * words_];
    auto whole_area = [&] { for (uint32_t j : area_leaves[L.area]) row[j >> 6] |= uint64_t(1) << (j & 63); };
    if (!opt.vis || areas_[L.area].leaked) { whole_area(); continue; }
    flow.row = row;
    flow.steps = 0;
    flow.over = false;
    flow.mark(i);
    flow.in_stack[i] = 1;
    for (uint32_t pid : L.portals) {
      const BspPortal& p = portals_[pid];
      const uint32_t next = p.leaf[0] == i ? p.leaf[1] : p.leaf[0];
      flow.mark(next);
      const Pl q = Flow::oriented(p, next);
      const uint64_t* might = flow.might_see + Flow::directed(p, pid, next) * words_;
      bool fresh = false;
      for (size_t w = 0; w < words_ && !fresh; ++w) fresh = (might[w] & ~row[w]) != 0;
      if (!fresh) continue;
      flow.in_stack[next] = 1;
      flow.run(next, p.winding, q, nullptr, nullptr, might, 0);
      flow.in_stack[next] = 0;
      if (flow.over) break;
    }
    flow.in_stack[i] = 0;
    stats_.flow_steps += flow.steps;
    if (flow.over) { ++stats_.budget_fallbacks; whole_area(); }
  }
  // seeing is mutual: keep the union
  for (uint32_t i = 0; i < leaves_.size(); ++i)
    for (uint32_t j = i + 1; j < leaves_.size(); ++j) {
      const bool a = leaf_sees(i, j), b = leaf_sees(j, i);
      if (a != b) {
        pvs_[size_t(i) * words_ + (j >> 6)] |= uint64_t(1) << (j & 63);
        pvs_[size_t(j) * words_ + (i >> 6)] |= uint64_t(1) << (i & 63);
      }
    }
  double total = 0;
  for (uint32_t i = 0; i < leaves_.size(); ++i)
    if (!leaves_[i].solid) total += visible_count(i);
  stats_.average_visible = stats_.empty_leaves ? total / stats_.empty_leaves : 0.0;
  stats_.vis_ms = now_ms() - t1;
  return true;
}

void BspTree::bounds(float mn[3], float mx[3]) const {
  for (int a = 0; a < 3; ++a) { mn[a] = float(mn_[a]); mx[a] = float(mx_[a]); }
}

int32_t BspTree::leaf_of(const double p[3]) const {
  if (leaves_.empty()) return -1;
  for (int a = 0; a < 3; ++a)
    if (p[a] < mn_[a] || p[a] > mx_[a]) return -1;
  int32_t n = root_;
  while (n >= 0) {
    const Node& nd = nodes_[size_t(n)];
    n = nd.n[0] * p[0] + nd.n[1] * p[1] + nd.n[2] * p[2] - nd.d >= 0 ? nd.child[0] : nd.child[1];
  }
  return ~n;
}

int32_t BspTree::leaf_at(const float p[3]) const {
  const double d[3] = {p[0], p[1], p[2]};
  return leaf_of(d);
}

bool BspTree::leaf_sees(uint32_t from, uint32_t to) const {
  if (from >= leaves_.size() || to >= leaves_.size()) return false;
  return (pvs_[size_t(from) * words_ + (to >> 6)] >> (to & 63)) & 1;
}

uint32_t BspTree::visible_count(uint32_t leaf) const {
  if (leaf >= leaves_.size()) return 0;
  uint32_t c = 0;
  for (size_t w = 0; w < words_; ++w) c += uint32_t(std::popcount(pvs_[size_t(leaf) * words_ + w]));
  return c;
}

bool BspTree::box_visible_at(int32_t node, uint32_t from, const float mn[3], const float mx[3]) const {
  while (node >= 0) {
    const Node& nd = nodes_[size_t(node)];
    double c = -nd.d, r = 0;
    for (int a = 0; a < 3; ++a) {
      c += nd.n[a] * 0.5 * (double(mn[a]) + mx[a]);
      r += std::fabs(nd.n[a]) * 0.5 * (double(mx[a]) - mn[a]);
    }
    if (c > r) node = nd.child[0];
    else if (c < -r) node = nd.child[1];
    else {
      if (box_visible_at(nd.child[0], from, mn, mx)) return true;
      node = nd.child[1];
    }
  }
  const uint32_t l = uint32_t(~node);
  return !leaves_[l].solid && leaf_sees(from, l);
}

bool BspTree::box_visible(uint32_t from, const float mn[3], const float mx[3]) const {
  if (leaves_.empty() || from >= leaves_.size()) return true;
  constexpr float e = 0.01f;
  const float bmn[3] = {mn[0] - e, mn[1] - e, mn[2] - e}, bmx[3] = {mx[0] + e, mx[1] + e, mx[2] + e};
  for (int a = 0; a < 3; ++a)
    if (bmn[a] < mn_[a] || bmx[a] > mx_[a]) return true;
  return box_visible_at(root_, from, bmn, bmx);
}

void BspTree::leaves_at(int32_t node, const float mn[3], const float mx[3], std::vector<uint32_t>* out) const {
  while (node >= 0) {
    const Node& nd = nodes_[size_t(node)];
    double c = -nd.d, r = 0;
    for (int a = 0; a < 3; ++a) {
      c += nd.n[a] * 0.5 * (double(mn[a]) + mx[a]);
      r += std::fabs(nd.n[a]) * 0.5 * (double(mx[a]) - mn[a]);
    }
    if (c > r) node = nd.child[0];
    else if (c < -r) node = nd.child[1];
    else {
      leaves_at(nd.child[0], mn, mx, out);
      node = nd.child[1];
    }
  }
  out->push_back(uint32_t(~node));
}

void BspTree::leaves_in_box(const float mn[3], const float mx[3], std::vector<uint32_t>* out, bool* outside) const {
  out->clear();
  if (outside) {
    *outside = leaves_.empty();
    for (int a = 0; a < 3; ++a)
      if (mn[a] < mn_[a] || mx[a] > mx_[a]) *outside = true;
  }
  if (!leaves_.empty()) leaves_at(root_, mn, mx, out);
}

void PvsCulling::cull(DrawList* list, const SceneAssets& assets, uint32_t, uint32_t) {
  stats_ = {};
  camera_leaf_ = -1;
  if (!tree_ || tree_->empty() || !list->has_camera) return;
  const int32_t leaf = tree_->leaf_at(list->camera_position);
  if (leaf < 0 || tree_->leaves()[size_t(leaf)].solid) return;
  camera_leaf_ = leaf;
  auto hidden = [&](const DrawItem& it) {
    if (it.mesh >= assets.meshes.size()) return false;
    const MeshData& m = assets.meshes[it.mesh];
    if (it.submesh >= m.submeshes.size()) return false;
    const SubMesh& sm = m.submeshes[it.submesh];
    if (sm.skinned || it.skin_offset != ~0u) return false;
    float mn[3], mx[3];
    for (int r = 0; r < 3; ++r) {
      double c = it.model.m[12 + r], e = 0;
      for (int k = 0; k < 3; ++k) {
        const double a = it.model.m[k * 4 + r];
        c += a * 0.5 * (double(sm.bmin[k]) + sm.bmax[k]);
        e += std::fabs(a) * 0.5 * (double(sm.bmax[k]) - sm.bmin[k]);
      }
      mn[r] = float(c - e);
      mx[r] = float(c + e);
    }
    return !tree_->box_visible(uint32_t(leaf), mn, mx);
  };
  auto filter = [&](std::vector<DrawItem>& items) {
    size_t k = 0;
    for (size_t i = 0; i < items.size(); ++i) {
      ++stats_.tested;
      if (hidden(items[i])) { ++stats_.culled; continue; }
      if (k != i) items[k] = items[i];
      ++k;
    }
    items.resize(k);
  };
  filter(list->opaque);
  if (cull_blended) filter(list->blend);
}

}  // namespace ignis::brush
