#include "gi/gi.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "core/jobs.h"

namespace ignis::gi {

namespace {
constexpr float kPi = 3.14159265358979f;
constexpr int kIT = kIrradianceTexels, kDT = kDistanceTexels;
constexpr int kITile = kIT + 2, kDTile = kDT + 2;

V3 vmin(V3 a, V3 b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
V3 vmax(V3 a, V3 b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }
float comp(V3 v, int a) { return a == 0 ? v.x : a == 1 ? v.y : v.z; }
V3 lerp3(V3 a, V3 b, float t) { return a + (b - a) * t; }

uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}
float rand01(uint64_t& s) { return float(splitmix(s) >> 40) / float(1ull << 24); }

// A random rotation (from a random unit quaternion), as three rows.
void random_rotation(uint64_t& s, V3 rows[3]) {
  const float u1 = rand01(s), u2 = rand01(s) * 2.f * kPi, u3 = rand01(s) * 2.f * kPi;
  const float a = std::sqrt(1.f - u1), b = std::sqrt(u1);
  const float x = a * std::sin(u2), y = a * std::cos(u2), z = b * std::sin(u3), w = b * std::cos(u3);
  rows[0] = {1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)};
  rows[1] = {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)};
  rows[2] = {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)};
}

V3 fibonacci(uint32_t i, uint32_t n) {   // evenly spread directions on the sphere
  const float golden = 2.39996323f;
  const float z = 1.f - (2.f * float(i) + 1.f) / float(n);
  const float r = std::sqrt(std::max(0.f, 1.f - z * z));
  const float phi = golden * float(i);
  return {r * std::cos(phi), z, r * std::sin(phi)};
}

V3 texel_dir(int i, int j, int n) { return oct_decode((float(i) + 0.5f) / float(n) * 2.f - 1.f, (float(j) + 0.5f) / float(n) * 2.f - 1.f); }

// Octahedral border: tile-local (x, y) in [0, n + 1] -> the interior texel (1..n) it repeats.
void border_source(int x, int y, int n, int* sx, int* sy) {
  *sx = x;
  *sy = y;
  if ((x == 0 || x == n + 1) && (y == 0 || y == n + 1)) {   // corners: the diagonally opposite corner
    *sx = x == 0 ? n : 1;
    *sy = y == 0 ? n : 1;
    return;
  }
  if (y == 0 || y == n + 1) { *sx = n + 1 - x; *sy = y == 0 ? 1 : n; }
  else if (x == 0 || x == n + 1) { *sy = n + 1 - y; *sx = x == 0 ? 1 : n; }
}
}  // namespace

float length(V3 a) { return std::sqrt(dot(a, a)); }
V3 normalize(V3 a) {
  const float l = length(a);
  return l > 0 ? a * (1.f / l) : V3{0, 0, 0};
}

void oct_encode(V3 d, float* u, float* v) {
  const float s = std::abs(d.x) + std::abs(d.y) + std::abs(d.z);
  float x = d.x / s, y = d.z / s;
  if (d.y < 0) {
    const float ox = (1.f - std::abs(y)) * (x >= 0 ? 1.f : -1.f), oy = (1.f - std::abs(x)) * (y >= 0 ? 1.f : -1.f);
    x = ox;
    y = oy;
  }
  *u = x;
  *v = y;
}

V3 oct_decode(float u, float v) {
  V3 d{u, 1.f - std::abs(u) - std::abs(v), v};
  if (d.y < 0) {
    const float x = (1.f - std::abs(d.z)) * (d.x >= 0 ? 1.f : -1.f), z = (1.f - std::abs(d.x)) * (d.z >= 0 ? 1.f : -1.f);
    d.x = x;
    d.z = z;
  }
  return normalize(d);
}

// ---- the trace scene -------------------------------------------------------------------------------------------------------------------
void TraceScene::clear() {
  materials_.clear();
  tris_.clear();
  nodes_.clear();
  built_ = false;
}

uint32_t TraceScene::add_material(const Material& m) {
  materials_.push_back(m);
  return uint32_t(materials_.size() - 1);
}

void TraceScene::add_triangle(V3 a, V3 b, V3 c, uint32_t material, bool two_sided) {
  const V3 e1 = b - a, e2 = c - a;
  if (dot(cross(e1, e2), cross(e1, e2)) <= 1e-20f) return;   // degenerate
  tris_.push_back({a, e1, e2, material, two_sided});
  built_ = false;
}

