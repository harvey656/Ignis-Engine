#include "terrain/terrain.h"

#include <algorithm>
#include <cmath>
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

void generate_splat(const Terrain& t, TerrainData* data) {
  const Heightfield& hf = data->hf;
  data->splat.assign(size_t(hf.width()) * hf.height() * 4, 0);
  for (uint32_t j = 0; j < hf.height(); ++j)
    for (uint32_t i = 0; i < hf.width(); ++i) {
      float n[3];
      hf.vertex_normal(i, j, n);
      const float slope = std::acos(std::clamp(n[1], -1.f, 1.f)) * (180.f / 3.14159265f);
      const float h = hf.at(i, j);
      const float wr = smoothstep(t.rock_start, t.rock_full, slope);
      const float ws = 1.f - smoothstep(t.sand_height, t.sand_height + std::max(t.sand_blend, 0.001f), h);
      const float wn = smoothstep(t.snow_height - std::max(t.snow_blend, 0.001f), t.snow_height, h);
      float w[4] = {1.f, 0.f, 0.f, 0.f};
      auto mix_to = [&](int layer, float a) { for (int c = 0; c < 4; ++c) w[c] = w[c] * (1.f - a) + (c == layer ? a : 0.f); };
      mix_to(2, ws);
      mix_to(3, wn);
      mix_to(1, wr);
      uint8_t* out = &data->splat[(size_t(j) * hf.width() + i) * 4];
      int sum = 0, best = 0;
      for (int c = 0; c < 4; ++c) { out[c] = uint8_t(std::lround(w[c] * 255.f)); sum += out[c]; if (w[c] > w[best]) best = c; }
      out[best] = uint8_t(std::clamp(int(out[best]) + (255 - sum), 0, 255));  // sum exactly 255
    }
  ++data->splat_revision;
}

bool build_terrain_data(const Terrain& t, TerrainData* out, std::string* err) {
  *out = TerrainData{};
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

TextureData bake_albedo(const Terrain& t, const TerrainData& data, uint32_t size) {
  size = std::clamp(size, 4u, 8192u);
  const Heightfield& hf = data.hf;
  std::vector<uint8_t> px(size_t(size) * size * 4);
  const float ex = hf.extent_x(), ez = hf.extent_z();
  for (uint32_t ty = 0; ty < size; ++ty)
    for (uint32_t tx = 0; tx < size; ++tx) {
      const float x = (float(tx) + 0.5f) / float(size) * ex, z = (float(ty) + 0.5f) / float(size) * ez;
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
      uint8_t* o = &px[(size_t(ty) * size + tx) * 4];
      for (int c = 0; c < 3; ++c) o[c] = uint8_t(std::lround(std::clamp(rgb[c], 0.f, 1.f) * 255.f));
      o[3] = 255;
    }
  return make_texture(px.data(), size, size, true);
}

}  // namespace ignis::terrain
