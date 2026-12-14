#include "nav/nav.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace ignis::nav {

namespace {

constexpr float kEps = 1e-4f;

inline float sqr(float x) { return x * x; }
inline float dist3(const float a[3], const float b[3]) { return std::sqrt(sqr(a[0] - b[0]) + sqr(a[1] - b[1]) + sqr(a[2] - b[2])); }
inline void copy3(float d[3], const float s[3]) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; }

void rotate(const float q[4], const float v[3], float out[3]) {   // q * v * q^-1 (q unit, xyzw)
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  const float tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
  out[0] = v[0] + w * tx + (y * tz - z * ty);
  out[1] = v[1] + w * ty + (z * tx - x * tz);
  out[2] = v[2] + w * tz + (x * ty - y * tx);
}
void unrotate(const float q[4], const float v[3], float out[3]) { const float c[4] = {-q[0], -q[1], -q[2], q[3]}; rotate(c, v, out); }

// ---- polygons / tiles -----------------------------------------------------------------------------------------------------------
struct Link {
  PolyRef to = 0;
  float lo = 0, hi = 0;   // world interval of the shared edge along its axis (z for sides 0/1, x for sides 2/3)
  uint8_t side = 0;       // 0 +x, 1 -x, 2 +z, 3 -z
};

struct Poly {
  int32_t x0 = 0, z0 = 0, x1 = 0, z1 = 0;   // cell range, global grid: [x0, x1) x [z0, z1)
  float y0 = 0, gx = 0, gz = 0;             // plane: y at the (x0, z0) corner and the slopes per metre
  uint8_t area = kAreaGround;
  uint32_t first_link = 0, n_links = 0;
};

struct Span { int32_t smin, smax; float ytop; uint8_t area; };

struct Cache { std::vector<std::vector<Span>> cols; };

struct Tile {
  bool built = false;
  bool dirty = false, reread = false;
  std::vector<Poly> polys;
  std::vector<Link> links;
  std::vector<std::vector<uint16_t>> grid;   // tile_cells^2: polygons covering each cell
  std::unique_ptr<Cache> cache;
};

struct VolRec { uint32_t id; Volume v; bool dyn; };
struct OffRec { uint32_t id; OffMeshLink l; PolyRef pa = 0, pb = 0; float pta[3] = {}, ptb[3] = {}; };

constexpr uint32_t kMagic = 0x56414E49u;   // "INAV"
constexpr uint32_t kFileVersion = 1;

}  // namespace

// ---- Geometry / Volume --------------------------------------------------------------------------------------------------------------
void Geometry::add_triangle(const float a[3], const float b[3], const float c[3], uint8_t area) {
  const uint32_t base = uint32_t(vertices.size() / 3);
  for (const float* v : {a, b, c}) vertices.insert(vertices.end(), v, v + 3);
  indices.push_back(base); indices.push_back(base + 1); indices.push_back(base + 2);
  areas.resize(indices.size() / 3 - 1, kAreaGround);
  areas.push_back(area);
}

void Geometry::add_box(const float centre[3], const float half[3], const float rot[4], uint8_t area) {
  float c[8][3];
  for (int i = 0; i < 8; ++i) {
    const float l[3] = {(i & 1 ? 1.f : -1.f) * half[0], (i & 2 ? 1.f : -1.f) * half[1], (i & 4 ? 1.f : -1.f) * half[2]};
    rotate(rot, l, c[i]);
    for (int k = 0; k < 3; ++k) c[i][k] += centre[k];
  }
  // faces as (a, b, c, d) counter-clockwise seen from outside
  static const int F[6][4] = {{1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4}, {4, 5, 7, 6}, {0, 2, 3, 1}};   // +x -x +y -y +z -z
  for (const auto& f : F) {
    add_triangle(c[f[0]], c[f[1]], c[f[2]], area);
    add_triangle(c[f[0]], c[f[2]], c[f[3]], area);
  }
}

bool Volume::contains(const float p[3]) const {
  const float d[3] = {p[0] - centre[0], p[1] - centre[1], p[2] - centre[2]};
  if (shape == VolumeShape::Cylinder) return std::fabs(d[1]) <= half[1] && d[0] * d[0] + d[2] * d[2] <= half[0] * half[0];
  float l[3];
  unrotate(rot, d, l);
  return std::fabs(l[0]) <= half[0] && std::fabs(l[1]) <= half[1] && std::fabs(l[2]) <= half[2];
}

void Volume::bounds(float lo[3], float hi[3]) const {
  if (shape == VolumeShape::Cylinder) {
    const float e[3] = {half[0], half[1], half[0]};
    for (int k = 0; k < 3; ++k) { lo[k] = centre[k] - e[k]; hi[k] = centre[k] + e[k]; }
    return;
  }
  for (int k = 0; k < 3; ++k) { lo[k] = 1e30f; hi[k] = -1e30f; }
  for (int i = 0; i < 8; ++i) {
    const float l[3] = {(i & 1 ? 1.f : -1.f) * half[0], (i & 2 ? 1.f : -1.f) * half[1], (i & 4 ? 1.f : -1.f) * half[2]};
    float w[3];
    rotate(rot, l, w);
    for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], centre[k] + w[k]); hi[k] = std::max(hi[k], centre[k] + w[k]); }
  }
}

float Path::length() const {
  float l = 0;
  for (size_t i = 1; i < points.size(); ++i) l += dist3(points[i - 1].p, points[i].p);
  return l;
}

// ---- NavMesh::Impl ------------------------------------------------------------------------------------------------------------------
struct NavMesh::Impl {
  Settings s;
  GeometrySource src;
  bool ok = false;
  int gw = 0, gh = 0, tw = 0, th = 0, T = 32, pad = 2;
  float cs = 0.5f, ch = 0.2f;
  int h_vox = 9, climb_vox = 2;
  float cos_slope = 0.7f;
  std::vector<Tile> tiles;
  uint32_t revision = 0, rebuilt = 0;
  std::vector<VolRec> vols;
  uint32_t next_handle = 1;
  std::vector<OffRec> offs;
  std::unordered_map<PolyRef, std::vector<uint32_t>> off_index;   // poly -> (record << 1 | reverse)

  // ---------------- geometry helpers ----------------
  float wx(int cell) const { return s.bmin[0] + float(cell) * cs; }
  float wz(int cell) const { return s.bmin[2] + float(cell) * cs; }
  static PolyRef make_ref(int tile, size_t poly) { return (uint32_t(tile + 1) << 16) | uint32_t(poly & 0xFFFF); }
  int ref_tile(PolyRef r) const { return int(r >> 16) - 1; }
  const Poly* poly_of(PolyRef r, const Tile** tile = nullptr) const {
    const int ti = ref_tile(r);
    if (ti < 0 || ti >= int(tiles.size())) return nullptr;
    const Tile& t = tiles[size_t(ti)];
    const size_t pi = r & 0xFFFF;
    if (!t.built || pi >= t.polys.size()) return nullptr;
    if (tile) *tile = &t;
    return &t.polys[pi];
  }
  float plane_y(const Poly& p, float x, float z) const { return p.y0 + p.gx * (x - wx(p.x0)) + p.gz * (z - wz(p.z0)); }
  void clamp_xz(const Poly& p, float x, float z, float* cx, float* cz) const {
    *cx = std::min(std::max(x, wx(p.x0)), wx(p.x1));
    *cz = std::min(std::max(z, wz(p.z0)), wz(p.z1));
  }
  bool inside_xz(const Poly& p, float x, float z, float e = 1e-3f) const { return x >= wx(p.x0) - e && x <= wx(p.x1) + e && z >= wz(p.z0) - e && z <= wz(p.z1) + e; }

  bool setup(const Settings& in, std::string* error) {
    auto fail = [&](const char* m) { if (error) *error = m; return false; };
    s = in;
    if (!(s.cell_size > 0.01f) || !(s.cell_height > 0.005f)) return fail("cell size / height too small");
    if (s.tile_cells < 4 || s.tile_cells > 128) return fail("tile_cells must be 4..128");
    for (int k = 0; k < 3; ++k) if (!(s.bmax[k] > s.bmin[k])) return fail("empty bake bounds");
    if (!(s.agent_radius >= 0) || !(s.agent_height > 0) || !(s.max_climb >= 0)) return fail("bad agent size");
    cs = s.cell_size; ch = s.cell_height; T = s.tile_cells;
    const double gwd = std::ceil(double(s.bmax[0] - s.bmin[0]) / cs), ghd = std::ceil(double(s.bmax[2] - s.bmin[2]) / cs);
    if (gwd > 60000 || ghd > 60000 || gwd < 1 || ghd < 1) return fail("bake bounds too large for the cell size");
    gw = int(gwd); gh = int(ghd);
    tw = (gw + T - 1) / T; th = (gh + T - 1) / T;
    if (double(tw) * th > 60000) return fail("too many tiles");
    // every size below becomes a voxel count in int arithmetic
    if (!(double(s.bmax[1] - s.bmin[1]) / ch <= 60000)) return fail("bake bounds too tall for the cell height");
    if (!(double(s.agent_radius) / cs <= 1000)) return fail("agent radius too large for the cell size");
    if (!(double(s.agent_height) / ch <= 60000) || !(double(s.max_climb) / ch <= 60000)) return fail("agent height / climb too large for the cell height");
    const int r = int(std::ceil(s.agent_radius / cs));
    pad = r + 2;
    h_vox = int(std::ceil(s.agent_height / ch));
    climb_vox = int(std::floor(s.max_climb / ch));
    cos_slope = std::cos(std::min(89.f, std::max(0.f, s.max_slope_deg)) * 3.14159265f / 180.f);
    tiles.clear();
    tiles.resize(size_t(tw) * th);
    ok = true;
    return true;
  }

