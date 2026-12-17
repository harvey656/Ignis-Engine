// Lightmap UV generation (asset/lightmap_uv.h): no overlaps, padding, even density, attributes split along, MeshData::uv1 and TEXCOORD_1 export.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>

#include "asset/gltf.h"
#include "asset/gltf_write.h"
#include "asset/import_settings.h"
#include "asset/lightmap_uv.h"
#include "asset/mesh_lod.h"
#include "asset/scene_assets_gltf.h"
#include "render/scene_assets.h"

using namespace ignis;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

gltf::Primitive from_mesh(const MeshData& m) {
  gltf::Primitive p;
  for (const Vertex& v : m.vertices) {
    p.positions.insert(p.positions.end(), {v.pos[0], v.pos[1], v.pos[2]});
    p.normals.insert(p.normals.end(), {v.normal[0], v.normal[1], v.normal[2]});
    p.uv0.insert(p.uv0.end(), {v.uv[0], v.uv[1]});
  }
  p.indices = m.indices;
  return p;
}

// Rasterises every triangle at `res` (texel centres inside the triangle) and labels texels with the chart (connected UV island) that covers
// them. Returns false when two charts claim one texel, or a chart comes within `gap` texels of another (Chebyshev distance).
bool check_layout(const gltf::Primitive& p, int res, int gap, int* islands_out) {
  const size_t T = p.indices.size() / 3, nv = p.vertex_count();
  // islands: triangles sharing a vertex
  std::vector<uint32_t> par(nv);
  for (size_t i = 0; i < nv; ++i) par[i] = uint32_t(i);
  auto find = [&](uint32_t x) { while (par[x] != x) { par[x] = par[par[x]]; x = par[x]; } return x; };
  for (size_t t = 0; t < T; ++t) {
    const uint32_t a = find(p.indices[t * 3]);
    for (int k = 1; k < 3; ++k) { const uint32_t b = find(p.indices[t * 3 + size_t(k)]); if (a != b) par[b] = a; }
  }
  std::vector<int> owner(size_t(res) * size_t(res), -1);
  std::vector<int> count(size_t(res) * size_t(res), 0);
  bool ok = true;
  std::vector<int> ids;
  for (size_t t = 0; t < T; ++t) {
    const int isl = int(find(p.indices[t * 3]));
    if (std::find(ids.begin(), ids.end(), isl) == ids.end()) ids.push_back(isl);
    float u[3], v[3];
    for (int k = 0; k < 3; ++k) {
      const uint32_t i = p.indices[t * 3 + size_t(k)];
      u[k] = p.uv1[i * 2] * float(res);
      v[k] = p.uv1[i * 2 + 1] * float(res);
      if (p.uv1[i * 2] < 0.f || p.uv1[i * 2] > 1.f || p.uv1[i * 2 + 1] < 0.f || p.uv1[i * 2 + 1] > 1.f) ok = false;
    }
    const float area = (u[1] - u[0]) * (v[2] - v[0]) - (u[2] - u[0]) * (v[1] - v[0]);
    if (std::fabs(area) < 1e-12f) continue;
    const int x0 = std::max(0, int(std::floor(std::min({u[0], u[1], u[2]})))), x1 = std::min(res - 1, int(std::ceil(std::max({u[0], u[1], u[2]}))));
    const int y0 = std::max(0, int(std::floor(std::min({v[0], v[1], v[2]})))), y1 = std::min(res - 1, int(std::ceil(std::max({v[0], v[1], v[2]}))));
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) {
        const float px = float(x) + 0.5f, py = float(y) + 0.5f;
        float w[3];
        for (int k = 0; k < 3; ++k) {
          const int a = (k + 1) % 3, b = (k + 2) % 3;
          w[k] = ((u[b] - u[a]) * (py - v[a]) - (v[b] - v[a]) * (px - u[a])) / area;
        }
        if (w[0] < 0 || w[1] < 0 || w[2] < 0) continue;
        int& o = owner[size_t(y) * size_t(res) + size_t(x)];
        if (o == isl) { ++count[size_t(y) * size_t(res) + size_t(x)]; continue; }
        if (o >= 0) ok = false;   // two islands on one texel
        o = isl;
      }
  }
  // the gap between islands
  for (int y = 0; y < res && ok; ++y)
    for (int x = 0; x < res && ok; ++x) {
      const int o = owner[size_t(y) * size_t(res) + size_t(x)];
      if (o < 0) continue;
      for (int dy = -gap; dy <= gap && ok; ++dy)
        for (int dx = -gap; dx <= gap && ok; ++dx) {
          const int xx = x + dx, yy = y + dy;
          if (xx < 0 || yy < 0 || xx >= res || yy >= res) continue;
          const int q = owner[size_t(yy) * size_t(res) + size_t(xx)];
          if (q >= 0 && q != o) ok = false;
        }
    }
  if (islands_out) *islands_out = int(ids.size());
  return ok;
}

