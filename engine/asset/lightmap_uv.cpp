#include "asset/lightmap_uv.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace ignis {

namespace {

struct V3 { double x, y, z; };
V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(V3 a) { return std::sqrt(dot(a, a)); }

uint32_t find(std::vector<uint32_t>& p, uint32_t x) {
  while (p[x] != x) { p[x] = p[p[x]]; x = p[x]; }
  return x;
}

template <class T>
void copy_attr(std::vector<T>& a, size_t comps, size_t nv, const std::vector<uint32_t>& src) {
  if (a.size() != nv * comps) return;
  std::vector<T> out(src.size() * comps);
  for (size_t i = 0; i < src.size(); ++i) std::copy_n(a.begin() + std::ptrdiff_t(size_t(src[i]) * comps), comps, out.begin() + std::ptrdiff_t(i * comps));
  a.swap(out);
}

struct Chart {
  std::vector<uint32_t> tris;
  std::vector<uint32_t> verts;            // new (split) vertex indices of this chart
  std::vector<double> uv;                 // 2 per entry of verts, chart-local
  double w = 0, h = 0, area = 0;
  double ox = 0, oy = 0;                  // placement
};

// Shelf packing in object units; returns the height used (width `side`), or a negative value when a chart is wider than the side.
double pack(std::vector<Chart>& charts, const std::vector<uint32_t>& order, double side, double pad) {
  double x = pad, y = pad, shelf = 0;
  for (uint32_t c : order) {
    Chart& ch = charts[c];
    if (ch.w + 2 * pad > side) return -1;
    if (x + ch.w + pad > side) { y += shelf + pad; x = pad; shelf = 0; }
    ch.ox = x;
    ch.oy = y;
    x += ch.w + pad;
    shelf = std::max(shelf, ch.h);
  }
  return y + shelf + pad;
}

}  // namespace