  // ---------------- rasterisation ----------------
  struct Grid { int W; float ox, oz; int H; float oy; };
  static void divide(const float* in, int nin, float* out1, int* n1, float* out2, int* n2, float pos, int axis) {
    float d[12];
    for (int i = 0; i < nin; ++i) d[i] = pos - in[i * 3 + axis];
    int m = 0, n = 0;
    for (int i = 0, j = nin - 1; i < nin; j = i, ++i) {
      const bool ina = d[j] >= 0, inb = d[i] >= 0;
      if (ina != inb) {
        const float s = d[j] / (d[j] - d[i]);
        for (int k = 0; k < 3; ++k) out1[m * 3 + k] = out2[n * 3 + k] = in[j * 3 + k] + (in[i * 3 + k] - in[j * 3 + k]) * s;
        ++m; ++n;
        if (d[i] > 0) { for (int k = 0; k < 3; ++k) out1[m * 3 + k] = in[i * 3 + k]; ++m; }
        else if (d[i] < 0) { for (int k = 0; k < 3; ++k) out2[n * 3 + k] = in[i * 3 + k]; ++n; }
      } else {
        if (d[i] >= 0) {
          for (int k = 0; k < 3; ++k) out1[m * 3 + k] = in[i * 3 + k];
          ++m;
          if (d[i] != 0) continue;
        }
        for (int k = 0; k < 3; ++k) out2[n * 3 + k] = in[i * 3 + k];
        ++n;
      }
    }
    *n1 = m; *n2 = n;
  }

  void add_span(std::vector<Span>& col, Span ns) const {
    // merge every overlapping span into ns
    size_t i = 0;
    while (i < col.size()) {
      Span& o = col[i];
      if (o.smin <= ns.smax && o.smax >= ns.smin) {
        if (std::abs(ns.smax - o.smax) <= climb_vox) {
          if (o.smax > ns.smax || (o.smax == ns.smax && o.ytop > ns.ytop)) { ns.ytop = o.ytop; }
          ns.area = std::max(ns.area, o.area);
        } else if (o.smax > ns.smax) {
          ns.area = o.area; ns.ytop = o.ytop;
        }
        ns.smin = std::min(ns.smin, o.smin);
        ns.smax = std::max(ns.smax, o.smax);
        col.erase(col.begin() + long(i));
      } else {
        ++i;
      }
    }
    size_t at = 0;
    while (at < col.size() && col[at].smin < ns.smin) ++at;
    col.insert(col.begin() + long(at), ns);
  }

  void rasterize_tri(const Grid& g, Cache& cache, const float v0[3], const float v1[3], const float v2[3], uint8_t area) const {
    float e0[3], e1[3], n[3];
    for (int k = 0; k < 3; ++k) { e0[k] = v1[k] - v0[k]; e1[k] = v2[k] - v0[k]; }
    n[0] = e0[1] * e1[2] - e0[2] * e1[1]; n[1] = e0[2] * e1[0] - e0[0] * e1[2]; n[2] = e0[0] * e1[1] - e0[1] * e1[0];
    const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (nl < 1e-12f) return;
    const bool walkable = n[1] / nl > cos_slope && area != kAreaNone;
    const float lo[3] = {std::min({v0[0], v1[0], v2[0]}), std::min({v0[1], v1[1], v2[1]}), std::min({v0[2], v1[2], v2[2]})};
    const float hi[3] = {std::max({v0[0], v1[0], v2[0]}), std::max({v0[1], v1[1], v2[1]}), std::max({v0[2], v1[2], v2[2]})};
    const float ext = float(g.W) * cs;
    if (hi[0] < g.ox || lo[0] > g.ox + ext || hi[2] < g.oz || lo[2] > g.oz + ext) return;
    if (hi[1] < g.oy || lo[1] > g.oy + float(g.H) * ch) return;
    int z0 = int(std::floor((lo[2] - g.oz) / cs)), z1 = int(std::floor((hi[2] - g.oz) / cs));
    z0 = std::max(z0, 0); z1 = std::min(z1, g.W - 1);
    float buf[4][7 * 3];
    float* in = buf[0];
    int nin = 3;
    for (int k = 0; k < 3; ++k) { in[k] = v0[k]; in[3 + k] = v1[k]; in[6 + k] = v2[k]; }
    for (int z = z0; z <= z1; ++z) {
      float *row = buf[1], *rest = buf[2];
      int nrow = 0, nrest = 0;
      divide(in, nin, row, &nrow, rest, &nrest, g.oz + float(z + 1) * cs, 2);
      std::memcpy(buf[0], rest, sizeof(float) * 3 * size_t(nrest));
      in = buf[0]; nin = nrest;
      if (nrow < 3) continue;
      float rlo = 1e30f, rhi = -1e30f;
      for (int i = 0; i < nrow; ++i) { rlo = std::min(rlo, row[i * 3]); rhi = std::max(rhi, row[i * 3]); }
      int x0 = int(std::floor((rlo - g.ox) / cs)), x1 = int(std::floor((rhi - g.ox) / cs));
      x0 = std::max(x0, 0); x1 = std::min(x1, g.W - 1);
      float rowbuf[7 * 3];
      std::memcpy(rowbuf, row, sizeof(float) * 3 * size_t(nrow));
      int nr = nrow;
      for (int x = x0; x <= x1; ++x) {
        float cell[7 * 3], rem[7 * 3];
        int nc = 0, nrem = 0;
        divide(rowbuf, nr, cell, &nc, rem, &nrem, g.ox + float(x + 1) * cs, 0);
        std::memcpy(rowbuf, rem, sizeof(float) * 3 * size_t(nrem));
        nr = nrem;
        if (nc < 3) continue;
        float ymin = 1e30f, ymax = -1e30f;
        for (int i = 0; i < nc; ++i) { ymin = std::min(ymin, cell[i * 3 + 1]); ymax = std::max(ymax, cell[i * 3 + 1]); }
        if (ymax < g.oy || ymin > g.oy + float(g.H) * ch) continue;
        int smin = int(std::floor((ymin - g.oy) / ch)), smax = int(std::ceil((ymax - g.oy) / ch));
        smin = std::max(smin, 0); smax = std::min(smax, g.H);
        if (smax <= smin) smax = smin + 1;
        Span sp;
        sp.smin = smin; sp.smax = smax; sp.area = walkable ? area : kAreaNone;
        // the height of the triangle's plane at the cell centre, kept inside what the clipped polygon covers
        const float cx = g.ox + (float(x) + 0.5f) * cs, cz = g.oz + (float(z) + 0.5f) * cs;
        float yc = v0[1] - (n[0] * (cx - v0[0]) + n[2] * (cz - v0[2])) / n[1];
        if (n[1] == 0) yc = ymax;
        sp.ytop = std::min(std::max(yc, ymin), ymax);
        add_span(cache.cols[size_t(z) * size_t(g.W) + size_t(x)], sp);
      }
    }
  }

  Grid grid_of(int tx, int tz) const {
    Grid g;
    g.W = T + 2 * pad;
    g.ox = s.bmin[0] + float(tx * T - pad) * cs;
    g.oz = s.bmin[2] + float(tz * T - pad) * cs;
    g.oy = s.bmin[1];
    g.H = int(std::ceil((s.bmax[1] - s.bmin[1]) / ch));
    return g;
  }

  void raster_tile(int tx, int tz, Tile& t) const {
    const Grid g = grid_of(tx, tz);
    t.cache = std::make_unique<Cache>();
    t.cache->cols.assign(size_t(g.W) * size_t(g.W), {});
    if (!src) return;
    Geometry geo;
    const float lo[3] = {g.ox, s.bmin[1], g.oz}, hi[3] = {g.ox + float(g.W) * cs, s.bmax[1], g.oz + float(g.W) * cs};
    src(lo, hi, &geo);
    const size_t nt = geo.triangle_count();
    for (size_t i = 0; i < nt; ++i) {
      const uint32_t a = geo.indices[i * 3], b = geo.indices[i * 3 + 1], c = geo.indices[i * 3 + 2];
      if (size_t(std::max({a, b, c})) * 3 + 2 >= geo.vertices.size()) continue;
      const uint8_t area = i < geo.areas.size() ? geo.areas[i] : kAreaGround;
      rasterize_tri(g, *t.cache, &geo.vertices[a * 3], &geo.vertices[b * 3], &geo.vertices[c * 3], area);
    }
  }

  // ---------------- polygons from spans ----------------
  struct Cell { int cx, cz; int smax; float y; uint8_t area; bool alive; bool used; int ceil_v; };

