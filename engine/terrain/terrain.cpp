#include "terrain/terrain.h"

#include "terrain/height_tiles.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace ignis::terrain {

namespace {
float smoothstep(float a, float b, float x) {
  if (b <= a) return x >= b ? 1.f : 0.f;
  const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
  return t * t * (3.f - 2.f * t);
}
}  // namespace

void TerrainData::splat_at(float x, float z, float w[kTerrainLayers]) const {
  w[0] = 1.f; w[1] = w[2] = w[3] = 0.f;
  if (hf.paged()) {   // no dense splat map: the rules, evaluated on the surface
    float n[3];
    hf.normal_at(x, z, n);
    rule_weights(rules, std::acos(std::clamp(n[1], -1.f, 1.f)) * (180.f / 3.14159265f), hf.height_at(x, z), w);
    return;
  }
  if (!hf.valid() || splat.size() != size_t(hf.width()) * hf.height() * 4) return;
  const float gx = std::clamp(x / hf.cell(), 0.f, float(hf.width() - 1)), gz = std::clamp(z / hf.cell(), 0.f, float(hf.height() - 1));
  const uint32_t i = std::min(uint32_t(gx), hf.width() - 2), j = std::min(uint32_t(gz), hf.height() - 2);
  const float fx = gx - float(i), fz = gz - float(j);
  float sum = 0.f;
  for (uint32_t c = 0; c < kTerrainLayers; ++c) {
    auto px = [&](uint32_t a, uint32_t b) { return float(splat[(size_t(b) * hf.width() + a) * 4 + c]); };
    const float top = px(i, j) + fx * (px(i + 1, j) - px(i, j)), bot = px(i, j + 1) + fx * (px(i + 1, j + 1) - px(i, j + 1));
    w[c] = (top + fz * (bot - top)) / 255.f;
    sum += w[c];
  }
  if (sum > 1e-6f) for (uint32_t c = 0; c < kTerrainLayers; ++c) w[c] /= sum;
  else { w[0] = 1.f; w[1] = w[2] = w[3] = 0.f; }
}

void rule_weights(const Terrain& t, float slope, float h, float w[kTerrainLayers]) {
  const float wr = smoothstep(t.rock_start, t.rock_full, slope);
  const float ws = 1.f - smoothstep(t.sand_height, t.sand_height + std::max(t.sand_blend, 0.001f), h);
  const float wn = smoothstep(t.snow_height - std::max(t.snow_blend, 0.001f), t.snow_height, h);
  w[0] = 1.f; w[1] = w[2] = w[3] = 0.f;
  auto mix_to = [&](int layer, float a) { for (int c = 0; c < 4; ++c) w[c] = w[c] * (1.f - a) + (c == layer ? a : 0.f); };
  mix_to(2, ws);
  mix_to(3, wn);
  mix_to(1, wr);
}

void generate_splat(const Terrain& t, TerrainData* data, const DirtyRect* region) {
  const Heightfield& hf = data->hf;
  const size_t want = size_t(hf.width()) * hf.height() * 4;
  if (!region || data->splat.size() != want) { data->splat.assign(want, 0); region = nullptr; }
  const uint32_t j0 = region ? region->j0 : 0, j1 = region ? std::min(region->j1, hf.height() - 1) : hf.height() - 1;
  const uint32_t i0 = region ? region->i0 : 0, i1 = region ? std::min(region->i1, hf.width() - 1) : hf.width() - 1;
  for (uint32_t j = j0; j <= j1; ++j)
    for (uint32_t i = i0; i <= i1; ++i) {
      float n[3];
      hf.vertex_normal(i, j, n);
      const float slope = std::acos(std::clamp(n[1], -1.f, 1.f)) * (180.f / 3.14159265f);
      const float h = hf.at(i, j);
      float w[4];
      rule_weights(t, slope, h, w);
      uint8_t* out = &data->splat[(size_t(j) * hf.width() + i) * 4];
      int sum = 0, best = 0;
      for (int c = 0; c < 4; ++c) { out[c] = uint8_t(std::lround(w[c] * 255.f)); sum += out[c]; if (w[c] > w[best]) best = c; }
      out[best] = uint8_t(std::clamp(int(out[best]) + (255 - sum), 0, 255));  // sum exactly 255
      if (data->splat2.size() == want) std::memset(&data->splat2[(size_t(j) * hf.width() + i) * 4], 0, 4);   // the rules use layers 0..3 only
    }
  if (!region && data->splat2.size() != want) data->splat2.clear();
  ++data->splat_revision;
}