void TraceScene::add_mesh(const float* p, uint32_t vertex_count, uint32_t stride, const uint32_t* idx, uint32_t index_count, const Mat4& w,
                          uint32_t material, bool two_sided) {
  auto xf = [&](uint32_t i) {
    const float* q = p + size_t(i) * stride;
    return V3{w.m[0] * q[0] + w.m[4] * q[1] + w.m[8] * q[2] + w.m[12], w.m[1] * q[0] + w.m[5] * q[1] + w.m[9] * q[2] + w.m[13],
              w.m[2] * q[0] + w.m[6] * q[1] + w.m[10] * q[2] + w.m[14]};
  };
  // a mirroring transform turns counter-clockwise triangles clockwise: keep the front faces in front
  const float det = w.m[0] * (w.m[5] * w.m[10] - w.m[9] * w.m[6]) - w.m[4] * (w.m[1] * w.m[10] - w.m[9] * w.m[2]) + w.m[8] * (w.m[1] * w.m[6] - w.m[5] * w.m[2]);
  for (uint32_t t = 0; t + 2 < index_count; t += 3) {
    if (idx[t] >= vertex_count || idx[t + 1] >= vertex_count || idx[t + 2] >= vertex_count) continue;
    const V3 a = xf(idx[t]), b = xf(idx[t + 1]), c = xf(idx[t + 2]);
    if (det < 0) add_triangle(a, c, b, material, two_sided);
    else add_triangle(a, b, c, material, two_sided);
  }
}

void TraceScene::bounds(V3* lo, V3* hi) const {
  if (nodes_.empty()) { *lo = *hi = {}; return; }
  *lo = nodes_[0].lo;
  *hi = nodes_[0].hi;
}

uint32_t TraceScene::build_node(uint32_t first, uint32_t count, int depth) {
  const uint32_t me = uint32_t(nodes_.size());
  nodes_.push_back({});
  V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f}, clo = lo, chi = hi;
  for (uint32_t i = first; i < first + count; ++i) {
    const Tri& t = tris_[i];
    const V3 b = t.a + t.e1, c = t.a + t.e2;
    lo = vmin(lo, vmin(t.a, vmin(b, c)));
    hi = vmax(hi, vmax(t.a, vmax(b, c)));
    const V3 ct = (t.a + b + c) * (1.f / 3.f);
    clo = vmin(clo, ct);
    chi = vmax(chi, ct);
  }
  nodes_[me].lo = lo;
  nodes_[me].hi = hi;
  if (count <= 4 || depth > 48) {
    nodes_[me].first = first;
    nodes_[me].count = count;
    return me;
  }
  const V3 ext = chi - clo;
  const int axis = ext.x >= ext.y && ext.x >= ext.z ? 0 : ext.y >= ext.z ? 1 : 2;
  auto centroid = [&](const Tri& t) { return comp(t.a, axis) + (comp(t.e1, axis) + comp(t.e2, axis)) * (1.f / 3.f); };
  // binned surface area heuristic along the widest axis of the centroids
  constexpr int kBins = 12;
  struct Bin { V3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f}; uint32_t n = 0; } bins[kBins];
  const float a0 = comp(clo, axis), span = comp(ext, axis);
  uint32_t mid = first + count / 2;
  if (span > 1e-12f) {
    auto bin_of = [&](const Tri& t) { return std::min(kBins - 1, int((centroid(t) - a0) / span * kBins)); };
    for (uint32_t i = first; i < first + count; ++i) {
      const Tri& t = tris_[i];
      Bin& b = bins[bin_of(t)];
      b.lo = vmin(b.lo, vmin(t.a, vmin(t.a + t.e1, t.a + t.e2)));
      b.hi = vmax(b.hi, vmax(t.a, vmax(t.a + t.e1, t.a + t.e2)));
      ++b.n;
    }
    auto area = [](V3 l, V3 h) { const V3 e = h - l; return e.x < 0 ? 0.f : e.x * e.y + e.y * e.z + e.z * e.x; };
    float best = 1e30f;
    int split = -1;
    for (int s = 1; s < kBins; ++s) {
      Bin l, r;
      for (int k = 0; k < s; ++k) { l.lo = vmin(l.lo, bins[k].lo); l.hi = vmax(l.hi, bins[k].hi); l.n += bins[k].n; }
      for (int k = s; k < kBins; ++k) { r.lo = vmin(r.lo, bins[k].lo); r.hi = vmax(r.hi, bins[k].hi); r.n += bins[k].n; }
      if (!l.n || !r.n) continue;
      const float cost = area(l.lo, l.hi) * float(l.n) + area(r.lo, r.hi) * float(r.n);
      if (cost < best) { best = cost; split = s; }
    }
    if (split > 0) {
      auto it = std::partition(tris_.begin() + first, tris_.begin() + first + count, [&](const Tri& t) { return bin_of(t) < split; });
      mid = uint32_t(it - tris_.begin());
    }
  }
  if (mid == first || mid == first + count) {   // could not split by position: halves by order
    std::nth_element(tris_.begin() + first, tris_.begin() + first + count / 2, tris_.begin() + first + count,
                     [&](const Tri& a, const Tri& b) { return centroid(a) < centroid(b); });
    mid = first + count / 2;
  }
  build_node(first, mid - first, depth + 1);
  const uint32_t right = build_node(mid, first + count - mid, depth + 1);
  nodes_[me].first = right;
  nodes_[me].count = 0;
  return me;
}