  void build_polys(int tx, int tz, Tile& t) {
    t.polys.clear();
    t.grid.assign(size_t(T) * T, {});
    t.built = true;
    if (!t.cache) return;
    const Grid g = grid_of(tx, tz);
    const int W = g.W;
    const std::vector<std::vector<Span>>& cols = t.cache->cols;

    // working copy of the areas (filters and volumes edit them without touching the cache)
    std::vector<std::vector<uint8_t>> area(cols.size());
    for (size_t i = 0; i < cols.size(); ++i) {
      area[i].resize(cols[i].size());
      for (size_t k = 0; k < cols[i].size(); ++k) area[i][k] = cols[i][k].area;
    }
    // low hanging obstacles become walkable: an unwalkable span right above a walkable one that is within a step
    for (size_t i = 0; i < cols.size(); ++i)
      for (size_t k = 1; k < cols[i].size(); ++k)
        if (area[i][k] == kAreaNone && area[i][k - 1] != kAreaNone && cols[i][k].smax - cols[i][k - 1].smax <= climb_vox) area[i][k] = area[i][k - 1];
    // not enough headroom
    for (size_t i = 0; i < cols.size(); ++i)
      for (size_t k = 0; k < cols[i].size(); ++k) {
        const int top = cols[i][k].smax, ceiling = k + 1 < cols[i].size() ? cols[i][k + 1].smin : std::numeric_limits<int>::max() / 2;
        if (ceiling - top < h_vox) area[i][k] = kAreaNone;
      }
    // volumes: repaint the cells they cover (the sample point is clamped to the agent's height range above the floor)
    std::vector<const VolRec*> vv;
    {
      const float lo[3] = {g.ox, s.bmin[1], g.oz}, hi[3] = {g.ox + float(W) * cs, s.bmax[1], g.oz + float(W) * cs};
      for (const VolRec& v : vols) {
        float vlo[3], vhi[3];
        v.v.bounds(vlo, vhi);
        if (vhi[0] < lo[0] || vlo[0] > hi[0] || vhi[2] < lo[2] || vlo[2] > hi[2]) continue;
        vv.push_back(&v);
      }
    }
    if (!vv.empty()) {
      for (int z = 0; z < W; ++z)
        for (int x = 0; x < W; ++x) {
          const size_t ci = size_t(z) * size_t(W) + size_t(x);
          for (size_t k = 0; k < cols[ci].size(); ++k) {
            if (area[ci][k] == kAreaNone) continue;
            const float floor_y = cols[ci][k].ytop;
            for (const VolRec* v : vv) {
              const float yc = std::min(std::max(v->v.centre[1], floor_y + 0.5f * ch), floor_y + s.agent_height);
              const float p[3] = {g.ox + (float(x) + 0.5f) * cs, yc, g.oz + (float(z) + 0.5f) * cs};
              if (v->v.contains(p)) area[ci][k] = v->v.area;
            }
          }
        }
    }

    // cells
    std::vector<Cell> cells;
    std::vector<std::vector<int>> col_cells(cols.size());
    for (int z = 0; z < W; ++z)
      for (int x = 0; x < W; ++x) {
        const size_t ci = size_t(z) * size_t(W) + size_t(x);
        for (size_t k = 0; k < cols[ci].size(); ++k) {
          if (area[ci][k] == kAreaNone) continue;
          Cell c;
          c.cx = x; c.cz = z; c.smax = cols[ci][k].smax; c.y = cols[ci][k].ytop; c.area = area[ci][k]; c.alive = true; c.used = false;
          c.ceil_v = k + 1 < cols[ci].size() ? cols[ci][k + 1].smin : std::numeric_limits<int>::max() / 2;
          col_cells[ci].push_back(int(cells.size()));
          cells.push_back(c);
        }
      }
    if (cells.empty()) return;
    auto connected = [&](const Cell& a, const Cell& b) {
      if (std::abs(a.smax - b.smax) > climb_vox) return false;
      return std::min(a.ceil_v, b.ceil_v) - std::max(a.smax, b.smax) >= h_vox;
    };
    // boundary cells: a missing neighbour in any of the four directions (the grid edge counts as missing)
    std::vector<char> boundary(cells.size(), 0);
    static const int DX[4] = {1, -1, 0, 0}, DZ[4] = {0, 0, 1, -1};
    for (size_t i = 0; i < cells.size(); ++i) {
      const Cell& c = cells[i];
      for (int d = 0; d < 4; ++d) {
        const int nx = c.cx + DX[d], nz = c.cz + DZ[d];
        bool found = false;
        if (nx >= 0 && nz >= 0 && nx < W && nz < W)
          for (int j : col_cells[size_t(nz) * size_t(W) + size_t(nx)]) if (connected(c, cells[size_t(j)])) { found = true; break; }
        if (!found) { boundary[i] = 1; break; }
      }
    }
    // erode: drop cells nearer than the agent radius to a wall
    const float thr = s.agent_radius / cs - 0.5f + 1e-3f;
    if (thr > 0) {
      const int rc = int(std::ceil(thr));
      const float slope_tan = std::tan(std::acos(cos_slope));
      std::vector<char> kill(cells.size(), 0);
      for (size_t i = 0; i < cells.size(); ++i) {
        const Cell& c = cells[i];
        for (int dz = -rc; dz <= rc && !kill[i]; ++dz)
          for (int dx = -rc; dx <= rc && !kill[i]; ++dx) {
            const int nx = c.cx + dx, nz = c.cz + dz;
            if (nx < 0 || nz < 0 || nx >= W || nz >= W) continue;
            const float d = std::sqrt(float(dx * dx + dz * dz));
            if (d >= thr) continue;
            for (int j : col_cells[size_t(nz) * size_t(W) + size_t(nx)]) {
              if (!boundary[size_t(j)]) continue;
              const Cell& b = cells[size_t(j)];
              if (std::fabs(b.y - c.y) <= s.max_climb + (d + 1.f) * cs * slope_tan + ch) { kill[i] = 1; break; }
            }
          }
      }
      for (size_t i = 0; i < cells.size(); ++i) if (kill[i]) cells[i].alive = false;
    }

    // rectangles
    const int x_lo = pad, x_hi = pad + T, z_lo = pad, z_hi = pad + T;
    auto find_cell = [&](int cx, int cz, float pred, uint8_t area_id) -> int {
      int best = -1;
      float bd = s.max_climb + 2 * ch;
      for (int j : col_cells[size_t(cz) * size_t(W) + size_t(cx)]) {
        const Cell& c = cells[size_t(j)];
        if (!c.alive || c.used || c.area != area_id) continue;
        const float d = std::fabs(c.y - pred);
        if (d <= bd) { bd = d; best = j; }
      }
      return best;
    };
    struct Rect { int x0, z0, w, d; std::vector<int> c; float h00 = 0, ax = 0, az = 0; uint8_t area = 1; };
    auto plane_of = [&](Rect& r) {
      r.h00 = cells[size_t(r.c[0])].y;
      r.ax = r.w > 1 ? (cells[size_t(r.c[size_t(r.w - 1)])].y - r.h00) / (float(r.w - 1) * cs) : 0.f;
      r.az = r.d > 1 ? (cells[size_t(r.c[size_t((r.d - 1) * r.w)])].y - r.h00) / (float(r.d - 1) * cs) : 0.f;
    };
    auto fits = [&](const Rect& r) {
      for (int zz = 0; zz < r.d; ++zz)
        for (int xx = 0; xx < r.w; ++xx) {
          const float pred = r.h00 + r.ax * float(xx) * cs + r.az * float(zz) * cs;
          if (std::fabs(cells[size_t(r.c[size_t(zz * r.w + xx)])].y - pred) > s.plane_tolerance) return false;
        }
      return true;
    };
    auto grow = [&](Rect& r, bool along_x) -> bool {
      Rect n = r;
      if (along_x) {
        if (r.x0 + r.w >= x_hi) return false;
        n.w = r.w + 1;
        n.c.assign(size_t(n.w) * size_t(n.d), -1);
        for (int zz = 0; zz < r.d; ++zz) for (int xx = 0; xx < r.w; ++xx) n.c[size_t(zz * n.w + xx)] = r.c[size_t(zz * r.w + xx)];
        for (int zz = 0; zz < n.d; ++zz) {
          const float pred = r.h00 + r.ax * float(r.w) * cs + r.az * float(zz) * cs;
          const int j = find_cell(r.x0 + r.w, r.z0 + zz, pred, r.area);
          if (j < 0) return false;
          n.c[size_t(zz * n.w + r.w)] = j;
        }
      } else {
        if (r.z0 + r.d >= z_hi) return false;
        n.d = r.d + 1;
        n.c = r.c;
        n.c.resize(size_t(n.w) * size_t(n.d), -1);
        for (int xx = 0; xx < n.w; ++xx) {
          const float pred = r.h00 + r.ax * float(xx) * cs + r.az * float(r.d) * cs;
          const int j = find_cell(r.x0 + xx, r.z0 + r.d, pred, r.area);
          if (j < 0) return false;
          n.c[size_t(r.d * n.w + xx)] = j;
        }
      }
      // two grown positions must not pick the same cell twice (cannot: different columns)
      plane_of(n);
      if (!fits(n)) return false;
      r = std::move(n);
      return true;
    };
    for (int cz = z_lo; cz < z_hi; ++cz)
      for (int cx = x_lo; cx < x_hi; ++cx) {
        const int gx_cell = tx * T + (cx - pad), gz_cell = tz * T + (cz - pad);
        if (gx_cell >= gw || gz_cell >= gh) continue;
        for (int j0 : col_cells[size_t(cz) * size_t(W) + size_t(cx)]) {
          Cell& c0 = cells[size_t(j0)];
          if (!c0.alive || c0.used) continue;
          Rect r;
          r.x0 = cx; r.z0 = cz; r.w = 1; r.d = 1; r.c = {j0}; r.area = c0.area;
          plane_of(r);
          // do not leave the baked area: the last tile's padding columns carry nothing we want
          const int max_w = std::min(x_hi - cx, gw - gx_cell), max_d = std::min(z_hi - cz, gh - gz_cell);
          while (r.w < max_w && grow(r, true)) {}
          while (r.d < max_d && grow(r, false)) {}
          for (int j : r.c) cells[size_t(j)].used = true;
          Poly p;
          p.x0 = gx_cell; p.z0 = gz_cell; p.x1 = gx_cell + r.w; p.z1 = gz_cell + r.d;
          p.gx = r.ax; p.gz = r.az; p.area = r.area;
          p.y0 = r.h00 - r.ax * 0.5f * cs - r.az * 0.5f * cs;
          if (t.polys.size() >= 0xFFFF) continue;
          const uint16_t pi = uint16_t(t.polys.size());
          t.polys.push_back(p);
          for (int zz = 0; zz < r.d; ++zz)
            for (int xx = 0; xx < r.w; ++xx) {
              const int lx = (cx - pad) + xx, lz = (cz - pad) + zz;
              t.grid[size_t(lz) * size_t(T) + size_t(lx)].push_back(pi);
            }
        }
      }
  }

