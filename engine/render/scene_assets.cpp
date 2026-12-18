#include "render/scene_assets.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace ignis {

namespace {
float srgb_to_linear(uint8_t v) {
  float c = float(v) / 255.f;
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
uint8_t linear_to_srgb(float c) {
  c = std::min(std::max(c, 0.f), 1.f);
  float s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
  return uint8_t(s * 255.f + 0.5f);
}
}  // namespace

uint32_t update_morphs(World& world, SceneAssets& assets, uint32_t gpu_max_targets) {
  uint32_t rewritten = 0;
  world.each<MeshRenderer, MorphWeights>([&](Entity, MeshRenderer& mr, MorphWeights& mw) {
    if (mr.mesh >= assets.meshes.size()) return;
    MeshData& m = assets.meshes[mr.mesh];
    const size_t nt = m.morphs.size();
    if (nt == 0 || m.base.size() != m.vertices.size()) return;
    std::vector<float> w(nt, 0.f);
    for (size_t i = 0; i < nt && i < mw.count && i < kMaxMorphTargets; ++i) w[i] = std::isfinite(mw.w[i]) ? mw.w[i] : 0.f;
    const bool gpu = nt <= gpu_max_targets;
    if (m.morph_gpu != gpu) {  // switching paths: the other one's vertices are stale
      m.morph_gpu = gpu;
      m.morph_applied.clear();
    }
    if (m.morph_applied == w) return;
    const size_t nv = m.base.size();
    if (gpu) {
      if (m.morph_base_bounds.size() != m.submeshes.size() * 6) {
        m.morph_base_bounds.assign(m.submeshes.size() * 6, 0.f);
        for (size_t s = 0; s < m.submeshes.size(); ++s) {
          const SubMesh& sm = m.submeshes[s];
          float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
          for (uint32_t i = 0; i < sm.index_count; ++i) {
            const size_t vi = size_t(int64_t(sm.base_vertex) + int64_t(m.indices[sm.first_index + i]));
            if (vi >= nv) continue;
            for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], m.base[vi].pos[a]); hi[a] = std::max(hi[a], m.base[vi].pos[a]); }
          }
          for (int a = 0; a < 3; ++a) { m.morph_base_bounds[s * 6 + size_t(a)] = lo[a]; m.morph_base_bounds[s * 6 + 3 + size_t(a)] = hi[a]; }
        }
      }
      float grow[3] = {0, 0, 0};
      for (size_t t = 0; t < nt; ++t) {
        MorphTargetData& mt = m.morphs[t];
        if (mt.dmax[0] < 0) {
          for (float& c : mt.dmax) c = 0;
          if (mt.dpos.size() == nv * 3)
            for (size_t v = 0; v < nv; ++v)
              for (size_t a = 0; a < 3; ++a) mt.dmax[a] = std::max(mt.dmax[a], std::fabs(mt.dpos[v * 3 + a]));
        }
        for (int a = 0; a < 3; ++a) grow[a] += std::fabs(w[t]) * mt.dmax[a];
      }
      for (size_t s = 0; s < m.submeshes.size(); ++s)
        for (int a = 0; a < 3; ++a) {
          m.submeshes[s].bmin[a] = m.morph_base_bounds[s * 6 + size_t(a)] - grow[a];
          m.submeshes[s].bmax[a] = m.morph_base_bounds[s * 6 + 3 + size_t(a)] + grow[a];
        }
      m.morph_applied = std::move(w);
      ++m.revision;
      ++rewritten;
      return;
    }
    m.vertices = m.base;
    bool normals = false;
    for (size_t t = 0; t < nt; ++t) {
      if (w[t] == 0.f) continue;
      const MorphTargetData& mt = m.morphs[t];
      if (mt.dpos.size() == nv * 3)
        for (size_t v = 0; v < nv; ++v)
          for (size_t a = 0; a < 3; ++a) m.vertices[v].pos[a] += w[t] * mt.dpos[v * 3 + a];
      if (mt.dnorm.size() == nv * 3) {
        normals = true;
        for (size_t v = 0; v < nv; ++v)
          for (size_t a = 0; a < 3; ++a) m.vertices[v].normal[a] += w[t] * mt.dnorm[v * 3 + a];
      }
    }
    if (normals)
      for (Vertex& v : m.vertices) {
        const float l = std::sqrt(v.normal[0] * v.normal[0] + v.normal[1] * v.normal[1] + v.normal[2] * v.normal[2]);
        if (l > 1e-8f) for (float& c : v.normal) c /= l;
        else { v.normal[0] = 0; v.normal[1] = 1; v.normal[2] = 0; }
      }
    for (SubMesh& sm : m.submeshes) {  // object-space bounds follow the morphed positions
      for (int a = 0; a < 3; ++a) { sm.bmin[a] = 1e30f; sm.bmax[a] = -1e30f; }
      for (uint32_t i = 0; i < sm.index_count; ++i) {
        const size_t vi = size_t(int64_t(sm.base_vertex) + int64_t(m.indices[sm.first_index + i]));
        if (vi >= nv) continue;
        for (int a = 0; a < 3; ++a) { sm.bmin[a] = std::min(sm.bmin[a], m.vertices[vi].pos[a]); sm.bmax[a] = std::max(sm.bmax[a], m.vertices[vi].pos[a]); }
      }
    }
    m.morph_applied = std::move(w);
    ++m.revision;
    ++rewritten;
  });
  return rewritten;
}