bool build_terrain_data(const Terrain& t, TerrainData* out, std::string* err) {
  *out = TerrainData{};
  if (t.height_tiles[0]) {   // paged: the grid, its size and cell come from the tile file; nothing dense is built
    std::shared_ptr<HeightPager> pager = HeightPager::open(t.height_tiles, err);
    if (!pager) return false;
    out->hf.attach_pager(pager);
    out->rules = t;
    ++out->splat_revision;
    return true;
  }
  if (t.samples_x < 2 || t.samples_z < 2 || t.samples_x > 8193 || t.samples_z > 8193) { if (err) *err = "samples_x / samples_z must be 2..8193"; return false; }
  if (!(t.cell > 0.f)) { if (err) *err = "cell must be > 0"; return false; }
  if (t.heightmap[0]) {
    std::ifstream f(t.heightmap, std::ios::binary);
    if (!f) { if (err) *err = std::string("cannot open heightmap ") + t.heightmap; return false; }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    out->hf = from_r16_bytes(bytes.data(), bytes.size(), t.samples_x, t.samples_z, t.cell, t.height_scale, t.height_base);
    if (!out->hf.valid()) {
      if (err) *err = std::string("heightmap ") + t.heightmap + " has " + std::to_string(bytes.size()) + " bytes, expected " + std::to_string(size_t(t.samples_x) * t.samples_z * 2);
      return false;
    }
  } else {
    NoiseParams np;
    np.seed = t.seed; np.frequency = t.frequency; np.octaves = t.octaves; np.lacunarity = t.lacunarity; np.gain = t.gain;
    np.amplitude = t.amplitude; np.offset = t.offset; np.ridged = t.ridged != 0;
    out->hf = make_noise_heightfield(t.samples_x, t.samples_z, t.cell, np);
  }
  generate_splat(t, out);
  if (t.splatmap[0]) {
    std::string e;
    if (!load_splat_file(t.splatmap, out, &e)) std::fprintf(stderr, "terrain: %s (using the generated splat map)\n", e.c_str());
  }
  return true;
}

bool load_splat_file(const std::string& path, TerrainData* data, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (err) *err = "cannot open splat map " + path; return false; }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  const size_t want = size_t(data->hf.width()) * data->hf.height() * 4;
  if (bytes.size() != want) { if (err) *err = "splat map " + path + " has " + std::to_string(bytes.size()) + " bytes, expected " + std::to_string(want); return false; }
  // layers 4..7 (TerrainLayers) live in a second file next to it, `<path>.layers2`, when any was painted
  std::vector<uint8_t> more;
  if (std::ifstream f2{path + ".layers2", std::ios::binary}) {
    more.assign((std::istreambuf_iterator<char>(f2)), std::istreambuf_iterator<char>());
    if (more.size() != want) more.clear();
  }
  for (size_t p = 0; p < bytes.size(); p += 4) {
    int w[8], sum = 0;
    for (int c = 0; c < 8; ++c) { w[c] = c < 4 ? bytes[p + size_t(c)] : (more.empty() ? 0 : more[p + size_t(c - 4)]); sum += w[c]; }
    if (sum == 255) continue;
    if (sum == 0) { bytes[p] = 255; continue; }
    int best = 0, total = 0;
    for (int c = 0; c < 8; ++c) { w[c] = int(std::lround(float(w[c]) * 255.f / float(sum))); total += w[c]; if (w[c] > w[best]) best = c; }
    w[best] = std::clamp(w[best] + (255 - total), 0, 255);
    for (int c = 0; c < 4; ++c) bytes[p + size_t(c)] = uint8_t(w[c]);
    if (!more.empty()) for (int c = 0; c < 4; ++c) more[p + size_t(c)] = uint8_t(w[4 + c]);
  }
  data->splat = std::move(bytes);
  data->splat2 = std::move(more);
  ++data->splat_revision;
  return true;
}