  // ---------------- links ----------------
  void fill_grid(Tile& t) const {
    t.grid.assign(size_t(T) * T, {});
    for (size_t pi = 0; pi < t.polys.size(); ++pi) {
      const Poly& p = t.polys[pi];
      const int bx = (p.x0 / T) * T, bz = (p.z0 / T) * T;
      for (int z = p.z0; z < p.z1; ++z)
        for (int x = p.x0; x < p.x1; ++x)
          if (x - bx >= 0 && x - bx < T && z - bz >= 0 && z - bz < T) t.grid[size_t(z - bz) * size_t(T) + size_t(x - bx)].push_back(uint16_t(pi));
    }
  }

  void relink_tile(int ti) {
    Tile& t = tiles[size_t(ti)];
    t.links.clear();
    for (Poly& p : t.polys) { p.first_link = 0; p.n_links = 0; }
    if (!t.built) return;
    for (size_t pi = 0; pi < t.polys.size(); ++pi) {
      Poly& p = t.polys[pi];
      p.first_link = uint32_t(t.links.size());
      for (int side = 0; side < 4; ++side) {
        std::vector<PolyRef> seen;
        const bool along_z = side < 2;            // the edge runs along z for sides 0/1
        const int a0 = along_z ? p.z0 : p.x0, a1 = along_z ? p.z1 : p.x1;
        const int edge_cell = side == 0 ? p.x1 : side == 1 ? p.x0 - 1 : side == 2 ? p.z1 : p.z0 - 1;   // column / row just across the edge
        for (int a = a0; a < a1; ++a) {
          const int cx = along_z ? edge_cell : a, cz = along_z ? a : edge_cell;
          if (cx < 0 || cz < 0 || cx >= gw || cz >= gh) continue;
          const int nti = (cz / T) * tw + (cx / T);
          const Tile& nt = tiles[size_t(nti)];
          if (!nt.built) continue;
          const size_t gi = size_t(cz % T) * size_t(T) + size_t(cx % T);
          if (gi >= nt.grid.size()) continue;
          for (uint16_t qi : nt.grid[gi]) {
            const Poly& q = nt.polys[qi];
            const bool adj = side == 0 ? q.x0 == p.x1 : side == 1 ? q.x1 == p.x0 : side == 2 ? q.z0 == p.z1 : q.z1 == p.z0;
            if (!adj) continue;
            const PolyRef qr = make_ref(nti, qi);
            if (std::find(seen.begin(), seen.end(), qr) != seen.end()) continue;
            const int o0 = std::max(a0, along_z ? q.z0 : q.x0), o1 = std::min(a1, along_z ? q.z1 : q.x1);
            if (o1 <= o0) continue;
            seen.push_back(qr);
            const float lo = along_z ? wz(o0) : wx(o0), hi = along_z ? wz(o1) : wx(o1);
            const float e = side == 0 ? wx(p.x1) : side == 1 ? wx(p.x0) : side == 2 ? wz(p.z1) : wz(p.z0);
            const float pts[2] = {lo, hi};
            bool ok_h = true;
            for (float v : pts) {
              const float x = along_z ? e : v, z = along_z ? v : e;
              if (std::fabs(plane_y(p, x, z) - plane_y(q, x, z)) > s.max_climb + 1e-3f) ok_h = false;
            }
            if (!ok_h) continue;
            Link l; l.to = qr; l.lo = lo; l.hi = hi; l.side = uint8_t(side);
            t.links.push_back(l);
          }
        }
      }
      p.n_links = uint32_t(t.links.size()) - p.first_link;
    }
  }

  void relink_around(int tx, int tz) {
    for (int dz = -1; dz <= 1; ++dz)
      for (int dx = -1; dx <= 1; ++dx) {
        const int x = tx + dx, z = tz + dz;
        if (x < 0 || z < 0 || x >= tw || z >= th) continue;
        relink_tile(z * tw + x);
      }
  }

  // ---------------- off-mesh links ----------------
  void relink_offmesh() {
    off_index.clear();
    const Filter all;
    for (size_t i = 0; i < offs.size(); ++i) {
      OffRec& o = offs[i];
      o.pa = o.pb = 0;
      const float ext[3] = {o.l.radius, o.l.radius, o.l.radius};
      PolyRef ra = 0, rb = 0;
      if (nearest(o.l.a, ext, all, &ra, o.pta) && nearest(o.l.b, ext, all, &rb, o.ptb)) {
        o.pa = ra; o.pb = rb;
        off_index[ra].push_back(uint32_t(i) << 1);
        if (o.l.bidirectional) off_index[rb].push_back(uint32_t(i) << 1 | 1u);
      }
    }
  }

  // ---------------- queries ----------------
  bool nearest(const float p[3], const float ext[3], const Filter& f, PolyRef* ref, float out[3]) const {
    if (!ok) return false;
    const int tx0 = std::max(0, int(std::floor((p[0] - ext[0] - s.bmin[0]) / cs)) / T), tx1 = std::min(tw - 1, int(std::floor((p[0] + ext[0] - s.bmin[0]) / cs)) / T);
    const int tz0 = std::max(0, int(std::floor((p[2] - ext[2] - s.bmin[2]) / cs)) / T), tz1 = std::min(th - 1, int(std::floor((p[2] + ext[2] - s.bmin[2]) / cs)) / T);
    float best = std::numeric_limits<float>::max();
    bool found = false;
    for (int tz = tz0; tz <= tz1; ++tz)
      for (int tx = tx0; tx <= tx1; ++tx) {
        const Tile& t = tiles[size_t(tz) * size_t(tw) + size_t(tx)];
        if (!t.built) continue;
        for (size_t pi = 0; pi < t.polys.size(); ++pi) {
          const Poly& q = t.polys[pi];
          if (!f.allows(q.area)) continue;
          if (wx(q.x1) < p[0] - ext[0] || wx(q.x0) > p[0] + ext[0] || wz(q.z1) < p[2] - ext[2] || wz(q.z0) > p[2] + ext[2]) continue;
          float cx, cz;
          clamp_xz(q, p[0], p[2], &cx, &cz);
          const float y = plane_y(q, cx, cz);
          const float dy = std::fabs(y - p[1]);
          if (dy > ext[1]) continue;
          const float d = sqr(cx - p[0]) + sqr(cz - p[2]) + sqr(dy);
          if (d < best) { best = d; *ref = make_ref(int(tz) * tw + tx, pi); out[0] = cx; out[1] = y; out[2] = cz; found = true; }
        }
      }
    return found;
  }