void TraceScene::build() {
  nodes_.clear();
  nodes_.reserve(tris_.size() / 2 + 1);
  if (!tris_.empty()) build_node(0, uint32_t(tris_.size()), 0);
  built_ = true;
}

namespace {
bool slab(V3 lo, V3 hi, V3 o, V3 inv, float tmax, float* tnear) {
  float t0 = 0, t1 = tmax;
  for (int a = 0; a < 3; ++a) {
    float n = (comp(lo, a) - comp(o, a)) * comp(inv, a), f = (comp(hi, a) - comp(o, a)) * comp(inv, a);
    if (n > f) std::swap(n, f);
    t0 = std::max(t0, n);
    t1 = std::min(t1, f);
    if (t0 > t1) return false;
  }
  *tnear = t0;
  return true;
}
}  // namespace

template <bool AnyHit>
bool TraceScene::walk(V3 o, V3 d, float tmax, Hit* hit) const {
  if (nodes_.empty()) return false;
  const V3 inv{1.f / (std::abs(d.x) > 1e-12f ? d.x : 1e-12f), 1.f / (std::abs(d.y) > 1e-12f ? d.y : 1e-12f), 1.f / (std::abs(d.z) > 1e-12f ? d.z : 1e-12f)};
  uint32_t stack[96];
  int sp = 0;
  stack[sp++] = 0;
  float best = tmax;
  bool found = false;
  while (sp) {
    const Node& n = nodes_[stack[--sp]];
    float tn;
    if (!slab(n.lo, n.hi, o, inv, best, &tn)) continue;
    if (n.count) {
      for (uint32_t i = n.first; i < n.first + n.count; ++i) {
        const Tri& t = tris_[i];
        const V3 p = cross(d, t.e2);
        const float det = dot(t.e1, p);
        if (std::abs(det) < 1e-12f) continue;
        const float id = 1.f / det;
        const V3 s = o - t.a;
        const float u = dot(s, p) * id;
        if (u < 0 || u > 1) continue;
        const V3 q = cross(s, t.e1);
        const float v = dot(d, q) * id;
        if (v < 0 || u + v > 1) continue;
        const float tt = dot(t.e2, q) * id;
        if (tt <= 1e-5f || tt >= best) continue;
        if (AnyHit) return true;
        best = tt;
        found = true;
        hit->t = tt;
        hit->triangle = i;
        hit->material = t.material;
        const bool front = det > 0;
        hit->front = front || t.two_sided;
        const V3 gn = normalize(cross(t.e1, t.e2));
        hit->normal = front ? gn : gn * -1.f;
      }
      continue;
    }
    // inner: visit the nearer child first
    const uint32_t l = uint32_t(&n - nodes_.data()) + 1, r = n.first;
    float tl = 0, tr = 0;
    const bool hl = slab(nodes_[l].lo, nodes_[l].hi, o, inv, best, &tl), hr = slab(nodes_[r].lo, nodes_[r].hi, o, inv, best, &tr);
    if (sp > 92) continue;   // (cannot happen with depth <= 48)
    if (hl && hr) {
      if (tl <= tr) { stack[sp++] = r; stack[sp++] = l; }
      else { stack[sp++] = l; stack[sp++] = r; }
    } else if (hl) stack[sp++] = l;
    else if (hr) stack[sp++] = r;
  }
  return found;
}

bool TraceScene::trace(V3 o, V3 d, float tmax, Hit* hit) const { return walk<false>(o, d, tmax, hit); }
bool TraceScene::occluded(V3 o, V3 d, float tmax) const {
  Hit h;
  return walk<true>(o, d, tmax, &h);
}

// ---- the probe volume ------------------------------------------------------------------------------------------------------------------
ProbeVolume::ProbeVolume(const VolumeDesc& desc) : desc_(desc) {
  for (uint32_t& c : desc_.counts) c = std::max(1u, c);
  desc_.rays = std::clamp(desc_.rays, 16u, 1024u);
  desc_.hysteresis = std::clamp(desc_.hysteresis, 0.f, 0.999f);
  tiles_x_ = desc_.counts[0] * desc_.counts[1];
  tiles_y_ = desc_.counts[2];
  state_.resize(size_t(desc_.counts[0]) * desc_.counts[1] * desc_.counts[2]);
  reset();
}

void ProbeVolume::reset() {
  for (Probe& p : state_) {
    p.irr.assign(kIT * kIT, V3{});
    p.d1.assign(kDT * kDT, 0.f);
    p.d2.assign(kDT * kDT, 0.f);
    p.updates = 0;
    p.active = true;
    p.offset = {};
  }
  irr_atlas_.assign(size_t(irradiance_width()) * irradiance_height() * 4, 0.f);
  dist_atlas_.assign(size_t(distance_width()) * distance_height() * 4, 0.f);
  dirty_all_ = true;
  dirty_.clear();
  for (uint32_t i = 0; i < probe_count(); ++i) write_tiles(i);
  next_ = 0;
  ++version_;
}