const char* texture_format_name(TextureFormat f) {
  switch (f) {
    case TextureFormat::RGBA8: return "RGBA8";
    case TextureFormat::BC1: return "BC1";
    case TextureFormat::BC3: return "BC3";
    case TextureFormat::BC4: return "BC4";
    case TextureFormat::BC5: return "BC5";
    case TextureFormat::BC7: return "BC7";
  }
  return "?";
}

TextureData make_texture(const uint8_t* rgba, uint32_t width, uint32_t height, bool srgb) {
  TextureData t;
  t.width = width;
  t.height = height;
  t.srgb = srgb;
  if (width == 0 || height == 0) return t;
  t.mips.emplace_back(rgba, rgba + size_t(width) * height * 4);
  static float lut[256];
  static bool lut_ready = false;
  if (!lut_ready) { for (int i = 0; i < 256; ++i) lut[i] = srgb_to_linear(uint8_t(i)); lut_ready = true; }
  uint32_t w = width, h = height;
  while (w > 1 || h > 1) {
    const uint32_t nw = std::max(w / 2, 1u), nh = std::max(h / 2, 1u);
    const std::vector<uint8_t>& src = t.mips.back();
    std::vector<uint8_t> dst(size_t(nw) * nh * 4);
    for (uint32_t y = 0; y < nh; ++y)
      for (uint32_t x = 0; x < nw; ++x) {
        // 2x2 footprint (clamped for odd / 1-wide levels)
        const uint32_t x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1);
        const uint32_t y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
        const uint32_t px[4] = {y0 * w + x0, y0 * w + x1, y1 * w + x0, y1 * w + x1};
        for (int c = 0; c < 4; ++c) {
          float sum = 0;
          for (uint32_t p : px) {
            uint8_t v = src[size_t(p) * 4 + size_t(c)];
            sum += (srgb && c < 3) ? lut[v] : float(v) / 255.f;
          }
          sum *= 0.25f;
          dst[(size_t(y) * nw + x) * 4 + size_t(c)] = (srgb && c < 3) ? linear_to_srgb(sum) : uint8_t(sum * 255.f + 0.5f);
        }
      }
    t.mips.push_back(std::move(dst));
    w = nw;
    h = nh;
  }
  return t;
}