  // The portal (3D endpoints, in Detour's left / right order for travelling across the link) of a poly -> neighbour transition.
  void portal(const Poly& a, const Link& l, float left[3], float right[3]) const {
    const bool along_z = l.side < 2;
    float e;
    switch (l.side) { case 0: e = wx(a.x1); break; case 1: e = wx(a.x0); break; case 2: e = wz(a.z1); break; default: e = wz(a.z0); break; }
    float plo[3], phi[3];
    if (along_z) { plo[0] = phi[0] = e; plo[2] = l.lo; phi[2] = l.hi; } else { plo[2] = phi[2] = e; plo[0] = l.lo; phi[0] = l.hi; }
    plo[1] = plane_y(a, plo[0], plo[2]);
    phi[1] = plane_y(a, phi[0], phi[2]);
    // forward x up: +x -> right = +z (hi); -x -> right = -z (lo); +z -> right = -x (lo); -z -> right = +x (hi)
    const bool right_is_hi = l.side == 1 || l.side == 2;
    copy3(right, right_is_hi ? phi : plo);
    copy3(left, right_is_hi ? plo : phi);
  }

  const Link* find_link(const Poly& a, const Tile& at, PolyRef to) const {
    for (uint32_t i = 0; i < a.n_links; ++i) if (at.links[a.first_link + i].to == to) return &at.links[a.first_link + i];
    return nullptr;
  }

  static float tri2(const float a[3], const float b[3], const float c[3]) {
    const float ax = b[0] - a[0], az = b[2] - a[2], bx = c[0] - a[0], bz = c[2] - a[2];
    return bx * az - ax * bz;
  }
  static bool veq(const float a[3], const float b[3]) { return sqr(a[0] - b[0]) + sqr(a[2] - b[2]) < sqr(1e-3f); }

  // Simple stupid funnel over portals (index 0 = start, last = end, left == right there).
  struct Portal { float l[3], r[3]; };
  void string_pull(const std::vector<Portal>& portals, std::vector<PathPoint>* out) const {
    const size_t n = portals.size();
    auto add = [&](const float p[3]) {
      if (!out->empty() && sqr(out->back().p[0] - p[0]) + sqr(out->back().p[1] - p[1]) + sqr(out->back().p[2] - p[2]) < sqr(1e-3f)) return;
      PathPoint pp; copy3(pp.p, p); out->push_back(pp);
    };
    if (n == 0) return;
    float apex[3], left[3], right[3];
    copy3(apex, portals[0].l); copy3(left, portals[0].l); copy3(right, portals[0].r);
    size_t apex_i = 0, left_i = 0, right_i = 0;
    add(apex);
    for (size_t i = 1; i < n; ++i) {
      const float* l = portals[i].l;
      const float* r = portals[i].r;
      if (tri2(apex, right, r) <= 0.f) {
        if (veq(apex, right) || tri2(apex, left, r) > 0.f) { copy3(right, r); right_i = i; }
        else {
          copy3(apex, left); apex_i = left_i; copy3(left, apex); copy3(right, apex); left_i = right_i = apex_i;
          add(apex);
          i = apex_i;
          continue;
        }
      }
      if (tri2(apex, left, l) >= 0.f) {
        if (veq(apex, left) || tri2(apex, right, l) < 0.f) { copy3(left, l); left_i = i; }
        else {
          copy3(apex, right); apex_i = right_i; copy3(left, apex); copy3(right, apex); left_i = right_i = apex_i;
          add(apex);
          i = apex_i;
          continue;
        }
      }
    }
    add(portals[n - 1].l);
    // drop corners that lie on the line between their neighbours (the funnel keeps apexes that merely touch a portal end)
    for (size_t i = 1; i + 1 < out->size();) {
      const float* a = (*out)[i - 1].p; const float* b = (*out)[i].p; const float* c = (*out)[i + 1].p;
      const float abx = b[0] - a[0], abz = b[2] - a[2], acx = c[0] - a[0], acz = c[2] - a[2];
      const float lac = std::sqrt(acx * acx + acz * acz);
      const float cross = abx * acz - abz * acx;
      const float dot = abx * acx + abz * acz;
      bool collinear = lac > 1e-4f && std::fabs(cross) / lac < 0.01f && dot > 0 && dot < lac * lac;
      if (collinear) {
        const float t = dot / (lac * lac);
        collinear = std::fabs(a[1] + (c[1] - a[1]) * t - b[1]) < 0.05f;
      }
      if (collinear) out->erase(out->begin() + long(i)); else ++i;
    }
  }

  // Corner points through a corridor of polygons joined by plain edges.
  void straight(const std::vector<PolyRef>& corridor, const float start[3], const float end[3], std::vector<PathPoint>* out) const {
    std::vector<Portal> portals;
    Portal first; copy3(first.l, start); copy3(first.r, start);
    portals.push_back(first);
    for (size_t i = 0; i + 1 < corridor.size(); ++i) {
      const Tile* at = nullptr;
      const Poly* a = poly_of(corridor[i], &at);
      if (!a) continue;
      const Link* l = find_link(*a, *at, corridor[i + 1]);
      if (!l) continue;
      Portal p;
      portal(*a, *l, p.l, p.r);
      portals.push_back(p);
    }
    Portal last; copy3(last.l, end); copy3(last.r, end);
    portals.push_back(last);
    string_pull(portals, out);
  }

  struct Node { PolyRef parent = 0; float pos[3] = {}; float g = 0, f = 0; int32_t via = -1; bool closed = false; };

  bool find_path(const float start[3], const float end[3], const Filter& f, Path* path, const float* extent) const {
    path->points.clear(); path->corridor.clear(); path->complete = false;
    if (!ok) return false;
    const float def[3] = {2.f, 4.f, 2.f};
    const float* ext = extent ? extent : def;
    PolyRef sref = 0, eref = 0;
    float sp[3], ep[3];
    if (!nearest(start, ext, f, &sref, sp)) return false;
    const bool end_found = nearest(end, ext, f, &eref, ep);
    float min_cost = 1.f;
    {
      float m = 1e9f;
      for (uint32_t a = 1; a < kMaxAreas; ++a) if (f.allows(uint8_t(a))) m = std::min(m, f.cost[a]);
      min_cost = m > 1e8f ? 1.f : std::max(0.01f, m);
    }
    std::unordered_map<PolyRef, Node> nodes;
    using QE = std::pair<float, PolyRef>;
    std::priority_queue<QE, std::vector<QE>, std::greater<QE>> open;
    Node sn; copy3(sn.pos, sp); sn.f = dist3(sp, end) * min_cost * 0.999f;
    nodes[sref] = sn;
    open.push({sn.f, sref});
    PolyRef best = sref;
    float best_h = sn.f;
    const float goal[3] = {end[0], end[1], end[2]};
    bool reached = false;
    while (!open.empty()) {
      const auto [fv, cur] = open.top();
      open.pop();
      Node& cn = nodes[cur];
      if (cn.closed) continue;
      cn.closed = true;
      if (end_found && cur == eref) { reached = true; best = cur; break; }
      const Tile* ct = nullptr;
      const Poly* cp = poly_of(cur, &ct);
      if (!cp) continue;
      const float curpos[3] = {cn.pos[0], cn.pos[1], cn.pos[2]};
      const float curg = cn.g;
      const PolyRef curparent = cn.parent;
      auto relax = [&](PolyRef to, const float npos[3], float cost, int32_t via) {
        auto it = nodes.find(to);
        const float g = curg + cost;
        if (it != nodes.end() && (it->second.closed || it->second.g <= g)) return;
        Node& nn = nodes[to];
        nn.parent = cur; copy3(nn.pos, npos); nn.g = g; nn.via = via;
        nn.f = g + dist3(npos, goal) * min_cost * 0.999f;
        open.push({nn.f, to});
      };
      for (uint32_t li = 0; li < cp->n_links; ++li) {
        const Link& l = ct->links[cp->first_link + li];
        if (l.to == curparent) continue;
        const Poly* np = poly_of(l.to);
        if (!np || !f.allows(np->area)) continue;
        float left[3], right[3];
        portal(*cp, l, left, right);
        const float mid[3] = {(left[0] + right[0]) * 0.5f, (left[1] + right[1]) * 0.5f, (left[2] + right[2]) * 0.5f};
        relax(l.to, mid, dist3(curpos, mid) * f.cost[cp->area & 31], -1);
      }
      auto oi = off_index.find(cur);
      if (oi != off_index.end())
        for (uint32_t code : oi->second) {
          const OffRec& o = offs[code >> 1];
          const bool rev = code & 1u;
          const PolyRef to = rev ? o.pa : o.pb;
          const Poly* np = poly_of(to);
          if (!np || !f.allows(np->area) || !f.allows(o.l.area)) continue;
          const float* enter = rev ? o.ptb : o.pta;
          const float* exit = rev ? o.pta : o.ptb;
          const float cost = dist3(curpos, enter) * f.cost[cp->area & 31] + dist3(enter, exit) * o.l.cost * f.cost[o.l.area & 31];
          relax(to, exit, cost, int32_t(code));
        }
      const float h = dist3(curpos, goal) * min_cost;
      if (h < best_h) { best_h = h; best = cur; }
    }
    // chain of polygons
    std::vector<PolyRef> seq;
    std::vector<int32_t> via;
    for (PolyRef r = best;;) {
      seq.push_back(r);
      const Node& n = nodes[r];
      via.push_back(n.via);
      if (r == sref) break;
      r = n.parent;
    }
    std::reverse(seq.begin(), seq.end());
    std::reverse(via.begin(), via.end());
    path->corridor = seq;
    path->complete = reached;
    float fin[3];
    if (reached) copy3(fin, ep);
    else {
      const Poly* lp = poly_of(best);
      float cx, cz;
      clamp_xz(*lp, end[0], end[2], &cx, &cz);
      fin[0] = cx; fin[1] = plane_y(*lp, cx, cz); fin[2] = cz;
    }
    // assemble: funnel each stretch of plain edges; off-mesh links become LinkStart / LinkEnd points
    float cur_start[3];
    copy3(cur_start, sp);
    size_t seg_begin = 0;
    for (size_t i = 1; i <= seq.size(); ++i) {
      const bool at_end = i == seq.size();
      if (!at_end && via[i] < 0) continue;
      std::vector<PolyRef> seg(seq.begin() + long(seg_begin), seq.begin() + long(i));
      float seg_end[3];
      const OffRec* off = nullptr;
      bool rev = false;
      if (at_end) copy3(seg_end, fin);
      else { off = &offs[size_t(via[i]) >> 1]; rev = via[i] & 1; copy3(seg_end, rev ? off->ptb : off->pta); }
      std::vector<PathPoint> pts;
      straight(seg, cur_start, seg_end, &pts);
      for (size_t k = path->points.empty() ? 0 : 1; k < pts.size(); ++k) {
        PathPoint pp = pts[k];
        path->points.push_back(pp);
      }
      if (!at_end) {
        path->points.back().flag = kPathLinkStart;
        path->points.back().link = off->id;
        PathPoint ex;
        copy3(ex.p, rev ? off->pta : off->ptb);
        ex.flag = kPathLinkEnd; ex.link = off->id;
        path->points.push_back(ex);
        copy3(cur_start, ex.p);
        seg_begin = i;
      }
    }
    // polygon and area of every point
    for (PathPoint& pp : path->points) {
      float bd = 1e30f;
      for (PolyRef r : seq) {
        const Poly* q = poly_of(r);
        float cx, cz;
        clamp_xz(*q, pp.p[0], pp.p[2], &cx, &cz);
        const float d = sqr(cx - pp.p[0]) + sqr(cz - pp.p[2]) + sqr(plane_y(*q, cx, cz) - pp.p[1]) * 0.25f;
        if (d < bd) { bd = d; pp.ref = r; pp.area = q->area; }
      }
    }
    return true;
  }