V3 ProbeVolume::grid_position(uint32_t i) const {
  const uint32_t x = i % desc_.counts[0], y = (i / desc_.counts[0]) % desc_.counts[1], z = i / (desc_.counts[0] * desc_.counts[1]);
  return desc_.origin + V3{desc_.spacing.x * float(x), desc_.spacing.y * float(y), desc_.spacing.z * float(z)};
}
V3 ProbeVolume::probe_position(uint32_t i) const { return grid_position(i) + state_[i].offset; }

uint32_t ProbeVolume::fresh_probes() const {
  uint32_t n = 0;
  for (const Probe& p : state_) n += p.updates == 0 ? 1 : 0;
  return n;
}

void ProbeVolume::scroll(int dx, int dy, int dz) {
  if (!dx && !dy && !dz) return;
  const int c[3] = {int(desc_.counts[0]), int(desc_.counts[1]), int(desc_.counts[2])};
  std::vector<Probe> old(state_.size());
  old.swap(state_);
  for (Probe& p : state_) {
    p.irr.assign(kIT * kIT, V3{});
    p.d1.assign(kDT * kDT, 0.f);
    p.d2.assign(kDT * kDT, 0.f);
  }
  for (int z = 0; z < c[2]; ++z)
    for (int y = 0; y < c[1]; ++y)
      for (int x = 0; x < c[0]; ++x) {
        const int sx = x + dx, sy = y + dy, sz = z + dz;   // where this probe's grid point was
        if (sx < 0 || sy < 0 || sz < 0 || sx >= c[0] || sy >= c[1] || sz >= c[2]) continue;
        state_[size_t(x) + size_t(c[0]) * (size_t(y) + size_t(c[1]) * size_t(z))] = std::move(old[size_t(sx) + size_t(c[0]) * (size_t(sy) + size_t(c[1]) * size_t(sz))]);
      }
  desc_.origin = desc_.origin + V3{desc_.spacing.x * float(dx), desc_.spacing.y * float(dy), desc_.spacing.z * float(dz)};
  dirty_all_ = true;
  dirty_.clear();
  for (uint32_t i = 0; i < probe_count(); ++i) write_tiles(i);
  ++version_;
}

float ProbeVolume::max_distance() const {
  if (desc_.max_distance > 0) return desc_.max_distance;
  const float s = std::max(desc_.spacing.x, std::max(desc_.spacing.y, desc_.spacing.z));
  const float c = float(std::max(desc_.counts[0], std::max(desc_.counts[1], desc_.counts[2])));
  return 1.5f * s * c;
}

void ProbeVolume::take_dirty(std::vector<uint32_t>* probes, bool* all) {
  probes->swap(dirty_);
  dirty_.clear();
  *all = dirty_all_;
  dirty_all_ = false;
}

void ProbeVolume::write_tiles(uint32_t i) {
  const Probe& p = state_[i];
  if (!dirty_all_) dirty_.push_back(i);
  const uint32_t x = i % desc_.counts[0], y = (i / desc_.counts[0]) % desc_.counts[1], z = i / (desc_.counts[0] * desc_.counts[1]);
  const uint32_t col = x + y * desc_.counts[0], row = z;
  {
    const uint32_t w = irradiance_width();
    const size_t ox = size_t(col) * kITile, oy = size_t(row) * kITile;
    for (int ty = 0; ty < kITile; ++ty)
      for (int tx = 0; tx < kITile; ++tx) {
        int sx, sy;
        border_source(tx, ty, kIT, &sx, &sy);
        const V3 c = p.irr[size_t(sy - 1) * kIT + size_t(sx - 1)];
        float* o = &irr_atlas_[((oy + size_t(ty)) * w + ox + size_t(tx)) * 4];
        o[0] = c.x;
        o[1] = c.y;
        o[2] = c.z;
        o[3] = p.active && p.updates > 0 ? 2.f + p.offset.y / desc_.spacing.y : 0.f;
      }
  }
  {
    const uint32_t w = distance_width();
    const size_t ox = size_t(col) * kDTile, oy = size_t(row) * kDTile;
    for (int ty = 0; ty < kDTile; ++ty)
      for (int tx = 0; tx < kDTile; ++tx) {
        int sx, sy;
        border_source(tx, ty, kDT, &sx, &sy);
        const size_t k = size_t(sy - 1) * kDT + size_t(sx - 1);
        float* o = &dist_atlas_[((oy + size_t(ty)) * w + ox + size_t(tx)) * 4];
        o[0] = p.d1[k];
        o[1] = p.d2[k];
        o[2] = p.offset.x / desc_.spacing.x;
        o[3] = p.offset.z / desc_.spacing.z;
      }
  }
}