bool generate_lightmap_uvs(gltf::Primitive& p, const LightmapUvOptions& opt, LightmapUvStats* stats) {
  const size_t nv = p.vertex_count(), T = p.indices.size() / 3;
  if (nv == 0 || T == 0) return false;
  for (uint32_t i : p.indices) if (i >= nv) return false;
  auto P = [&](uint32_t v) { return V3{p.positions[size_t(v) * 3], p.positions[size_t(v) * 3 + 1], p.positions[size_t(v) * 3 + 2]}; };

  // face normals and their dominant axis direction (0..5)
  std::vector<V3> fn(T);
  std::vector<double> farea(T);
  std::vector<uint8_t> dir(T);
  double total_area = 0;
  for (size_t t = 0; t < T; ++t) {
    const V3 n = cross(sub(P(p.indices[t * 3 + 1]), P(p.indices[t * 3])), sub(P(p.indices[t * 3 + 2]), P(p.indices[t * 3])));
    const double l = len(n);
    farea[t] = l * 0.5;
    total_area += farea[t];
    fn[t] = l > 0 ? V3{n.x / l, n.y / l, n.z / l} : V3{0, 1, 0};
    const double a[3] = {std::fabs(fn[t].x), std::fabs(fn[t].y), std::fabs(fn[t].z)};
    const int ax = a[0] >= a[1] && a[0] >= a[2] ? 0 : (a[1] >= a[2] ? 1 : 2);
    const double s = ax == 0 ? fn[t].x : ax == 1 ? fn[t].y : fn[t].z;
    dir[t] = uint8_t(ax * 2 + (s < 0 ? 1 : 0));
  }
  if (!(total_area > 0)) return false;

  // weld positions, then join triangles of one direction that share an edge
  std::vector<uint32_t> pid(nv);
  {
    struct K { float v[3]; bool operator==(const K& o) const { return std::memcmp(v, o.v, sizeof v) == 0; } };
    struct H { size_t operator()(const K& k) const { uint32_t b[3]; std::memcpy(b, k.v, 12); return size_t(b[0] * 73856093u ^ b[1] * 19349663u ^ b[2] * 83492791u); } };
    std::unordered_map<K, uint32_t, H> weld;
    for (size_t v = 0; v < nv; ++v) {
      K k{{p.positions[v * 3] + 0.f, p.positions[v * 3 + 1] + 0.f, p.positions[v * 3 + 2] + 0.f}};
      pid[v] = weld.emplace(k, uint32_t(weld.size())).first->second;
    }
  }
  std::vector<uint32_t> parent(T);
  std::iota(parent.begin(), parent.end(), 0u);
  {
    std::unordered_map<uint64_t, uint32_t> edge_owner;   // (edge, dir) -> a triangle
    for (size_t t = 0; t < T; ++t)
      for (int k = 0; k < 3; ++k) {
        uint32_t a = pid[p.indices[t * 3 + size_t(k)]], b = pid[p.indices[t * 3 + size_t((k + 1) % 3)]];
        if (a > b) std::swap(a, b);
        const uint64_t key = ((uint64_t(a) << 32 | b) * 8) + dir[t];
        auto [it, fresh] = edge_owner.emplace(key, uint32_t(t));
        if (!fresh) {
          const uint32_t r1 = find(parent, uint32_t(t)), r2 = find(parent, it->second);
          if (r1 != r2) parent[r1] = r2;
        }
      }
  }
  std::vector<Chart> charts;
  std::vector<uint32_t> chart_of(T);
  {
    std::unordered_map<uint32_t, uint32_t> root_chart;
    for (size_t t = 0; t < T; ++t) {
      auto [it, fresh] = root_chart.emplace(find(parent, uint32_t(t)), uint32_t(charts.size()));
      if (fresh) charts.emplace_back();
      chart_of[t] = it->second;
      charts[it->second].tris.push_back(uint32_t(t));
    }
  }

  // split vertices per chart: (vertex, chart) -> new vertex
  std::vector<uint32_t> src;   // new vertex -> original vertex
  std::vector<uint32_t> new_idx(p.indices.size());
  {
    std::unordered_map<uint64_t, uint32_t> remap;
    for (size_t t = 0; t < T; ++t)
      for (int k = 0; k < 3; ++k) {
        const uint32_t v = p.indices[t * 3 + size_t(k)];
        auto [it, fresh] = remap.emplace(uint64_t(v) << 32 | chart_of[t], uint32_t(src.size()));
        if (fresh) {
          src.push_back(v);
          charts[chart_of[t]].verts.push_back(it->second);
        }
        new_idx[t * 3 + size_t(k)] = it->second;
      }
  }

  // project each chart onto the plane of its mean normal, principal axis horizontal
  std::vector<double> local(src.size() * 2, 0.0);   // chart-local uv per new vertex
  for (Chart& ch : charts) {
    for (uint32_t t : ch.tris) ch.area += farea[t];
    // the chart's axis: every face normal is within 55 degrees of it, so no triangle flips in the projection
    const int d = dir[ch.tris[0]];
    V3 n{0, 0, 0};
    (d / 2 == 0 ? n.x : d / 2 == 1 ? n.y : n.z) = (d & 1) ? -1.0 : 1.0;
    const V3 helper = std::fabs(n.y) < 0.9 ? V3{0, 1, 0} : V3{1, 0, 0};
    V3 u = cross(helper, n);
    u = {u.x / len(u), u.y / len(u), u.z / len(u)};
    const V3 w = cross(n, u);
    double mx = 0, my = 0;
    for (uint32_t v : ch.verts) {
      const V3 q = P(src[v]);
      local[v * 2] = dot(q, u);
      local[v * 2 + 1] = dot(q, w);
      mx += local[v * 2];
      my += local[v * 2 + 1];
    }
    mx /= double(ch.verts.size());
    my /= double(ch.verts.size());
    double cxx = 0, cxy = 0, cyy = 0;
    for (uint32_t v : ch.verts) {
      const double dx = local[v * 2] - mx, dy = local[v * 2 + 1] - my;
      cxx += dx * dx; cxy += dx * dy; cyy += dy * dy;
    }
    const double ang = 0.5 * std::atan2(2 * cxy, cxx - cyy);   // principal axis
    const double c = std::cos(-ang), s = std::sin(-ang);
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    for (uint32_t v : ch.verts) {
      const double dx = local[v * 2] - mx, dy = local[v * 2 + 1] - my;
      local[v * 2] = dx * c - dy * s;
      local[v * 2 + 1] = dx * s + dy * c;
      for (int a = 0; a < 2; ++a) { lo[a] = std::min(lo[a], local[v * 2 + size_t(a)]); hi[a] = std::max(hi[a], local[v * 2 + size_t(a)]); }
    }
    for (uint32_t v : ch.verts) { local[v * 2] -= lo[0]; local[v * 2 + 1] -= lo[1]; }
    ch.w = std::max(hi[0] - lo[0], 1e-9);
    ch.h = std::max(hi[1] - lo[1], 1e-9);
    if (ch.w < ch.h) {   // lie down: shelves pack better
      for (uint32_t v : ch.verts) std::swap(local[v * 2], local[v * 2 + 1]);
      std::swap(ch.w, ch.h);
    }
  }

  // pack: grow the square until everything fits with the padding (which is in texels, so it scales with the square)
  std::vector<uint32_t> order(charts.size());
  std::iota(order.begin(), order.end(), 0u);
  std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return charts[a].h != charts[b].h ? charts[a].h > charts[b].h : a < b; });
  double box_area = 0;
  for (const Chart& ch : charts) box_area += ch.w * ch.h;
  const double res = std::max(opt.resolution, 8u), pad_texels = std::clamp(double(opt.padding), 0.0, res / 8);
  double side = std::sqrt(box_area) * 1.05, used = 0;
  for (int it = 0; it < 400; ++it) {
    const double pad = pad_texels * side / res;
    used = pack(charts, order, side, pad);
    if (used >= 0 && used <= side) break;
    side *= 1.04;
  }
  const double scale_to = std::max(side, used);   // gave up (too many charts for the padding): the layout still does not overlap
  p.uv1.assign(src.size() * 2, 0.f);
  for (const Chart& ch : charts)
    for (uint32_t v : ch.verts) {
      p.uv1[size_t(v) * 2] = float((ch.ox + local[size_t(v) * 2]) / scale_to);
      p.uv1[size_t(v) * 2 + 1] = float((ch.oy + local[size_t(v) * 2 + 1]) / scale_to);
    }

  // apply the split to every other attribute
  copy_attr(p.positions, 3, nv, src);
  copy_attr(p.normals, 3, nv, src);
  copy_attr(p.tangents, 4, nv, src);
  copy_attr(p.uv0, 2, nv, src);
  copy_attr(p.colors, 4, nv, src);
  copy_attr(p.joints, 4, nv, src);
  copy_attr(p.weights, 4, nv, src);
  for (gltf::MorphTarget& mt : p.targets) {
    copy_attr(mt.positions, 3, nv, src);
    copy_attr(mt.normals, 3, nv, src);
  }
  p.indices.swap(new_idx);
  p.lods.clear();   // they indexed the old vertices
  if (stats) {
    stats->charts = uint32_t(charts.size());
    stats->split_vertices = uint32_t(src.size() - std::min(src.size(), nv));
    double a2 = 0;
    for (size_t t = 0; t < T; ++t) {
      const float* a = &p.uv1[size_t(p.indices[t * 3]) * 2];
      const float* b = &p.uv1[size_t(p.indices[t * 3 + 1]) * 2];
      const float* c = &p.uv1[size_t(p.indices[t * 3 + 2]) * 2];
      a2 += std::fabs(double(b[0] - a[0]) * double(c[1] - a[1]) - double(c[0] - a[0]) * double(b[1] - a[1])) * 0.5;
    }
    stats->utilization = float(a2);
  }
  return true;
}

size_t generate_lightmap_uvs(gltf::Asset& asset, const LightmapUvOptions& opt) {
  size_t n = 0;
  for (gltf::Mesh& m : asset.meshes)
    for (gltf::Primitive& p : m.primitives) n += generate_lightmap_uvs(p, opt) ? 1 : 0;
  return n;
}

}  // namespace ignis