  RayResult raycast(const float start[3], const float end[3], const Filter& f) const {
    RayResult res;
    res.t = 0;
    copy3(res.point, start);
    const float ext[3] = {0.5f, 2.f, 0.5f};
    PolyRef cur = 0;
    float sp[3];
    if (!nearest(start, ext, f, &cur, sp)) { res.hit = true; return res; }
    const float dx = end[0] - start[0], dz = end[2] - start[2];
    float t_done = 0;
    for (int guard = 0; guard < 512; ++guard) {
      const Poly* p = poly_of(cur);
      const Tile* pt = nullptr;
      poly_of(cur, &pt);
      float tx = 2.f, tz = 2.f;
      if (dx > 1e-8f) tx = (wx(p->x1) - start[0]) / dx; else if (dx < -1e-8f) tx = (wx(p->x0) - start[0]) / dx;
      if (dz > 1e-8f) tz = (wz(p->z1) - start[2]) / dz; else if (dz < -1e-8f) tz = (wz(p->z0) - start[2]) / dz;
      const float te = std::min(tx, tz);
      if (te >= 1.f) {   // the end lies inside this polygon (or on its border)
        res.hit = false; res.t = 1.f;
        res.point[0] = end[0]; res.point[2] = end[2];
        float cx, cz;
        clamp_xz(*p, end[0], end[2], &cx, &cz);
        res.point[1] = plane_y(*p, cx, cz);
        return res;
      }
      const bool through_x = tx <= tz;
      const int side = through_x ? (dx > 0 ? 0 : 1) : (dz > 0 ? 2 : 3);
      const float ex = start[0] + dx * te, ez = start[2] + dz * te;
      const float along = through_x ? ez : ex;
      PolyRef next = 0;
      for (uint32_t li = 0; li < p->n_links; ++li) {
        const Link& l = pt->links[p->first_link + li];
        if (l.side != side) continue;
        if (along < l.lo - 1e-4f || along > l.hi + 1e-4f) continue;
        const Poly* np = poly_of(l.to);
        if (np && f.allows(np->area)) { next = l.to; break; }
      }
      t_done = std::max(t_done, te);
      if (next == 0) {
        res.hit = true; res.t = std::max(0.f, te);
        res.point[0] = ex; res.point[2] = ez;
        res.point[1] = plane_y(*p, std::min(std::max(ex, wx(p->x0)), wx(p->x1)), std::min(std::max(ez, wz(p->z0)), wz(p->z1)));
        static const float N[4][3] = {{-1, 0, 0}, {1, 0, 0}, {0, 0, -1}, {0, 0, 1}};
        copy3(res.normal, N[side]);
        return res;
      }
      cur = next;
    }
    res.hit = true; res.t = t_done;
    return res;
  }

  PolyRef move_along_surface(PolyRef from_ref, const float from[3], const float to[3], const Filter& f, float out[3]) const {
    const Poly* fp = poly_of(from_ref);
    if (!fp) { copy3(out, from); return 0; }
    const float radius = std::sqrt(sqr(to[0] - from[0]) + sqr(to[2] - from[2])) + cs + 0.01f;
    std::vector<PolyRef> stack{from_ref};
    std::unordered_set<PolyRef> seen{from_ref};
    PolyRef best = from_ref;
    float bd = 1e30f, bx = from[0], bz = from[2];
    while (!stack.empty()) {
      const PolyRef cur = stack.back();
      stack.pop_back();
      const Tile* ct = nullptr;
      const Poly* p = poly_of(cur, &ct);
      float cx, cz;
      clamp_xz(*p, to[0], to[2], &cx, &cz);
      const float d = sqr(cx - to[0]) + sqr(cz - to[2]);
      if (d < bd - 1e-9f) { bd = d; best = cur; bx = cx; bz = cz; }
      for (uint32_t li = 0; li < p->n_links; ++li) {
        const Link& l = ct->links[p->first_link + li];
        if (seen.count(l.to)) continue;
        const Poly* np = poly_of(l.to);
        if (!np || !f.allows(np->area)) continue;
        // only polygons within reach of the move
        float nx, nz;
        clamp_xz(*np, from[0], from[2], &nx, &nz);
        if (sqr(nx - from[0]) + sqr(nz - from[2]) > radius * radius) continue;
        seen.insert(l.to);
        stack.push_back(l.to);
      }
    }
    const Poly* bp = poly_of(best);
    out[0] = bx; out[2] = bz; out[1] = plane_y(*bp, bx, bz);
    return best;
  }

  bool distance_to_wall(PolyRef ref, const float p[3], float radius, float* dist, float normal[3]) const {
    if (!poly_of(ref)) return false;
    std::vector<PolyRef> stack{ref};
    std::unordered_set<PolyRef> seen{ref};
    float best = radius * radius;
    bool found = false;
    while (!stack.empty()) {
      const PolyRef cur = stack.back();
      stack.pop_back();
      const Tile* ct = nullptr;
      const Poly* q = poly_of(cur, &ct);
      for (int side = 0; side < 4; ++side) {
        const bool along_z = side < 2;
        const float e = side == 0 ? wx(q->x1) : side == 1 ? wx(q->x0) : side == 2 ? wz(q->z1) : wz(q->z0);
        const float lo = along_z ? wz(q->z0) : wx(q->x0), hi = along_z ? wz(q->z1) : wx(q->x1);
        std::vector<std::pair<float, float>> open_iv;
        for (uint32_t li = 0; li < q->n_links; ++li) {
          const Link& l = ct->links[q->first_link + li];
          if (l.side == side) open_iv.push_back({l.lo, l.hi});
        }
        std::sort(open_iv.begin(), open_iv.end());
        float pos = lo;
        auto consider = [&](float a, float b) {   // a wall piece [a, b] on the edge
          if (b - a < 1e-4f) return;
          const float px = along_z ? e : std::min(std::max(p[0], a), b), pz = along_z ? std::min(std::max(p[2], a), b) : e;
          const float d = sqr(px - p[0]) + sqr(pz - p[2]);
          if (d < best) {
            best = d; found = true;
            static const float N[4][3] = {{-1, 0, 0}, {1, 0, 0}, {0, 0, -1}, {0, 0, 1}};
            copy3(normal, N[side]);
          }
        };
        for (auto& iv : open_iv) { consider(pos, iv.first); pos = std::max(pos, iv.second); }
        consider(pos, hi);
      }
      for (uint32_t li = 0; li < q->n_links; ++li) {
        const Link& l = ct->links[q->first_link + li];
        if (seen.count(l.to)) continue;
        const Poly* np = poly_of(l.to);
        float nx, nz;
        clamp_xz(*np, p[0], p[2], &nx, &nz);
        if (sqr(nx - p[0]) + sqr(nz - p[2]) > radius * radius) continue;
        seen.insert(l.to);
        stack.push_back(l.to);
      }
    }
    if (found) *dist = std::sqrt(best);
    return found;
  }