UpdateStats ProbeVolume::update(const TraceScene& scene, const Lights& lights, uint32_t budget, JobSystem* jobs) {
  UpdateStats st;
  const uint32_t total = probe_count();
  const uint32_t n = budget == 0 ? total : std::min(budget, total);
  const float tmax = max_distance();
  const float eps = 1e-3f * std::max(desc_.spacing.x, std::max(desc_.spacing.y, desc_.spacing.z));
  ++frame_;
  // probes never traced first, then round robin over the others
  std::vector<uint32_t> batch;
  batch.reserve(n);
  for (uint32_t i = 0; i < total && batch.size() < n; ++i)
    if (state_[i].updates == 0) batch.push_back(i);
  const uint32_t start = next_;
  for (uint32_t k = 0; k < total && batch.size() < n; ++k) {
    const uint32_t i = (start + k) % total;
    if (state_[i].updates == 0) continue;
    batch.push_back(i);
    next_ = (i + 1) % total;
  }
  const float smin = std::min(desc_.spacing.x, std::min(desc_.spacing.y, desc_.spacing.z));

  struct Result {
    std::vector<V3> irr;
    std::vector<float> d1, d2;
    bool active = true;
    bool moved = false;
    V3 offset;
  };
  std::vector<Result> res(n);
  const uint32_t R = desc_.rays;

  auto shade = [&](V3 P, V3 N, const Material& m) {
    V3 E{};   // direct irradiance
    const V3 Po = P + N * eps;
    for (const Lights::Directional& d : lights.directional) {
      const V3 L = normalize(d.direction * -1.f);
      const float ndl = dot(N, L);
      if (ndl <= 0) continue;
      if (d.shadows && scene.occluded(Po, L, 1e30f)) continue;
      E = E + d.color * ndl;
    }
    for (const Lights::Point& pl : lights.points) {
      V3 L = pl.position - P;
      const float dist = length(L);
      if (dist < 1e-4f) continue;
      L = L * (1.f / dist);
      const float ndl = dot(N, L);
      if (ndl <= 0) continue;
      float att = 1.f / std::max(dist * dist, 1e-4f);
      if (pl.range > 0) {
        const float q = dist / pl.range;
        const float win = std::clamp(1.f - q * q * q * q, 0.f, 1.f);
        att *= win * win;
      }
      if (pl.spot_scale != 0 || pl.spot_offset != 1) {
        const float sp = std::clamp(dot(normalize(pl.direction), L * -1.f) * pl.spot_scale + pl.spot_offset, 0.f, 1.f);
        att *= sp * sp;
      }
      if (att <= 0) continue;
      if (pl.shadows && scene.occluded(Po, L, dist - eps)) continue;
      E = E + pl.color * (ndl * att);
    }
    const V3 indirect = irradiance(Po, N);   // the previous probe values: one more bounce per update
    return m.emissive + m.albedo * (E * (1.f / kPi) + indirect);
  };

  auto run = [&](size_t b0, size_t b1) {
    std::vector<V3> dirs(R), rad(R);
    std::vector<float> dist(R);
    for (size_t k = b0; k < b1; ++k) {
      const uint32_t pi = batch[k];
      uint64_t rng = desc_.seed * 0x9E3779B97F4A7C15ull ^ (frame_ << 20) ^ pi;
      V3 rot[3];
      random_rotation(rng, rot);
      const V3 origin = probe_position(pi);
      uint32_t back = 0;
      float near_back = 1e30f, near_front = 1e30f;
      V3 back_dir{}, front_dir{};
      for (uint32_t r = 0; r < R; ++r) {
        const V3 f = fibonacci(r, R);
        const V3 d = normalize({dot(rot[0], f), dot(rot[1], f), dot(rot[2], f)});
        dirs[r] = d;
        Hit h;
        if (!scene.built() || !scene.trace(origin, d, tmax, &h)) {
          rad[r] = lights.sky ? lights.sky(d) : V3{};
          dist[r] = tmax;
        } else if (!h.front) {
          ++back;
          if (h.t < near_back) { near_back = h.t; back_dir = d; }
          rad[r] = {};
          dist[r] = h.t * 0.2f;   // (shortened: back faces must not let surfaces see this probe)
        } else {
          rad[r] = shade(origin + d * h.t, h.normal, scene.material(h.material));
          dist[r] = h.t;
          if (h.t < near_front) { near_front = h.t; front_dir = d; }
        }
      }
      Result& out = res[k];
      out.active = float(back) <= desc_.backface_limit * float(R);
      if (desc_.relocate) {
        const V3 was = state_[pi].offset;
        const float keep = desc_.min_frontface * smin;
        V3 off = was;
        if (!out.active && near_back < 1e29f) off = off + back_dir * (near_back + keep * 0.5f);   // out through the nearest back face
        else if (near_front < keep) off = off - front_dir * (keep - near_front);              // away from a surface it is too close to
        const V3 lim = desc_.spacing * 0.45f;
        off = {std::clamp(off.x, -lim.x, lim.x), std::clamp(off.y, -lim.y, lim.y), std::clamp(off.z, -lim.z, lim.z)};
        out.offset = off;
        out.moved = length(off - was) > 0.01f * smin;
      }
      out.irr.resize(kIT * kIT);
      for (int j = 0; j < kIT; ++j)
        for (int i = 0; i < kIT; ++i) {
          const V3 nrm = texel_dir(i, j, kIT);
          V3 sum{};
          float ws = 0;
          for (uint32_t r = 0; r < R; ++r) {
            const float w = dot(nrm, dirs[r]);
            if (w <= 0) continue;
            sum = sum + rad[r] * w;
            ws += w;
          }
          out.irr[size_t(j) * kIT + size_t(i)] = ws > 0 ? sum * (1.f / ws) : V3{};
        }
      out.d1.resize(kDT * kDT);
      out.d2.resize(kDT * kDT);
      for (int j = 0; j < kDT; ++j)
        for (int i = 0; i < kDT; ++i) {
          const V3 nrm = texel_dir(i, j, kDT);
          float s1 = 0, s2 = 0, ws = 0;
          for (uint32_t r = 0; r < R; ++r) {
            const float c = dot(nrm, dirs[r]);
            if (c <= 0) continue;
            const float w = std::pow(c, 50.f);
            s1 += dist[r] * w;
            s2 += dist[r] * dist[r] * w;
            ws += w;
          }
          const size_t t = size_t(j) * kDT + size_t(i);
          out.d1[t] = ws > 0 ? s1 / ws : tmax;
          out.d2[t] = ws > 0 ? s2 / ws : tmax * tmax;
        }
    }
  };
  if (jobs && n > 1) jobs->parallel_for(n, 1, run);
  else run(0, n);

  // commit (after all of the batch traced: they read only the old values)
  for (uint32_t k = 0; k < n; ++k) {
    Probe& p = state_[batch[k]];
    const Result& r = res[k];
    const float h = p.updates == 0 ? 0.f : desc_.hysteresis;
    for (size_t t = 0; t < p.irr.size(); ++t) p.irr[t] = lerp3(r.irr[t], p.irr[t], h);
    for (size_t t = 0; t < p.d1.size(); ++t) {
      p.d1[t] = r.d1[t] + (p.d1[t] - r.d1[t]) * h;
      p.d2[t] = r.d2[t] + (p.d2[t] - r.d2[t]) * h;
    }
    p.active = r.active;
    ++p.updates;
    if (r.moved) {
      // a probe that was inside geometry starts again from its new place (traced first next time); one nudged off a surface keeps its light
      if (!r.active) p.updates = 0;
      p.offset = r.offset;
      ++st.relocated;
    }
    write_tiles(batch[k]);
  }
  st.probes = n;
  st.rays = uint64_t(n) * R;
  for (const Probe& p : state_) st.inactive += p.active ? 0 : 1;
  ++version_;
  return st;
}