namespace {
bool write_file_atomic(const std::string& path, const uint8_t* bytes, size_t size, std::string* err) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) { if (err) *err = "cannot write " + tmp; return false; }
    f.write(reinterpret_cast<const char*>(bytes), std::streamsize(size));
    if (!f) { if (err) *err = "write failed: " + tmp; return false; }
  }
  std::remove(path.c_str());  // (rename does not replace an existing file on Windows)
  if (std::rename(tmp.c_str(), path.c_str()) != 0) { if (err) *err = "cannot move " + tmp + " to " + path; return false; }
  return true;
}
}  // namespace

bool save_terrain_files(const TerrainData& data, const std::string& heightmap_path, const std::string& splatmap_path, float* lo, float* hi, std::string* err) {
  if (!data.hf.valid()) { if (err) *err = "no terrain data"; return false; }
  if (!heightmap_path.empty()) {
    float a = 0.f, b = 0.f;
    const std::vector<uint8_t> raw = to_r16_bytes(data.hf, &a, &b);
    if (!write_file_atomic(heightmap_path, raw.data(), raw.size(), err)) return false;
    if (lo) *lo = a;
    if (hi) *hi = b;
  }
  if (!splatmap_path.empty() && !write_file_atomic(splatmap_path, data.splat.data(), data.splat.size(), err)) return false;
  if (!splatmap_path.empty() && data.splat2.size() == data.splat.size() && !write_file_atomic(splatmap_path + ".layers2", data.splat2.data(), data.splat2.size(), err)) return false;
  return true;
}

// ---- chunks -----------------------------------------------------------------------------------------------------------------
ChunkGrid make_chunk_grid(const Heightfield& hf, uint32_t chunk_cells) {
  ChunkGrid g;
  if (!hf.valid()) return g;
  g.chunk_cells = std::max(chunk_cells, 1u);
  g.chunks_x = (hf.width() - 1 + g.chunk_cells - 1) / g.chunk_cells;
  g.chunks_z = (hf.height() - 1 + g.chunk_cells - 1) / g.chunk_cells;
  return g;
}

void chunk_cells_of(const Heightfield& hf, const ChunkGrid& g, uint32_t cx, uint32_t cz, uint32_t* nx, uint32_t* nz) {
  *nx = std::min(g.chunk_cells, hf.width() - 1 - cx * g.chunk_cells);
  *nz = std::min(g.chunk_cells, hf.height() - 1 - cz * g.chunk_cells);
}

uint32_t chunk_max_lod(uint32_t nx, uint32_t nz, uint32_t max_lod) {
  uint32_t l = 0;
  while (l < max_lod && l < 15 && ((nx | nz) & ((2u << l) - 1u)) == 0 && (nx >> (l + 1)) >= 1 && (nz >> (l + 1)) >= 1) ++l;
  return l;
}