  // ---------------- (re)building ----------------
  void tile_range(const float lo[3], const float hi[3], float margin, int* x0, int* z0, int* x1, int* z1) const {
    const float m = margin;
    *x0 = std::max(0, int(std::floor((lo[0] - m - s.bmin[0]) / cs / float(T))));
    *x1 = std::min(tw - 1, int(std::floor((hi[0] + m - s.bmin[0]) / cs / float(T))));
    *z0 = std::max(0, int(std::floor((lo[2] - m - s.bmin[2]) / cs / float(T))));
    *z1 = std::min(th - 1, int(std::floor((hi[2] + m - s.bmin[2]) / cs / float(T))));
  }
  void mark_range(const float lo[3], const float hi[3], bool reread) {
    if (!ok) return;
    int x0, z0, x1, z1;
    tile_range(lo, hi, float(pad) * cs, &x0, &z0, &x1, &z1);
    for (int z = z0; z <= z1; ++z)
      for (int x = x0; x <= x1; ++x) { Tile& t = tiles[size_t(z) * size_t(tw) + size_t(x)]; t.dirty = true; t.reread = t.reread || reread; }
  }
  void rebuild_tile(int tx, int tz) {
    Tile& t = tiles[size_t(tz) * size_t(tw) + size_t(tx)];
    if (t.reread || !t.cache) {
      if (src || t.cache == nullptr) raster_tile(tx, tz, t);
    }
    t.dirty = false; t.reread = false;
    if (!t.cache) return;
    build_polys(tx, tz, t);
    ++rebuilt;
  }
};

// ---- NavMesh -----------------------------------------------------------------------------------------------------------------------
NavMesh::NavMesh() : impl_(new Impl) {}
NavMesh::~NavMesh() = default;
NavMesh::NavMesh(NavMesh&&) noexcept = default;
NavMesh& NavMesh::operator=(NavMesh&&) noexcept = default;

bool NavMesh::build(const Settings& s, GeometrySource source, std::string* error) {
  Impl& m = *impl_;
  const auto keep_vols = m.vols;
  const auto keep_offs = m.offs;
  const uint32_t next = m.next_handle;
  const uint32_t rev = m.revision;
  m = Impl();
  m.vols = keep_vols; m.offs = keep_offs; m.next_handle = next; m.revision = rev + 1;
  if (!m.setup(s, error)) return false;
  m.src = std::move(source);
  for (int tz = 0; tz < m.th; ++tz)
    for (int tx = 0; tx < m.tw; ++tx) m.rebuild_tile(tx, tz);
  for (int ti = 0; ti < int(m.tiles.size()); ++ti) m.relink_tile(ti);
  m.relink_offmesh();
  size_t n = 0;
  for (const Tile& t : m.tiles) n += t.polys.size();
  if (n == 0) { m.ok = false; if (error) *error = "no walkable ground found"; return false; }
  return true;
}

bool NavMesh::valid() const { return impl_->ok; }
const Settings& NavMesh::settings() const { return impl_->s; }
uint32_t NavMesh::revision() const { return impl_->revision; }

Stats NavMesh::stats() const {
  Stats st;
  const Impl& m = *impl_;
  for (const Tile& t : m.tiles) {
    if (!t.built) continue;
    ++st.tiles;
    st.polygons += uint32_t(t.polys.size());
    st.links += uint32_t(t.links.size());
    st.bytes += t.polys.size() * sizeof(Poly) + t.links.size() * sizeof(Link);
  }
  st.rebuilt_tiles = m.rebuilt;
  return st;
}

uint32_t NavMesh::add_area_volume(const Volume& v) {
  Impl& m = *impl_;
  const uint32_t id = m.next_handle++;
  m.vols.push_back({id, v, false});
  float lo[3], hi[3];
  v.bounds(lo, hi);
  m.mark_range(lo, hi, false);
  return id;
}
bool NavMesh::remove_area_volume(uint32_t h) {
  Impl& m = *impl_;
  for (size_t i = 0; i < m.vols.size(); ++i)
    if (m.vols[i].id == h && !m.vols[i].dyn) {
      float lo[3], hi[3];
      m.vols[i].v.bounds(lo, hi);
      m.vols.erase(m.vols.begin() + long(i));
      m.mark_range(lo, hi, false);
      return true;
    }
  return false;
}
uint32_t NavMesh::add_obstacle(const Volume& v) {
  Impl& m = *impl_;
  const uint32_t id = m.next_handle++;
  m.vols.push_back({id, v, true});
  float lo[3], hi[3];
  v.bounds(lo, hi);
  m.mark_range(lo, hi, false);
  return id;
}
bool NavMesh::move_obstacle(uint32_t h, const Volume& v) {
  Impl& m = *impl_;
  for (VolRec& r : m.vols)
    if (r.id == h && r.dyn) {
      float lo[3], hi[3];
      r.v.bounds(lo, hi);
      m.mark_range(lo, hi, false);
      r.v = v;
      v.bounds(lo, hi);
      m.mark_range(lo, hi, false);
      return true;
    }
  return false;
}
bool NavMesh::remove_obstacle(uint32_t h) {
  Impl& m = *impl_;
  for (size_t i = 0; i < m.vols.size(); ++i)
    if (m.vols[i].id == h && m.vols[i].dyn) {
      float lo[3], hi[3];
      m.vols[i].v.bounds(lo, hi);
      m.vols.erase(m.vols.begin() + long(i));
      m.mark_range(lo, hi, false);
      return true;
    }
  return false;
}

uint32_t NavMesh::add_link(const OffMeshLink& l) {
  Impl& m = *impl_;
  OffRec r;
  r.id = m.next_handle++;
  r.l = l;
  m.offs.push_back(r);
  if (m.ok) { m.relink_offmesh(); ++m.revision; }
  return r.id;
}
bool NavMesh::remove_link(uint32_t h) {
  Impl& m = *impl_;
  for (size_t i = 0; i < m.offs.size(); ++i)
    if (m.offs[i].id == h) {
      m.offs.erase(m.offs.begin() + long(i));
      if (m.ok) { m.relink_offmesh(); ++m.revision; }
      return true;
    }
  return false;
}
const OffMeshLink* NavMesh::link(uint32_t h) const {
  for (const OffRec& r : impl_->offs) if (r.id == h) return &r.l;
  return nullptr;
}

void NavMesh::mark_dirty(const float lo[3], const float hi[3]) { impl_->mark_range(lo, hi, true); }
bool NavMesh::dirty() const {
  for (const Tile& t : impl_->tiles) if (t.dirty) return true;
  return false;
}

uint32_t NavMesh::update(uint32_t max_tiles) {
  Impl& m = *impl_;
  if (!m.ok) return 0;
  uint32_t n = 0;
  for (int tz = 0; tz < m.th && (max_tiles == 0 || n < max_tiles); ++tz)
    for (int tx = 0; tx < m.tw && (max_tiles == 0 || n < max_tiles); ++tx) {
      Tile& t = m.tiles[size_t(tz) * size_t(m.tw) + size_t(tx)];
      if (!t.dirty) continue;
      if (!t.cache && !m.src) { t.dirty = false; t.reread = false; continue; }   // nothing to rebuild from (a loaded mesh without a source)
      m.rebuild_tile(tx, tz);
      m.relink_around(tx, tz);
      ++n;
    }
  if (n) { m.relink_offmesh(); ++m.revision; }
  return n;
}