V3 ProbeVolume::probe_irradiance(uint32_t i, V3 dir) const {
  const uint32_t x = i % desc_.counts[0], y = (i / desc_.counts[0]) % desc_.counts[1], z = i / (desc_.counts[0] * desc_.counts[1]);
  const uint32_t w = irradiance_width();
  float u, v;
  oct_encode(normalize(dir), &u, &v);
  const float fx = 1.f + (u * 0.5f + 0.5f) * kIT - 0.5f, fy = 1.f + (v * 0.5f + 0.5f) * kIT - 0.5f;
  const int x0 = std::clamp(int(std::floor(fx)), 0, kIT), y0 = std::clamp(int(std::floor(fy)), 0, kIT);
  const float ax = std::clamp(fx - float(x0), 0.f, 1.f), ay = std::clamp(fy - float(y0), 0.f, 1.f);
  const size_t ox = size_t(x + y * desc_.counts[0]) * kITile, oy = size_t(z) * kITile;
  auto at = [&](int tx, int ty) {
    const float* p = &irr_atlas_[((oy + size_t(ty)) * w + ox + size_t(tx)) * 4];
    return V3{p[0], p[1], p[2]};
  };
  return lerp3(lerp3(at(x0, y0), at(x0 + 1, y0), ax), lerp3(at(x0, y0 + 1), at(x0 + 1, y0 + 1), ax), ay);
}

V3 ProbeVolume::probe_distance(uint32_t i, V3 dir) const {
  const uint32_t x = i % desc_.counts[0], y = (i / desc_.counts[0]) % desc_.counts[1], z = i / (desc_.counts[0] * desc_.counts[1]);
  const uint32_t w = distance_width();
  float u, v;
  oct_encode(normalize(dir), &u, &v);
  const float fx = 1.f + (u * 0.5f + 0.5f) * kDT - 0.5f, fy = 1.f + (v * 0.5f + 0.5f) * kDT - 0.5f;
  const int x0 = std::clamp(int(std::floor(fx)), 0, kDT), y0 = std::clamp(int(std::floor(fy)), 0, kDT);
  const float ax = std::clamp(fx - float(x0), 0.f, 1.f), ay = std::clamp(fy - float(y0), 0.f, 1.f);
  const size_t ox = size_t(x + y * desc_.counts[0]) * kDTile, oy = size_t(z) * kDTile;
  auto at = [&](int tx, int ty) {
    const float* p = &dist_atlas_[((oy + size_t(ty)) * w + ox + size_t(tx)) * 4];
    return V3{p[0], p[1], 0};
  };
  return lerp3(lerp3(at(x0, y0), at(x0 + 1, y0), ax), lerp3(at(x0, y0 + 1), at(x0 + 1, y0 + 1), ax), ay);
}