namespace {
// Height of the coarse (step-sample) surface above fine sample offset (di, dj) of a chunk whose origin sample is (i0, j0).
float coarse_height(const Heightfield& hf, uint32_t i0, uint32_t j0, uint32_t nx, uint32_t nz, uint32_t step, uint32_t di, uint32_t dj) {
  uint32_t a = di / step, b = dj / step;
  a = std::min(a, nx / step - 1);
  b = std::min(b, nz / step - 1);
  const float fx = float(di - a * step) / float(step), fz = float(dj - b * step) / float(step);
  const float h00 = hf.at(i0 + a * step, j0 + b * step), h10 = hf.at(i0 + (a + 1) * step, j0 + b * step);
  const float h01 = hf.at(i0 + a * step, j0 + (b + 1) * step), h11 = hf.at(i0 + (a + 1) * step, j0 + (b + 1) * step);
  if (fz >= fx) return h00 + fx * (h11 - h01) + fz * (h01 - h00);
  return h00 + fx * (h10 - h00) + fz * (h11 - h10);
}
}  // namespace

ChunkInfo analyze_chunk(const Heightfield& hf, const ChunkGrid& g, uint32_t cx, uint32_t cz, uint32_t max_lod) {
  ChunkInfo info;
  uint32_t nx, nz;
  chunk_cells_of(hf, g, cx, cz, &nx, &nz);
  const uint32_t i0 = cx * g.chunk_cells, j0 = cz * g.chunk_cells;
  float lo, hi;
  hf.range(i0, j0, i0 + nx, j0 + nz, &lo, &hi);
  info.bmin[0] = float(i0) * hf.cell(); info.bmin[1] = lo; info.bmin[2] = float(j0) * hf.cell();
  info.bmax[0] = float(i0 + nx) * hf.cell(); info.bmax[1] = hi; info.bmax[2] = float(j0 + nz) * hf.cell();
  const uint32_t top = std::min(chunk_max_lod(nx, nz, max_lod), 15u);
  info.lods = std::min(top, 15u) + 1;
  info.error[0] = 0.f;
  for (uint32_t l = 1; l <= top; ++l) {
    const uint32_t step = 1u << l;
    float err = 0.f;
    for (uint32_t dj = 0; dj <= nz; ++dj)
      for (uint32_t di = 0; di <= nx; ++di) err = std::max(err, std::fabs(hf.at(i0 + di, j0 + dj) - coarse_height(hf, i0, j0, nx, nz, step, di, dj)));
    info.error[l] = std::max(err, info.error[l - 1]);
  }
  return info;
}