// UV area per object area of every triangle: min / max over the mesh (1 = perfectly even density).
float density_spread(const gltf::Primitive& p) {
  float lo = 1e30f, hi = 0.f;
  for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
    const uint32_t a = p.indices[t], b = p.indices[t + 1], c = p.indices[t + 2];
    float e1[3], e2[3];
    for (int k = 0; k < 3; ++k) { e1[k] = p.positions[b * 3 + uint32_t(k)] - p.positions[a * 3 + uint32_t(k)]; e2[k] = p.positions[c * 3 + uint32_t(k)] - p.positions[a * 3 + uint32_t(k)]; }
    const float cx = e1[1] * e2[2] - e1[2] * e2[1], cy = e1[2] * e2[0] - e1[0] * e2[2], cz = e1[0] * e2[1] - e1[1] * e2[0];
    const float a3 = std::sqrt(cx * cx + cy * cy + cz * cz);
    const float a2 = std::fabs((p.uv1[b * 2] - p.uv1[a * 2]) * (p.uv1[c * 2 + 1] - p.uv1[a * 2 + 1]) - (p.uv1[c * 2] - p.uv1[a * 2]) * (p.uv1[b * 2 + 1] - p.uv1[a * 2 + 1]));
    if (a3 < 1e-9f) continue;
    lo = std::min(lo, a2 / a3);
    hi = std::max(hi, a2 / a3);
  }
  return hi > 0 ? lo / hi : 0.f;
}

}  // namespace