V3 ProbeVolume::sample(V3 P, V3 N, V3 dir, V3 view, float* coverage, float* inner) const {
  const float smin = std::min(desc_.spacing.x, std::min(desc_.spacing.y, desc_.spacing.z));
  const V3 bias = (N * desc_.normal_bias - view * desc_.view_bias) * smin;
  const V3 Pb = P + bias;
  const float gs[3] = {(Pb.x - desc_.origin.x) / desc_.spacing.x, (Pb.y - desc_.origin.y) / desc_.spacing.y, (Pb.z - desc_.origin.z) / desc_.spacing.z};
  int base[3];
  float alpha[3], outside = 0;
  for (int a = 0; a < 3; ++a) {
    const int c = int(desc_.counts[a]);
    const float g = gs[a];
    outside = std::max(outside, std::max(-g, g - float(c - 1)));
    base[a] = c > 1 ? std::clamp(int(std::floor(g)), 0, c - 2) : 0;
    alpha[a] = c > 1 ? std::clamp(g - float(base[a]), 0.f, 1.f) : 0.f;
  }
  V3 sum{};
  float ws = 0;
  for (int k = 0; k < 8; ++k) {
    const int off[3] = {k & 1, (k >> 1) & 1, (k >> 2) & 1};
    int idx[3];
    float tri = 1;
    bool skip = false;
    for (int a = 0; a < 3; ++a) {
      idx[a] = base[a] + off[a];
      if (idx[a] >= int(desc_.counts[a])) { skip = true; break; }
      tri *= off[a] ? alpha[a] : 1.f - alpha[a];
    }
    if (skip) continue;
    const uint32_t pi = uint32_t(idx[0]) + desc_.counts[0] * (uint32_t(idx[1]) + desc_.counts[1] * uint32_t(idx[2]));
    if (!state_[pi].active || state_[pi].updates == 0) continue;
    const V3 pp = probe_position(pi);
    const V3 to_probe = normalize(pp - P);
    const float wrap = (dot(to_probe, N) + 1.f) * 0.5f;
    float w = wrap * wrap + 0.2f;
    const V3 pb = Pb - pp;
    const float d = length(pb);
    const V3 m = probe_distance(pi, d > 0 ? pb * (1.f / d) : N);
    if (d > m.x) {
      const float var = std::abs(m.x * m.x - m.y);
      const float diff = d - m.x;
      float cheb = var / (var + diff * diff);
      cheb = std::max(cheb * cheb * cheb, 0.f);
      w *= std::max(0.05f, cheb);
    }
    w = std::max(1e-6f, w);
    const float crush = 0.2f;
    if (w < crush) w *= w * w / (crush * crush);
    w *= tri;
    sum = sum + probe_irradiance(pi, dir) * w;
    ws += w;
  }
  if (coverage) *coverage = ws > 0 ? std::clamp(1.f - outside, 0.f, 1.f) : 0.f;
  if (inner) *inner = ws > 0 ? std::clamp(-outside, 0.f, 1.f) : 0.f;
  return ws > 0 ? sum * (1.f / ws) : V3{};
}

// ---- cascades ---------------------------------------------------------------------------------------------------------------------------
namespace {
VolumeDesc level_desc(const VolumeDesc& base, uint32_t c, V3 origin) {
  VolumeDesc d = base;
  const float f = float(1u << c);
  d.spacing = base.spacing * f;
  d.max_distance = base.max_distance * f;
  d.seed = base.seed + c * 7919u;
  d.origin = origin;
  return d;
}
}  // namespace

void ProbeCascades::configure(const VolumeDesc& base, uint32_t levels) {
  base_ = base;
  vols_.clear();
  levels = std::clamp(levels, 1u, 4u);
  for (uint32_t c = 0; c < levels; ++c) vols_.push_back(std::make_unique<ProbeVolume>(level_desc(base, c, base.origin)));
  snapped_ = false;
}

bool ProbeCascades::place(V3 centre) {
  bool changed = false;
  for (uint32_t c = 0; c < levels(); ++c) {
    const VolumeDesc& d = vols_[c]->desc();
    const V3 o = centre - V3{d.spacing.x * float(d.counts[0] - 1), d.spacing.y * float(d.counts[1] - 1), d.spacing.z * float(d.counts[2] - 1)} * 0.5f;
    if (snapped_ || o.x != d.origin.x || o.y != d.origin.y || o.z != d.origin.z) {
      vols_[c] = std::make_unique<ProbeVolume>(level_desc(base_, c, o));
      changed = true;
    }
  }
  snapped_ = false;
  return changed;
}