MeshData make_chunk_mesh(const Heightfield& hf, const ChunkGrid& g, uint32_t cx, uint32_t cz, uint32_t lod, float skirt, uint32_t material) {
  MeshData m;
  uint32_t nx, nz;
  chunk_cells_of(hf, g, cx, cz, &nx, &nz);
  lod = std::min(lod, chunk_max_lod(nx, nz, lod));
  const uint32_t step = 1u << lod, cols = nx / step + 1, rows = nz / step + 1;
  const uint32_t i0 = cx * g.chunk_cells, j0 = cz * g.chunk_cells;
  const float cell = hf.cell(), ex = hf.extent_x(), ez = hf.extent_z();
  m.vertices.reserve(size_t(cols) * rows + 2 * (cols + rows));
  auto add_vertex = [&](uint32_t a, uint32_t b, float drop) {
    const uint32_t si = i0 + a * step, sj = j0 + b * step;
    Vertex v{};
    v.pos[0] = float(a * step) * cell;
    v.pos[1] = hf.at(si, sj) - drop;
    v.pos[2] = float(b * step) * cell;
    hf.vertex_normal(si, sj, v.normal);
    v.uv[0] = float(si) * cell / ex;
    v.uv[1] = float(sj) * cell / ez;
    m.vertices.push_back(v);
    return uint32_t(m.vertices.size() - 1);
  };
  for (uint32_t b = 0; b < rows; ++b)
    for (uint32_t a = 0; a < cols; ++a) add_vertex(a, b, 0.f);
  m.indices.reserve(size_t(cols - 1) * (rows - 1) * 6 + 6 * 2 * (cols + rows));
  for (uint32_t b = 0; b + 1 < rows; ++b)
    for (uint32_t a = 0; a + 1 < cols; ++a) {
      const uint32_t v00 = b * cols + a, v10 = v00 + 1, v01 = v00 + cols, v11 = v01 + 1;
      m.indices.insert(m.indices.end(), {v00, v01, v11, v00, v11, v10});
    }
  // Skirts, walked so that the outside is on the left of the walking direction (see the winding in the quad below).
  auto skirt_edge = [&](const std::vector<std::pair<uint32_t, uint32_t>>& pts) {
    std::vector<uint32_t> top, bottom;
    for (auto [a, b] : pts) { top.push_back(b * cols + a); bottom.push_back(add_vertex(a, b, skirt)); }
    for (size_t k = 0; k + 1 < top.size(); ++k) m.indices.insert(m.indices.end(), {top[k], bottom[k], bottom[k + 1], top[k], bottom[k + 1], top[k + 1]});
  };
  std::vector<std::pair<uint32_t, uint32_t>> e;
  for (uint32_t b = 0; b < rows; ++b) e.push_back({0, b});  // x = 0, walking +z
  skirt_edge(e);
  e.clear();
  for (uint32_t a = 0; a < cols; ++a) e.push_back({a, rows - 1});  // z = max, walking +x
  skirt_edge(e);
  e.clear();
  for (uint32_t b = rows; b-- > 0;) e.push_back({cols - 1, b});  // x = max, walking -z
  skirt_edge(e);
  e.clear();
  for (uint32_t a = cols; a-- > 0;) e.push_back({a, 0});  // z = 0, walking -x
  skirt_edge(e);

  SubMesh sm;
  sm.first_index = 0;
  sm.index_count = uint32_t(m.indices.size());
  sm.base_vertex = 0;
  sm.material = material;
  for (int c = 0; c < 3; ++c) { sm.bmin[c] = 1e30f; sm.bmax[c] = -1e30f; }
  for (const Vertex& v : m.vertices)
    for (int c = 0; c < 3; ++c) { sm.bmin[c] = std::min(sm.bmin[c], v.pos[c]); sm.bmax[c] = std::max(sm.bmax[c], v.pos[c]); }
  m.submeshes.push_back(sm);
  return m;
}

uint32_t select_lod(const ChunkInfo& info, float distance, float k, float tau, uint32_t current) {
  const float d = std::max(distance, 0.01f);
  auto px = [&](uint32_t l) { return info.error[l] * k / d; };
  if (current >= info.lods) {  // nothing yet: the coarsest level within tolerance
    uint32_t best = 0;
    for (uint32_t l = 1; l < info.lods; ++l) if (px(l) <= tau) best = l;
    return best;
  }
  if (px(current) > tau * 1.1f) {  // too coarse: the coarsest level that fits
    uint32_t best = 0;
    for (uint32_t l = 1; l < current; ++l) if (px(l) <= tau) best = l;
    return best;
  }
  uint32_t best = current;  // maybe coarser
  for (uint32_t l = current + 1; l < info.lods; ++l) if (px(l) <= tau * 0.8f) best = l;
  return best;
}

namespace {
void bake_texel(const Terrain& t, const TerrainData& data, uint32_t size, uint32_t tx, uint32_t ty, uint8_t* o) {
  const Heightfield& hf = data.hf;
  const float x = (float(tx) + 0.5f) / float(size) * hf.extent_x(), z = (float(ty) + 0.5f) / float(size) * hf.extent_z();
  float w[kTerrainLayers];
  data.splat_at(x, z, w);
  float rgb[3] = {0, 0, 0};
  for (uint32_t l = 0; l < kTerrainLayers; ++l) {
    if (w[l] <= 0.f) continue;
    const float s = std::max(t.layer_scale[l], 0.01f);
    const float n = 0.65f * gradient_noise(x / s, z / s, 101u + l) + 0.35f * gradient_noise(x * 3.f / s, z * 3.f / s, 211u + l);
    const float f = 1.f + t.layer_detail[l] * n;
    for (int c = 0; c < 3; ++c) rgb[c] += w[l] * t.layer_color[l * 3 + c] * f;
  }
  for (int c = 0; c < 3; ++c) o[c] = uint8_t(std::lround(std::clamp(rgb[c], 0.f, 1.f) * 255.f));
  o[3] = 255;
}
}  // namespace