MeshData make_box_mesh(float hx, float hy, float hz, uint32_t material) {
  MeshData m;
  struct Face { float n[3], u[3], v[3]; };  // outward normal and the two in-plane axes (u x v = n, so CCW seen from outside)
  const Face faces[6] = {{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},  {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
                         {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},  {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
                         {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},   {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}}};
  const float h[3] = {hx, hy, hz};
  for (const Face& f : faces) {
    const uint32_t base = uint32_t(m.vertices.size());
    const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int c = 0; c < 4; ++c) {
      Vertex v{};
      for (int a = 0; a < 3; ++a) {
        v.pos[a] = (f.n[a] + f.u[a] * corners[c][0] + f.v[a] * corners[c][1]) * h[a];
        v.normal[a] = f.n[a];
      }
      v.uv[0] = corners[c][0] * 0.5f + 0.5f;
      v.uv[1] = 0.5f - corners[c][1] * 0.5f;
      m.vertices.push_back(v);
    }
    for (uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(base + i);
  }
  SubMesh s;
  s.index_count = uint32_t(m.indices.size());
  s.material = material;
  s.bmin[0] = -hx; s.bmin[1] = -hy; s.bmin[2] = -hz;
  s.bmax[0] = hx; s.bmax[1] = hy; s.bmax[2] = hz;
  m.submeshes.push_back(s);
  return m;
}

MeshData make_sphere_mesh(float radius, uint32_t segments, uint32_t material) {
  MeshData m;
  segments = std::max(segments, 3u);
  const uint32_t rings = std::max(segments / 2, 2u);
  const float pi = 3.14159265358979f;
  for (uint32_t r = 0; r <= rings; ++r) {
    const float v = float(r) / float(rings), phi = v * pi;
    for (uint32_t s = 0; s <= segments; ++s) {
      const float u = float(s) / float(segments), theta = u * 2 * pi;
      Vertex vt{};
      vt.normal[0] = std::sin(phi) * std::cos(theta);
      vt.normal[1] = std::cos(phi);
      vt.normal[2] = -std::sin(phi) * std::sin(theta);
      for (int a = 0; a < 3; ++a) vt.pos[a] = vt.normal[a] * radius;
      vt.uv[0] = u;
      vt.uv[1] = v;
      m.vertices.push_back(vt);
    }
  }
  const uint32_t stride = segments + 1;
  for (uint32_t r = 0; r < rings; ++r)
    for (uint32_t s = 0; s < segments; ++s) {
      const uint32_t a = r * stride + s, b = a + stride;
      // CCW seen from outside (u runs clockwise seen from +Y, v runs from the top pole down)
      if (r != 0) for (uint32_t i : {a, b, a + 1}) m.indices.push_back(i);
      if (r != rings - 1) for (uint32_t i : {a + 1, b, b + 1}) m.indices.push_back(i);
    }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  sm.material = material;
  for (int a = 0; a < 3; ++a) { sm.bmin[a] = -radius; sm.bmax[a] = radius; }
  m.submeshes.push_back(sm);
  return m;
}

MeshData make_prism_mesh(float radius, float half_height, uint32_t sides, uint32_t material) {
  MeshData m;
  sides = std::max(sides, 3u);
  const float tau = 6.28318530717959f;
  auto corner = [&](uint32_t i) { const float a = tau * float(i % sides) / float(sides); return std::array<float, 2>{radius * std::cos(a), -radius * std::sin(a)}; };
  auto push = [&](float x, float y, float z, float nx, float ny, float nz, float u, float v) {
    Vertex vt{};
    vt.pos[0] = x; vt.pos[1] = y; vt.pos[2] = z;
    vt.normal[0] = nx; vt.normal[1] = ny; vt.normal[2] = nz;
    vt.uv[0] = u; vt.uv[1] = v;
    m.vertices.push_back(vt);
  };
  for (uint32_t i = 0; i < sides; ++i) {  // side quads, CCW seen from outside
    const auto a = corner(i), b = corner(i + 1);
    const float mx = 0.5f * (a[0] + b[0]), mz = 0.5f * (a[1] + b[1]), l = std::sqrt(mx * mx + mz * mz);
    const float nx = mx / l, nz = mz / l;
    const uint32_t base = uint32_t(m.vertices.size());
    push(a[0], -half_height, a[1], nx, 0, nz, 0, 1);
    push(b[0], -half_height, b[1], nx, 0, nz, 1, 1);
    push(b[0], half_height, b[1], nx, 0, nz, 1, 0);
    push(a[0], half_height, a[1], nx, 0, nz, 0, 0);
    for (uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(base + k);
  }
  for (const float sg : {1.f, -1.f}) {  // caps
    const uint32_t base = uint32_t(m.vertices.size());
    for (uint32_t i = 0; i < sides; ++i) {
      const auto c = corner(i);
      push(c[0], sg * half_height, c[1], 0, sg, 0, 0.5f + c[0] / (2 * radius), 0.5f + c[1] / (2 * radius));
    }
    for (uint32_t i = 1; i + 1 < sides; ++i) {
      if (sg > 0) for (uint32_t k : {0u, i, i + 1}) m.indices.push_back(base + k);  // the corners run counter-clockwise seen from +Y
      else for (uint32_t k : {0u, i + 1, i}) m.indices.push_back(base + k);
    }
  }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  sm.material = material;
  sm.bmin[0] = sm.bmin[2] = -radius; sm.bmax[0] = sm.bmax[2] = radius;
  sm.bmin[1] = -half_height; sm.bmax[1] = half_height;
  m.submeshes.push_back(sm);
  return m;
}

MeshData make_capsule_mesh(float radius, float half_length, uint32_t segments, uint32_t material) {
  MeshData m;
  segments = std::max(segments, 3u);
  const uint32_t rings = std::max(segments / 4, 2u);  // rings per hemisphere
  const float pi = 3.14159265358979f;
  // rows: the top hemisphere (pole to equator), then the bottom one (equator to pole); the cylinder is the strip between the two equators
  const uint32_t rows = 2 * (rings + 1);
  for (uint32_t r = 0; r < rows; ++r) {
    const bool top = r <= rings;
    const uint32_t k = top ? r : r - (rings + 1);
    const float phi = (top ? 0.f : pi * 0.5f) + float(k) / float(rings) * pi * 0.5f;
    const float shift = top ? half_length : -half_length;
    const float v = (float(r) / float(rows - 1));
    for (uint32_t s = 0; s <= segments; ++s) {
      const float u = float(s) / float(segments), theta = u * 2 * pi;
      Vertex vt{};
      vt.normal[0] = std::sin(phi) * std::cos(theta);
      vt.normal[1] = std::cos(phi);
      vt.normal[2] = -std::sin(phi) * std::sin(theta);
      vt.pos[0] = vt.normal[0] * radius;
      vt.pos[1] = vt.normal[1] * radius + shift;
      vt.pos[2] = vt.normal[2] * radius;
      vt.uv[0] = u;
      vt.uv[1] = v;
      m.vertices.push_back(vt);
    }
  }
  const uint32_t stride = segments + 1;
  for (uint32_t r = 0; r + 1 < rows; ++r)
    for (uint32_t s = 0; s < segments; ++s) {
      const uint32_t a = r * stride + s, b = a + stride;
      if (r != 0) for (uint32_t i : {a, b, a + 1}) m.indices.push_back(i);
      if (r != rows - 2) for (uint32_t i : {a + 1, b, b + 1}) m.indices.push_back(i);
    }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  sm.material = material;
  sm.bmin[0] = sm.bmin[2] = -radius; sm.bmax[0] = sm.bmax[2] = radius;
  sm.bmin[1] = -radius - half_length; sm.bmax[1] = radius + half_length;
  m.submeshes.push_back(sm);
  return m;
}

MeshData make_plane_mesh(float width, float depth, float uv_repeat, uint32_t material) {
  MeshData m;
  const float hx = width * 0.5f, hz = depth * 0.5f;
  const float p[4][2] = {{-hx, hz}, {hx, hz}, {hx, -hz}, {-hx, -hz}};  // CCW seen from +Y
  const float uv[4][2] = {{0, uv_repeat}, {uv_repeat, uv_repeat}, {uv_repeat, 0}, {0, 0}};
  for (int i = 0; i < 4; ++i) {
    Vertex v{};
    v.pos[0] = p[i][0]; v.pos[2] = p[i][1];
    v.normal[1] = 1;
    v.uv[0] = uv[i][0]; v.uv[1] = uv[i][1];
    m.vertices.push_back(v);
  }
  m.indices = {0, 1, 2, 0, 2, 3};
  SubMesh s;
  s.index_count = 6;
  s.material = material;
  s.bmin[0] = -hx; s.bmin[2] = -hz; s.bmax[0] = hx; s.bmax[2] = hz;
  m.submeshes.push_back(s);
  return m;
}

TextureData make_checker_texture(uint32_t size, uint32_t cells, const uint8_t a[4], const uint8_t b[4]) {
  std::vector<uint8_t> px(size_t(size) * size * 4);
  const uint32_t cell = std::max(size / std::max(cells, 1u), 1u);
  for (uint32_t y = 0; y < size; ++y)
    for (uint32_t x = 0; x < size; ++x) {
      const uint8_t* c = ((x / cell + y / cell) & 1) ? b : a;
      for (int k = 0; k < 4; ++k) px[(size_t(y) * size + x) * 4 + size_t(k)] = c[k];
    }
  return make_texture(px.data(), size, size, true);
}

// ---- material graph parameters ----------------------------------------------------------------------------------------------------------
namespace {
const MaterialGraphAsset* graph_asset(const SceneAssets& a, uint32_t material) {
  if (material >= a.materials.size()) return nullptr;
  const int g = a.materials[material].graph;
  return g >= 0 && size_t(g) < a.material_graphs.size() ? &a.material_graphs[size_t(g)] : nullptr;
}
}  // namespace

const matgraph::Param* find_graph_param(const SceneAssets& a, uint32_t material, const std::string& name) {
  const MaterialGraphAsset* g = graph_asset(a, material);
  if (!g) return nullptr;
  for (const matgraph::Param& p : g->compiled.params)
    if (p.name == name) return &p;
  return nullptr;
}

std::vector<float> graph_param_block(const SceneAssets& a, uint32_t material) {
  const MaterialGraphAsset* g = graph_asset(a, material);
  if (!g) return {};
  const MaterialData& m = a.materials[material];
  std::vector<float> b(size_t(g->compiled.param_vec4s) * 4, 0.f);
  for (size_t i = 0; i < g->compiled.params.size(); ++i) {
    const matgraph::Param& p = g->compiled.params[i];
    const size_t o = size_t(p.slot) * 4;
    if (o + 4 > b.size()) continue;
    if (m.graph_params.size() >= o + 4) { std::memcpy(&b[o], &m.graph_params[o], 16); continue; }
    if (p.kind == matgraph::ParamKind::Texture) b[o] = float(i < g->textures.size() ? g->textures[i] : -1);
    else for (int k = 0; k < 4; ++k) b[o + size_t(k)] = p.value[size_t(k)];
  }
  return b;
}

bool set_graph_param(SceneAssets& a, uint32_t material, const std::string& name, const float v[4]) {
  const matgraph::Param* p = find_graph_param(a, material, name);
  if (!p || p->kind == matgraph::ParamKind::Texture || !v) return false;
  for (int k = 0; k < 4; ++k) if (!std::isfinite(v[k])) return false;
  std::vector<float> b = graph_param_block(a, material);
  std::memcpy(&b[size_t(p->slot) * 4], v, 16);
  a.materials[material].graph_params = std::move(b);
  return true;
}

bool get_graph_param(const SceneAssets& a, uint32_t material, const std::string& name, float out[4]) {
  const matgraph::Param* p = find_graph_param(a, material, name);
  if (!p || !out) return false;
  const std::vector<float> b = graph_param_block(a, material);
  std::memcpy(out, &b[size_t(p->slot) * 4], 16);
  return true;
}

bool set_graph_texture(SceneAssets& a, uint32_t material, const std::string& name, const std::string& path) {
  const matgraph::Param* p = find_graph_param(a, material, name);
  if (!p || p->kind != matgraph::ParamKind::Texture) return false;
  MaterialData& m = a.materials[material];
  if (path.empty()) m.graph_textures.erase(name);
  else m.graph_textures[name] = path;
  return true;
}

std::string GraphTextures::key(const std::string& path, bool srgb, std::string* full) const {
  namespace fs = std::filesystem;
  fs::path p(path);
  if (p.is_relative() && !base_.empty()) p = fs::path(base_) / p;
  *full = p.lexically_normal().generic_string();
  return *full + (srgb ? "|srgb" : "|linear");
}

int GraphTextures::load(SceneAssets& a, const std::string& path, bool srgb, std::string* error) {
  std::string full;
  const std::string k = key(path, srgb, &full);
  if (auto it = loaded_.find(k); it != loaded_.end()) return it->second;
  if (failed_.count(k)) { if (error) *error = "cannot read " + full; return -1; }
  std::vector<uint8_t> px;
  uint32_t w = 0, h = 0;
  if (!loader_ || !loader_(full, &px, &w, &h) || w == 0 || h == 0 || px.size() < size_t(w) * h * 4) {
    failed_[k] = true;
    if (error) *error = loader_ ? "cannot read " + full : "no image loader";
    return -1;
  }
  if (first_ == ~size_t(0) || first_ > a.textures.size()) first_ = a.textures.size();
  a.textures.push_back(make_texture(px.data(), w, h, srgb));
  const int idx = int(a.textures.size() - 1);
  loaded_[k] = idx;
  return idx;
}

size_t GraphTextures::resolve(SceneAssets& a, std::vector<std::string>* problems) {
  if (first_ != ~size_t(0) && first_ >= a.textures.size() && !loaded_.empty()) reset();   // somebody took them away
  const size_t before = loaded_.size();
  auto get = [&](const std::string& path, bool srgb) {
    std::string err;
    const bool known_bad = [&] { std::string f; return failed_.count(key(path, srgb, &f)) > 0; }();
    const int t = load(a, path, srgb, &err);
    if (t < 0 && !known_bad && problems) problems->push_back(err);
    return t;
  };
  for (MaterialGraphAsset& g : a.material_graphs) {
    g.textures.assign(g.compiled.params.size(), -1);
    for (size_t i = 0; i < g.compiled.params.size(); ++i) {
      const matgraph::Param& p = g.compiled.params[i];
      if (p.kind == matgraph::ParamKind::Texture && !p.texture.empty()) g.textures[i] = get(p.texture, p.srgb && !p.normal_map);
    }
  }
  for (uint32_t mi = 0; mi < a.materials.size(); ++mi) {
    MaterialData& m = a.materials[mi];
    const MaterialGraphAsset* g = graph_asset(a, mi);
    if (!g || (m.graph_textures.empty() && m.graph_params.empty())) continue;
    bool any = false;
    for (const matgraph::Param& p : g->compiled.params) any |= p.kind == matgraph::ParamKind::Texture;
    if (!any) continue;
    std::vector<float> b = graph_param_block(a, mi);
    for (size_t i = 0; i < g->compiled.params.size(); ++i) {
      const matgraph::Param& p = g->compiled.params[i];
      if (p.kind != matgraph::ParamKind::Texture) continue;
      auto it = m.graph_textures.find(p.name);
      const int t = it != m.graph_textures.end() ? get(it->second, p.srgb && !p.normal_map) : (i < g->textures.size() ? g->textures[i] : -1);
      b[size_t(p.slot) * 4] = float(t);
    }
    if (b != m.graph_params) m.graph_params = std::move(b);
  }
  return loaded_.size() - before;
}

void GraphTextures::detach(SceneAssets& a) {
  if (first_ != ~size_t(0) && first_ <= a.textures.size() && !loaded_.empty()) a.textures.resize(first_);
  reset();
}

}  // namespace ignis