uint32_t ProbeCascades::follow(V3 centre) {
  uint32_t fresh = 0;
  for (uint32_t c = 0; c < levels(); ++c) {
    ProbeVolume& v = *vols_[c];
    const VolumeDesc& d = v.desc();
    const float sp[3] = {d.spacing.x, d.spacing.y, d.spacing.z}, ce[3] = {centre.x, centre.y, centre.z}, org[3] = {d.origin.x, d.origin.y, d.origin.z};
    double want[3];
    int delta[3];
    bool far = !snapped_;
    for (int a = 0; a < 3; ++a) {
      // cell k's centre is (k + 0.5) * spacing; the camera's cell sits in the middle of the grid
      const double k0 = std::floor(double(ce[a]) / sp[a]) - double(d.counts[a] / 2);
      want[a] = (k0 + 0.5) * sp[a];
      const double dk = std::round((want[a] - double(org[a])) / sp[a]);
      delta[a] = int(std::clamp(dk, -1e6, 1e6));
      if (std::abs(dk) >= double(d.counts[a])) far = true;
    }
    if (far) {
      vols_[c] = std::make_unique<ProbeVolume>(level_desc(base_, c, V3{float(want[0]), float(want[1]), float(want[2])}));
      fresh += vols_[c]->probe_count();
    } else if (delta[0] || delta[1] || delta[2]) {
      const uint32_t before = v.fresh_probes();
      v.scroll(delta[0], delta[1], delta[2]);
      fresh += v.fresh_probes() - std::min(before, v.fresh_probes());
    }
  }
  snapped_ = true;
  return fresh;
}

uint32_t ProbeCascades::probe_count() const {
  uint32_t n = 0;
  for (const auto& v : vols_) n += v->probe_count();
  return n;
}

UpdateStats ProbeCascades::update(const TraceScene& scene, const Lights& lights, uint32_t budget, JobSystem* jobs) {
  UpdateStats st;
  const uint32_t L = levels();
  std::vector<uint32_t> share(L, 0);
  if (budget == 0) {
    for (uint32_t c = 0; c < L; ++c) share[c] = vols_[c]->probe_count();
  } else {
    uint32_t left = std::min(budget, probe_count());
    for (uint32_t c = 0; c < L && left; ++c) {   // new probes first, finest level first
      share[c] = std::min(vols_[c]->fresh_probes(), left);
      left -= share[c];
    }
    static constexpr uint32_t kWeight[4] = {4, 2, 1, 1};
    uint32_t wsum = 0;
    for (uint32_t c = 0; c < L; ++c) wsum += kWeight[c];
    const uint32_t pool = left;
    for (uint32_t c = 0; c < L && left; ++c) {
      const uint32_t want = std::min({pool * kWeight[c] / wsum, vols_[c]->probe_count() - share[c], left});
      share[c] += want;
      left -= want;
    }
    for (uint32_t c = 0; c < L && left; ++c) {   // rounding: the rest goes to whoever has room
      const uint32_t more = std::min(vols_[c]->probe_count() - share[c], left);
      share[c] += more;
      left -= more;
    }
  }
  for (uint32_t c = 0; c < L; ++c) {
    if (!share[c]) {
      for (uint32_t i = 0; i < vols_[c]->probe_count(); ++i) st.inactive += vols_[c]->probe_active(i) ? 0 : 1;
      continue;
    }
    const UpdateStats s = vols_[c]->update(scene, lights, share[c], jobs);
    st.probes += s.probes;
    st.rays += s.rays;
    st.inactive += s.inactive;
    st.relocated += s.relocated;
  }
  return st;
}

V3 ProbeCascades::sample(V3 P, V3 N, V3 dir, V3 view, float* coverage) const {
  V3 sum{};
  float remain = 1.f;
  for (uint32_t c = 0; c < levels() && remain > 0.f; ++c) {
    float cov = 0, inner = 0;
    const V3 e = vols_[c]->sample(P, N, dir, view, &cov, &inner);
    const float use = c + 1 == levels() ? cov : inner;   // the outermost level fades out beyond its last probes
    sum = sum + e * (use * remain);
    remain *= 1.f - use;
  }
  if (coverage) *coverage = 1.f - remain;
  return remain < 1.f ? sum * (1.f / (1.f - remain)) : V3{};
}

void ProbeCascades::irradiance_atlas(std::vector<float>* out, uint32_t* w, uint32_t* h) const {
  out->clear();
  *w = vols_.empty() ? 0 : vols_[0]->irradiance_width();
  *h = 0;
  for (const auto& v : vols_) {
    out->insert(out->end(), v->irradiance_atlas().begin(), v->irradiance_atlas().end());
    *h += v->irradiance_height();
  }
}

void ProbeCascades::distance_atlas(std::vector<float>* out, uint32_t* w, uint32_t* h) const {
  out->clear();
  *w = vols_.empty() ? 0 : vols_[0]->distance_width();
  *h = 0;
  for (const auto& v : vols_) {
    out->insert(out->end(), v->distance_atlas().begin(), v->distance_atlas().end());
    *h += v->distance_height();
  }
}

}  // namespace ignis::gi