int main() {
  // ---- a box: six charts, every corner split three ways ----
  {
    gltf::Primitive p = from_mesh(make_box_mesh(1.f, 0.5f, 2.f, 0));
    const size_t nv0 = p.vertex_count(), tris = p.indices.size() / 3;
    LightmapUvStats st;
    CHECK(generate_lightmap_uvs(p, LightmapUvOptions{}, &st));
    int islands = 0;
    CHECK(check_layout(p, 256, 2, &islands));
    std::printf("box: %u charts, %zu -> %zu vertices, utilization %.2f, density spread %.3f\n", st.charts, nv0, p.vertex_count(), double(st.utilization),
                double(density_spread(p)));
    CHECK(st.charts == 6 && islands == 6);
    CHECK(p.indices.size() / 3 == tris);
    CHECK(p.uv0.size() == p.vertex_count() * 2 && p.normals.size() == p.vertex_count() * 3 && p.uv1.size() == p.vertex_count() * 2);
    CHECK(density_spread(p) > 0.999f);   // flat faces projected along their own axis: exact
    CHECK(st.utilization > 0.4f);
  }
  // ---- a smooth sphere (shared vertices across charts): splits, no overlaps, even-ish density ----
  {
    gltf::Primitive p = from_mesh(make_sphere_mesh(1.f, 32, 0));
    const size_t nv0 = p.vertex_count();
    LightmapUvStats st;
    CHECK(generate_lightmap_uvs(p, LightmapUvOptions{512, 2.f}, &st));
    int islands = 0;
    CHECK(check_layout(p, 512, 2, &islands));
    const float spread = density_spread(p);
    std::printf("sphere: %u charts (%d islands), %zu -> %zu vertices, utilization %.2f, density spread %.3f\n", st.charts, islands, nv0, p.vertex_count(),
                double(st.utilization), double(spread));
    CHECK(st.charts >= 6 && st.split_vertices > 0);
    CHECK(spread > 0.5f);   // >= 1/sqrt(3) up to the pole slivers
    // normals were copied along with the split: every vertex still has its unit normal
    bool unit = true;
    for (size_t v = 0; v < p.vertex_count(); ++v) {
      const float* n = &p.normals[v * 3];
      unit = unit && std::fabs(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] - 1.f) < 1e-3f;
    }
    CHECK(unit);
    // LODs after the split keep working (chart borders are seams)
    gltf::Asset a;
    a.meshes.resize(1);
    a.meshes[0].primitives.push_back(p);
    CHECK(generate_lods(a, LodOptions{}) >= 2);
    for (const auto& l : a.meshes[0].primitives[0].lods) for (uint32_t i : l.indices) CHECK(i < p.vertex_count());
    // MeshData carries uv1, and a written glTF has TEXCOORD_1 again
    SceneAssets sa;
    append_gltf(sa, a);
    CHECK(sa.meshes.size() == 1 && sa.meshes[0].uv1.size() == sa.meshes[0].vertices.size() * 2);
    const std::string out = (std::filesystem::temp_directory_path() / "ignis_lightmap_uv_test.gltf").string();
    std::string err;
    CHECK(gltf::write_mesh_gltf(out, sa.meshes[0], sa, "sphere", &err));
    const gltf::Asset back = gltf::load_file(out);
    CHECK(back.meshes.size() == 1 && back.meshes[0].primitives[0].uv1.size() == back.meshes[0].primitives[0].vertex_count() * 2);
    if (!back.meshes.empty() && !back.meshes[0].primitives[0].uv1.empty()) CHECK(back.meshes[0].primitives[0].uv1[2] == sa.meshes[0].uv1[2]);
    std::filesystem::remove(out);
  }
  // ---- many small charts: still no overlaps (the square grows) ----
  {
    gltf::Primitive p;
    for (int i = 0; i < 300; ++i) {   // separate random-ish quads facing all directions
      const float ox = float(i % 17) * 3.f, oy = float((i / 17) % 5) * 3.f, oz = float(i / 85) * 3.f, s = 0.2f + float(i % 7) * 0.3f;
      const uint32_t b = uint32_t(p.vertex_count());
      const int axis = i % 3;
      for (int c = 0; c < 4; ++c) {
        float q[3] = {ox, oy, oz};
        q[(axis + 1) % 3] += (c & 1) ? s : 0.f;
        q[(axis + 2) % 3] += (c & 2) ? s * 0.5f : 0.f;
        p.positions.insert(p.positions.end(), {q[0], q[1], q[2]});
      }
      p.indices.insert(p.indices.end(), {b, b + 1, b + 2, b + 1, b + 3, b + 2});
    }
    LightmapUvStats st;
    CHECK(generate_lightmap_uvs(p, LightmapUvOptions{1024, 2.f}, &st));
    CHECK(st.charts == 300);
    CHECK(check_layout(p, 1024, 2, nullptr));
    std::printf("300 quads: utilization %.2f\n", double(st.utilization));
  }
  // ---- refusals and the import setting ----
  {
    gltf::Primitive empty;
    CHECK(!generate_lightmap_uvs(empty));
    gltf::Primitive flat;
    flat.positions = {0, 0, 0, 1, 0, 0, 2, 0, 0};
    flat.indices = {0, 1, 2};
    CHECK(!generate_lightmap_uvs(flat) && flat.uv1.empty());
    ImportSettings s;
    s.lightmap_uvs = true;
    s.lightmap_resolution = 512;
    ImportSettings r;
    CHECK(import_settings_from_json(import_settings_to_json(s), &r) && r == s);
    std::string err;
    CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"lightmap_resolution":8})", &r, &err));
    gltf::Asset a;
    a.meshes.resize(1);
    a.meshes[0].primitives.push_back(from_mesh(make_box_mesh(1.f, 1.f, 1.f, 0)));
    s.lods = 2;
    apply_import_settings(a, s);
    CHECK(!a.meshes[0].primitives[0].uv1.empty());
  }
  std::printf("%s\n", failures ? "lightmap_uv FAILED" : "lightmap_uv ok");
  return failures ? 1 : 0;
}