TextureData bake_albedo(const Terrain& t, const TerrainData& data, uint32_t size) {
  size = std::clamp(size, 4u, 8192u);
  std::vector<uint8_t> px(size_t(size) * size * 4);
  for (uint32_t ty = 0; ty < size; ++ty)
    for (uint32_t tx = 0; tx < size; ++tx) bake_texel(t, data, size, tx, ty, &px[(size_t(ty) * size + tx) * 4]);
  return make_texture(px.data(), size, size, true);
}

void bake_albedo_region(const Terrain& t, const TerrainData& data, TextureData* tex, uint32_t i0, uint32_t j0, uint32_t i1, uint32_t j1) {
  if (!tex || tex->mips.empty() || tex->width != tex->height || !data.hf.valid()) return;
  const uint32_t size = tex->width;
  // sample (i, j) <-> texel i / (samples - 1) * size; a one-texel margin covers the bilinear splat lookup
  const float sx = float(size) / float(data.hf.width() - 1), sz = float(size) / float(data.hf.height() - 1);
  const uint32_t tx0 = uint32_t(std::max(0.f, std::floor(float(i0) * sx) - 2.f)), ty0 = uint32_t(std::max(0.f, std::floor(float(j0) * sz) - 2.f));
  const uint32_t tx1 = std::min(size - 1, uint32_t(std::ceil(float(i1) * sx)) + 2), ty1 = std::min(size - 1, uint32_t(std::ceil(float(j1) * sz)) + 2);
  std::vector<uint8_t>& base = tex->mips[0];
  for (uint32_t ty = ty0; ty <= ty1; ++ty)
    for (uint32_t tx = tx0; tx <= tx1; ++tx) bake_texel(t, data, size, tx, ty, &base[(size_t(ty) * size + tx) * 4]);
  const uint32_t rev = tex->revision + 1;
  TextureData fresh = make_texture(base.data(), size, size, tex->srgb);
  fresh.revision = rev;
  *tex = std::move(fresh);
}

}  // namespace ignis::terrain