bool NavMesh::nearest_poly(const float p[3], const float extent[3], const Filter& f, PolyRef* ref, float out[3]) const { return impl_->nearest(p, extent, f, ref, out); }
bool NavMesh::find_path(const float a[3], const float b[3], const Filter& f, Path* path, const float* extent) const { return impl_->find_path(a, b, f, path, extent); }
RayResult NavMesh::raycast(const float a[3], const float b[3], const Filter& f) const { return impl_->raycast(a, b, f); }
bool NavMesh::height_on(PolyRef ref, float x, float z, float* y) const {
  const Poly* p = impl_->poly_of(ref);
  if (!p || !impl_->inside_xz(*p, x, z)) return false;
  *y = impl_->plane_y(*p, x, z);
  return true;
}
uint8_t NavMesh::area_of(PolyRef ref) const { const Poly* p = impl_->poly_of(ref); return p ? p->area : kAreaNone; }
bool NavMesh::valid_ref(PolyRef ref) const { return impl_->poly_of(ref) != nullptr; }
PolyRef NavMesh::move_along_surface(PolyRef r, const float from[3], const float to[3], const Filter& f, float out[3]) const { return impl_->move_along_surface(r, from, to, f, out); }
bool NavMesh::random_point(const float c[3], float radius, uint32_t* rng, const Filter& f, PolyRef* ref, float out[3]) const {
  const Impl& m = *impl_;
  if (!m.ok || !rng) return false;
  auto next = [&]() { uint32_t x = *rng ? *rng : 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; *rng = x; return float(x >> 8) * (1.f / 16777216.f); };
  struct Cand { PolyRef ref; float x0, x1, z0, z1, w; };
  std::vector<Cand> cands;
  float total = 0;
  const int tx0 = std::max(0, int(std::floor((c[0] - radius - m.s.bmin[0]) / m.cs)) / m.T), tx1 = std::min(m.tw - 1, int(std::floor((c[0] + radius - m.s.bmin[0]) / m.cs)) / m.T);
  const int tz0 = std::max(0, int(std::floor((c[2] - radius - m.s.bmin[2]) / m.cs)) / m.T), tz1 = std::min(m.th - 1, int(std::floor((c[2] + radius - m.s.bmin[2]) / m.cs)) / m.T);
  for (int tz = tz0; tz <= tz1; ++tz)
    for (int tx = tx0; tx <= tx1; ++tx) {
      const Tile& t = m.tiles[size_t(tz) * size_t(m.tw) + size_t(tx)];
      for (size_t pi = 0; pi < t.polys.size(); ++pi) {
        const Poly& p = t.polys[pi];
        if (!f.allows(p.area)) continue;
        const float x0 = std::max(m.wx(p.x0), c[0] - radius), x1 = std::min(m.wx(p.x1), c[0] + radius);
        const float z0 = std::max(m.wz(p.z0), c[2] - radius), z1 = std::min(m.wz(p.z1), c[2] + radius);
        if (x1 <= x0 || z1 <= z0) continue;
        const float w = (x1 - x0) * (z1 - z0);
        cands.push_back({Impl::make_ref(tz * m.tw + tx, pi), x0, x1, z0, z1, w});
        total += w;
      }
    }
  if (cands.empty()) return false;
  for (int attempt = 0; attempt < 8; ++attempt) {
    float pick = next() * total;
    const Cand* ch = &cands.back();
    for (const Cand& cd : cands) { if (pick < cd.w) { ch = &cd; break; } pick -= cd.w; }
    const float x = ch->x0 + next() * (ch->x1 - ch->x0), z = ch->z0 + next() * (ch->z1 - ch->z0);
    if (attempt < 7 && sqr(x - c[0]) + sqr(z - c[2]) > radius * radius) continue;
    const Poly* p = m.poly_of(ch->ref);
    *ref = ch->ref;
    out[0] = x; out[2] = z; out[1] = m.plane_y(*p, x, z);
    return true;
  }
  return false;
}

bool NavMesh::distance_to_wall(PolyRef r, const float p[3], float radius, float* d, float n[3]) const { return impl_->distance_to_wall(r, p, radius, d, n); }
void NavMesh::straighten(const std::vector<PolyRef>& c, const float a[3], const float b[3], std::vector<PathPoint>* out) const { out->clear(); impl_->straight(c, a, b, out); }
void NavMesh::set_source(GeometrySource s) { impl_->src = std::move(s); }

size_t NavMesh::polygon_count() const {
  size_t n = 0;
  for (const Tile& t : impl_->tiles) n += t.polys.size();
  return n;
}
uint32_t NavMesh::neighbour_count(PolyRef ref) const { const Poly* p = impl_->poly_of(ref); return p ? p->n_links : 0; }

void NavMesh::polygons(std::vector<PolyInfo>* out) const {
  out->clear();
  const Impl& m = *impl_;
  for (size_t ti = 0; ti < m.tiles.size(); ++ti)
    for (size_t pi = 0; pi < m.tiles[ti].polys.size(); ++pi) {
      const Poly& p = m.tiles[ti].polys[pi];
      PolyInfo info;
      const float xs[4] = {m.wx(p.x0), m.wx(p.x0), m.wx(p.x1), m.wx(p.x1)}, zs[4] = {m.wz(p.z0), m.wz(p.z1), m.wz(p.z1), m.wz(p.z0)};
      for (int k = 0; k < 4; ++k) { info.corner[k][0] = xs[k]; info.corner[k][1] = m.plane_y(p, xs[k], zs[k]); info.corner[k][2] = zs[k]; }
      info.area = p.area;
      info.ref = Impl::make_ref(int(ti), pi);
      out->push_back(info);
    }
}

// ---- persistence ---------------------------------------------------------------------------------------------------------------------
namespace {
struct Writer {
  std::vector<uint8_t>* b;
  template <class T> void put(T v) { const auto* p = reinterpret_cast<const uint8_t*>(&v); b->insert(b->end(), p, p + sizeof(T)); }
};
struct Reader {
  const uint8_t* p; size_t n, at = 0; bool bad = false;
  template <class T> T get() {
    T v{};
    if (at + sizeof(T) > n) { bad = true; return v; }
    std::memcpy(&v, p + at, sizeof(T));
    at += sizeof(T);
    return v;
  }
};
}  // namespace

bool NavMesh::save(std::vector<uint8_t>* bytes) const {
  const Impl& m = *impl_;
  if (!m.ok) return false;
  bytes->clear();
  Writer w{bytes};
  w.put<uint32_t>(kMagic); w.put<uint32_t>(kFileVersion);
  const Settings& s = m.s;
  for (float v : {s.agent_radius, s.agent_height, s.max_climb, s.max_slope_deg, s.cell_size, s.cell_height, s.plane_tolerance}) w.put<float>(v);
  w.put<int32_t>(s.tile_cells);
  for (int k = 0; k < 3; ++k) w.put<float>(s.bmin[k]);
  for (int k = 0; k < 3; ++k) w.put<float>(s.bmax[k]);
  uint32_t nt = 0;
  for (const Tile& t : m.tiles) if (t.built && !t.polys.empty()) ++nt;
  w.put<uint32_t>(nt);
  for (size_t ti = 0; ti < m.tiles.size(); ++ti) {
    const Tile& t = m.tiles[ti];
    if (!t.built || t.polys.empty()) continue;
    w.put<uint32_t>(uint32_t(ti));
    w.put<uint32_t>(uint32_t(t.polys.size()));
    for (const Poly& p : t.polys) {
      w.put<int32_t>(p.x0); w.put<int32_t>(p.z0); w.put<int32_t>(p.x1); w.put<int32_t>(p.z1);
      w.put<float>(p.y0); w.put<float>(p.gx); w.put<float>(p.gz);
      w.put<uint8_t>(p.area);
    }
  }
  return true;
}

bool NavMesh::load(const uint8_t* data, size_t size, std::string* error) {
  auto fail = [&](const char* m) { if (error) *error = m; return false; };
  Reader r{data, size};
  if (r.get<uint32_t>() != kMagic) return fail("not a navmesh file");
  if (r.get<uint32_t>() != kFileVersion) return fail("unsupported navmesh version");
  Settings s;
  s.agent_radius = r.get<float>(); s.agent_height = r.get<float>(); s.max_climb = r.get<float>(); s.max_slope_deg = r.get<float>();
  s.cell_size = r.get<float>(); s.cell_height = r.get<float>(); s.plane_tolerance = r.get<float>();
  s.tile_cells = r.get<int32_t>();
  for (int k = 0; k < 3; ++k) s.bmin[k] = r.get<float>();
  for (int k = 0; k < 3; ++k) s.bmax[k] = r.get<float>();
  if (r.bad) return fail("truncated navmesh file");
  Impl fresh;
  if (!fresh.setup(s, error)) return false;
  const uint32_t nt = r.get<uint32_t>();
  if (r.bad || nt > fresh.tiles.size()) return fail("corrupt navmesh file");
  for (uint32_t i = 0; i < nt; ++i) {
    const uint32_t ti = r.get<uint32_t>(), np = r.get<uint32_t>();
    if (r.bad || ti >= fresh.tiles.size() || np > 0xFFFF || np * 29ull > size - r.at) return fail("corrupt navmesh file");
    Tile& t = fresh.tiles[ti];
    const int tx = int(ti) % fresh.tw, tz = int(ti) / fresh.tw;
    t.built = true;
    t.polys.resize(np);
    for (Poly& p : t.polys) {
      p.x0 = r.get<int32_t>(); p.z0 = r.get<int32_t>(); p.x1 = r.get<int32_t>(); p.z1 = r.get<int32_t>();
      p.y0 = r.get<float>(); p.gx = r.get<float>(); p.gz = r.get<float>(); p.area = r.get<uint8_t>();
      if (r.bad || p.x1 <= p.x0 || p.z1 <= p.z0 || p.area == kAreaNone || p.area >= kMaxAreas) return fail("corrupt navmesh polygon");
      if (p.x0 < tx * fresh.T || p.x1 > (tx + 1) * fresh.T || p.z0 < tz * fresh.T || p.z1 > (tz + 1) * fresh.T) return fail("polygon outside its tile");
    }
    fresh.fill_grid(t);
  }
  if (r.bad) return fail("truncated navmesh file");
  for (Tile& t : fresh.tiles) t.built = true;   // empty tiles are still tiles
  for (int ti = 0; ti < int(fresh.tiles.size()); ++ti) fresh.relink_tile(ti);
  const auto keep_vols = impl_->vols;
  const auto keep_offs = impl_->offs;
  fresh.vols = keep_vols; fresh.offs = keep_offs; fresh.next_handle = impl_->next_handle;
  fresh.revision = impl_->revision + 1;
  fresh.relink_offmesh();
  *impl_ = std::move(fresh);
  return true;
}

}  // namespace ignis::nav