namespace ignis::terrain {
namespace {
uint32_t hash2(uint32_t x, uint32_t y, uint32_t seed) {
  uint32_t h = x * 374761393u + y * 668265263u + seed * 2246822519u;
  h = (h ^ (h >> 13)) * 1274126177u;
  return h ^ (h >> 16);
}
// Value noise that repeats every `period` lattice cells; (x, y) in lattice units.
float tile_noise(float x, float y, uint32_t period, uint32_t seed) {
  const float fx = std::floor(x), fy = std::floor(y);
  const float tx = x - fx, ty = y - fy;
  const uint32_t x0 = uint32_t(int(fx)) % period, y0 = uint32_t(int(fy)) % period, x1 = (x0 + 1) % period, y1 = (y0 + 1) % period;
  auto v = [&](uint32_t a, uint32_t b) { return float(hash2(a, b, seed) & 0xffffu) / 65535.f; };
  const float sx = tx * tx * (3.f - 2.f * tx), sy = ty * ty * (3.f - 2.f * ty);
  const float a = v(x0, y0) + (v(x1, y0) - v(x0, y0)) * sx, b = v(x0, y1) + (v(x1, y1) - v(x0, y1)) * sx;
  return a + (b - a) * sy;
}
float tile_fbm(float u, float v, uint32_t base_period, int octaves, uint32_t seed) {  // u, v in [0, 1)
  float sum = 0.f, amp = 0.5f, norm = 0.f;
  uint32_t p = base_period;
  for (int o = 0; o < octaves; ++o, p *= 2, amp *= 0.5f) {
    sum += amp * tile_noise(u * float(p), v * float(p), p, seed + uint32_t(o) * 17u);
    norm += amp;
  }
  return sum / norm;
}
}  // namespace

TextureData make_detail_texture(uint32_t size) {
  size = std::clamp(size, 16u, 1024u);
  std::vector<uint8_t> px(size_t(size) * size * 4);
  for (uint32_t j = 0; j < size; ++j)
    for (uint32_t i = 0; i < size; ++i) {
      const float u = float(i) / float(size), v = float(j) / float(size);
      float ch[4];
      ch[0] = 0.5f + (tile_fbm(u, v, 4, 4, 1) - 0.5f) * 1.5f;                                   // ground: soft blotches over fine grain
      ch[1] = 0.65f - std::fabs(tile_fbm(u, v, 6, 3, 2) * 2.f - 1.f) * 0.9f + (tile_fbm(u, v, 32, 1, 3) - 0.5f) * 0.25f;  // rock: crack lines
      ch[2] = 0.5f + 0.22f * std::sin((u * 24.f + tile_fbm(u, v, 4, 2, 4) * 2.f) * 6.2831853f) + (tile_fbm(u, v, 64, 1, 5) - 0.5f) * 0.35f;  // sand: ripples + grain
      ch[3] = 0.5f + (tile_fbm(u, v, 3, 3, 6) - 0.5f) * 0.6f;                                   // snow: very soft
      for (int c = 0; c < 4; ++c) px[(size_t(j) * size + i) * 4 + size_t(c)] = uint8_t(std::lround(std::clamp(ch[c], 0.f, 1.f) * 255.f));
    }
  return make_texture(px.data(), size, size, false);
}

TextureData make_splat_texture(const TerrainData& data) {
  if (data.paged()) {   // one texel per 1/512 of the terrain, from the rules (the coarse grid until tiles arrive)
    constexpr uint32_t n = 512;
    std::vector<uint8_t> px(size_t(n) * n * 4);
    for (uint32_t ty = 0; ty < n; ++ty)
      for (uint32_t tx = 0; tx < n; ++tx) {
        float w[kTerrainLayers];
        data.splat_at((float(tx) + 0.5f) / float(n) * data.hf.extent_x(), (float(ty) + 0.5f) / float(n) * data.hf.extent_z(), w);
        uint8_t* o = &px[(size_t(ty) * n + tx) * 4];
        int sum = 0, best = 0;
        for (int c = 0; c < 4; ++c) { o[c] = uint8_t(std::lround(w[c] * 255.f)); sum += o[c]; if (w[c] > w[best]) best = c; }
        o[best] = uint8_t(std::clamp(int(o[best]) + (255 - sum), 0, 255));
      }
    return make_texture(px.data(), n, n, false);
  }
  return make_texture(data.splat.data(), data.hf.width(), data.hf.height(), false);
}

TextureData make_splat_texture2(const TerrainData& data) {
  const size_t want = size_t(data.hf.width()) * data.hf.height() * 4;
  if (data.paged() || data.splat2.size() != want || want == 0) {
    const uint8_t zero[4] = {0, 0, 0, 0};
    return make_texture(zero, 1, 1, false);
  }
  return make_texture(data.splat2.data(), data.hf.width(), data.hf.height(), false);
}

void TerrainData::weights8(size_t key, uint8_t out[kMaxTerrainLayers]) const {
  for (uint32_t c = 0; c < 4; ++c) out[c] = key * 4 + 3 < splat.size() ? splat[key * 4 + c] : 0;
  for (uint32_t c = 0; c < 4; ++c) out[4 + c] = key * 4 + 3 < splat2.size() ? splat2[key * 4 + c] : 0;
}

void TerrainData::set_weights8(size_t key, const uint8_t in[kMaxTerrainLayers]) {
  if (key * 4 + 3 >= splat.size()) return;
  for (uint32_t c = 0; c < 4; ++c) splat[key * 4 + c] = in[c];
  if (splat2.size() != splat.size()) {
    if (!(in[4] | in[5] | in[6] | in[7])) return;
    splat2.assign(splat.size(), 0);
  }
  for (uint32_t c = 0; c < 4; ++c) splat2[key * 4 + c] = in[4 + c];
}

namespace {
float layer_pattern(uint32_t pattern, float u, float v) {   // the patterns of make_detail_texture, 0..1 (mean about 0.5)
  switch (pattern & 3u) {
    case 0: return 0.5f + (tile_fbm(u, v, 4, 4, 1) - 0.5f) * 1.5f;
    case 1: return 0.65f - std::fabs(tile_fbm(u, v, 6, 3, 2) * 2.f - 1.f) * 0.9f + (tile_fbm(u, v, 32, 1, 3) - 0.5f) * 0.25f;
    case 2: return 0.5f + 0.22f * std::sin((u * 24.f + tile_fbm(u, v, 4, 2, 4) * 2.f) * 6.2831853f) + (tile_fbm(u, v, 64, 1, 5) - 0.5f) * 0.35f;
    default: return 0.5f + (tile_fbm(u, v, 3, 3, 6) - 0.5f) * 0.6f;
  }
}
}  // namespace

TextureData make_layer_albedo(const float srgb_color[3], uint32_t pattern, uint32_t size) {
  size = std::clamp(size, 16u, 1024u);
  std::vector<uint8_t> px(size_t(size) * size * 4);
  const float amount = (pattern & 3u) == 3u ? 0.15f : 0.45f;   // snow stays bright
  for (uint32_t j = 0; j < size; ++j)
    for (uint32_t i = 0; i < size; ++i) {
      const float p = std::clamp(layer_pattern(pattern, float(i) / float(size), float(j) / float(size)), 0.f, 1.f);
      const float k = 1.f + amount * (p - 0.5f) * 2.f;
      uint8_t* o = &px[(size_t(j) * size + i) * 4];
      for (int c = 0; c < 3; ++c) o[c] = uint8_t(std::lround(std::clamp(srgb_color[c] * k, 0.f, 1.f) * 255.f));
      o[3] = 255;
    }
  return make_texture(px.data(), size, size, true);
}

TextureData make_layer_normal(uint32_t pattern, uint32_t size) {
  size = std::clamp(size, 16u, 1024u);
  std::vector<float> h(size_t(size) * size);
  for (uint32_t j = 0; j < size; ++j)
    for (uint32_t i = 0; i < size; ++i) h[size_t(j) * size + i] = layer_pattern(pattern, float(i) / float(size), float(j) / float(size));
  std::vector<uint8_t> px(h.size() * 4);
  const float bump = (pattern & 3u) == 1u ? 6.f : 3.f;   // rock: deeper relief
  for (uint32_t j = 0; j < size; ++j)
    for (uint32_t i = 0; i < size; ++i) {
      auto at = [&](uint32_t x, uint32_t y) { return h[size_t(y % size) * size + (x % size)]; };
      const float dx = (at(i + 1, j) - at(i + size - 1, j)) * bump, dy = (at(i, j + 1) - at(i, j + size - 1)) * bump;
      float n[3] = {-dx, -dy, 1.f};
      const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + 1.f);
      uint8_t* o = &px[(size_t(j) * size + i) * 4];
      for (int c = 0; c < 3; ++c) o[c] = uint8_t(std::lround((n[c] / l * 0.5f + 0.5f) * 255.f));
      o[3] = 255;
    }
  return make_texture(px.data(), size, size, false);
}
}  // namespace ignis::terrain
