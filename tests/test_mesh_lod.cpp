// Mesh levels of detail (asset/mesh_lod.h, render/scene_assets.h LodRange, render/scene_view.h view_lod).
#include <cmath>
#include <array>
#include <chrono>
#include <string>
#include <cstdio>
#include <map>
#include <set>

#include "asset/import_settings.h"
#include "asset/mesh_lod.h"
#include "asset/scene_assets_gltf.h"
#include "scene/transform.h"
#include "render/scene_assets.h"
#include "render/scene_view.h"

using namespace ignis;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

struct Vec3 { float x, y, z; };
Mat4 at_pos(float x, float y, float z, float sc = 1.f) {
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  t.scale[0] = t.scale[1] = t.scale[2] = sc;
  return compose(t);
}

// UV sphere with a seam (duplicated column at u=1) and poles as rings of separate vertices: the usual exporter layout.
gltf::Primitive uv_sphere(int seg, int rings) {
  gltf::Primitive p;
  for (int r = 0; r <= rings; ++r)
    for (int s = 0; s <= seg; ++s) {
      const float th = float(r) / float(rings) * 3.14159265f, ph = float(s % seg) / float(seg) * 6.2831853f;
      const float x = std::sin(th) * std::cos(ph), y = std::cos(th), z = std::sin(th) * std::sin(ph);
      p.positions.insert(p.positions.end(), {x, y, z});
      p.normals.insert(p.normals.end(), {x, y, z});
      p.uv0.insert(p.uv0.end(), {float(s) / float(seg), float(r) / float(rings)});
    }
  // poles: every vertex of the first/last ring sits at the same position; write them bit-exact
  for (int s = 0; s <= seg; ++s) {
    float* a = &p.positions[size_t(s) * 3];
    a[0] = 0.f; a[1] = 1.f; a[2] = 0.f;
    float* b = &p.positions[(size_t(rings) * size_t(seg + 1) + size_t(s)) * 3];
    b[0] = 0.f; b[1] = -1.f; b[2] = 0.f;
  }
  for (int r = 0; r < rings; ++r)
    for (int s = 0; s < seg; ++s) {
      const uint32_t a = uint32_t(r * (seg + 1) + s), b = a + 1, c = a + uint32_t(seg + 1), d = c + 1;
      if (r > 0) p.indices.insert(p.indices.end(), {a, b, c});   // outward winding: CCW seen from outside
      if (r < rings - 1) p.indices.insert(p.indices.end(), {b, d, c});
    }
  return p;
}

Vec3 pos(const gltf::Primitive& p, uint32_t i) { return {p.positions[i * 3], p.positions[i * 3 + 1], p.positions[i * 3 + 2]}; }
Vec3 sub3(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross3(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Every triangle of a convex closed mesh around the origin must face outwards.
bool all_outward(const gltf::Primitive& p, const std::vector<uint32_t>& idx) {
  for (size_t t = 0; t + 2 < idx.size(); t += 3) {
    const Vec3 a = pos(p, idx[t]), b = pos(p, idx[t + 1]), c = pos(p, idx[t + 2]);
    const Vec3 n = cross3(sub3(b, a), sub3(c, a));
    const Vec3 m = {(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3};
    if (dot3(n, m) <= 0) return false;
  }
  return true;
}

// Closed: every undirected edge (on welded positions) is used exactly twice.
bool watertight(const gltf::Primitive& p, const std::vector<uint32_t>& idx) {
  std::map<std::pair<std::array<float, 3>, std::array<float, 3>>, int> use;
  auto key = [&](uint32_t i) { return std::array<float, 3>{p.positions[i * 3], p.positions[i * 3 + 1], p.positions[i * 3 + 2]}; };
  for (size_t t = 0; t + 2 < idx.size(); t += 3)
    for (int k = 0; k < 3; ++k) {
      auto a = key(idx[t + size_t(k)]), b = key(idx[t + size_t((k + 1) % 3)]);
      if (b < a) std::swap(a, b);
      ++use[{a, b}];
    }
  for (const auto& [e, n] : use) if (n != 2) return false;
  return true;
}

}  // namespace

int main() {
  // ---- simplifier on a seamed sphere ----
  {
    const gltf::Primitive s = uv_sphere(32, 16);
    const size_t full = s.indices.size() / 3;
    LodOptions o;
    o.levels = 4;
    const std::vector<LodLevel> lv = simplify_lods(s.positions.data(), s.normals.data(), s.uv0.data(), s.vertex_count(), s.indices, o);
    CHECK(lv.size() == 4);
    size_t prev = full;
    float prev_err = 0.f;
    for (size_t l = 0; l < lv.size(); ++l) {
      const size_t n = lv[l].indices.size() / 3;
      std::printf("sphere lod %zu: %zu tris (target %.0f) error %.4f\n", l + 1, n, double(full) * std::pow(0.5, double(l + 1)), double(lv[l].error));
      CHECK(n <= size_t(double(prev) * 0.85));
      CHECK(n <= size_t(double(full) * std::pow(0.5, double(l + 1)) * 1.1) + 2);
      CHECK(all_outward(s, lv[l].indices));
      CHECK(watertight(s, lv[l].indices));
      CHECK(lv[l].error >= prev_err);
      CHECK(lv[l].error < 0.5f);
      // only existing vertices, and the seam stays a seam: no triangle mixes u~0 and u~1 corners
      bool seam_ok = true;
      for (size_t t = 0; t + 2 < lv[l].indices.size(); t += 3) {
        float lo = 2.f, hi = -1.f;
        for (int k = 0; k < 3; ++k) {
          const uint32_t i = lv[l].indices[t + size_t(k)];
          CHECK(i < s.vertex_count());
          lo = std::min(lo, s.uv0[i * 2]);
          hi = std::max(hi, s.uv0[i * 2]);
        }
        if (hi - lo > 0.5f) seam_ok = false;
      }
      CHECK(seam_ok);
      prev = n;
      prev_err = lv[l].error;
    }
  }
  // ---- open grid: the border keeps its outline ----
  {
    gltf::Primitive g;
    const int N = 16;
    for (int y = 0; y <= N; ++y)
      for (int x = 0; x <= N; ++x) {
        g.positions.insert(g.positions.end(), {float(x) / N, 0.f, float(y) / N});
        g.uv0.insert(g.uv0.end(), {float(x) / N, float(y) / N});
      }
    for (int y = 0; y < N; ++y)
      for (int x = 0; x < N; ++x) {
        const uint32_t a = uint32_t(y * (N + 1) + x), b = a + 1, c = a + uint32_t(N + 1), d = c + 1;
        g.indices.insert(g.indices.end(), {a, c, b, b, c, d});
      }
    LodOptions o;
    o.levels = 3;
    const auto lv = simplify_lods(g.positions.data(), nullptr, g.uv0.data(), g.vertex_count(), g.indices, o);
    CHECK(lv.size() >= 2);
    for (const LodLevel& l : lv) {
      // the corners are still used and the area is unchanged (a flat square stays a full square)
      double area = 0;
      std::set<uint32_t> used(l.indices.begin(), l.indices.end());
      for (size_t t = 0; t + 2 < l.indices.size(); t += 3) {
        const Vec3 a = pos(g, l.indices[t]), b = pos(g, l.indices[t + 1]), c = pos(g, l.indices[t + 2]);
        const Vec3 n = cross3(sub3(b, a), sub3(c, a));
        CHECK(n.y > 0);   // facing up, none flipped
        area += 0.5 * double(n.y);
      }
      CHECK(std::fabs(area - 1.0) < 1e-4);
      CHECK(used.count(0) && used.count(uint32_t(N)) && used.count(uint32_t(N * (N + 1))) && used.count(uint32_t((N + 1) * (N + 1) - 1)));
      CHECK(l.error < 1e-3f);
    }
    std::printf("grid: %zu tris -> %zu\n", g.indices.size() / 3, lv.empty() ? size_t(0) : lv.back().indices.size() / 3);
  }
  // ---- refusals ----
  {
    std::vector<float> p = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    CHECK(simplify_lods(p.data(), nullptr, nullptr, 3, {0, 1, 2}, LodOptions{}).empty());   // a single triangle: below min_triangles
    CHECK(simplify_lods(p.data(), nullptr, nullptr, 3, {0, 1, 7}, LodOptions{}).empty());   // index out of range
    LodOptions none;
    none.levels = 0;
    const gltf::Primitive s = uv_sphere(8, 4);
    CHECK(simplify_lods(s.positions.data(), nullptr, nullptr, s.vertex_count(), s.indices, none).empty());
  }
  // ---- generate_lods + append_gltf: LOD ranges in MeshData ----
  {
    gltf::Asset a;
    a.meshes.resize(1);
    a.meshes[0].primitives.push_back(uv_sphere(24, 12));
    a.meshes[0].primitives.push_back(uv_sphere(12, 6));
    LodOptions o;
    o.levels = 2;
    o.screen_size = 0.5f;
    CHECK(generate_lods(a, o) == 4);
    SceneAssets sa;
    append_gltf(sa, a);
    CHECK(sa.meshes.size() == 1);
    const MeshData& m = sa.meshes[0];
    CHECK(m.submeshes.size() == 2 && m.lods.size() == 4);
    for (const SubMesh& sm : m.submeshes) {
      CHECK(sm.lod_count == 2);
      uint32_t f0, c0, f1, c1, f2, c2, f9, c9;
      lod_range(m, sm, 0, &f0, &c0);
      lod_range(m, sm, 1, &f1, &c1);
      lod_range(m, sm, 2, &f2, &c2);
      lod_range(m, sm, 9, &f9, &c9);
      CHECK(f0 == sm.first_index && c0 == sm.index_count);
      CHECK(c1 < c0 && c2 < c1 && f1 >= f0 + c0 && f2 == f1 + c1);
      CHECK(f9 == f0 && c9 == c0);
      CHECK(m.lods[sm.lod_first].screen_size == 0.5f && m.lods[sm.lod_first + 1].screen_size == 0.25f);
      CHECK(pick_lod(m, sm, 1.0f) == 0);
      CHECK(pick_lod(m, sm, 0.4f) == 1);
      CHECK(pick_lod(m, sm, 0.1f) == 2);
    }
    // the second submesh's LOD indices are local to its vertices (base_vertex applies)
    const SubMesh& s1 = m.submeshes[1];
    const uint32_t nv1 = uint32_t(m.vertices.size()) - uint32_t(s1.base_vertex);
    for (uint32_t i = m.lods[s1.lod_first].first_index; i < m.lods[s1.lod_first].first_index + m.lods[s1.lod_first].index_count; ++i) CHECK(m.indices[i] < nv1);
    // clear_lods drops them
    MeshData c = m;
    clear_lods(c);
    CHECK(c.lods.empty() && c.submeshes[0].lod_count == 0);

    // ---- view selection: screen size from the camera distance ----
    ViewSpec v;
    v.proj = perspective(1.0f, 1.f, 0.1f, 1000.f);
    const float near_s = screen_size(m, at_pos(0, 0, -3), v), far_s = screen_size(m, at_pos(0, 0, -30), v);
    std::printf("screen size: near %.3f far %.3f\n", double(near_s), double(far_s));
    CHECK(near_s > 0.5f && far_s < 0.25f && std::fabs(near_s / far_s - 10.f) < 0.5f);
    CHECK(screen_size(m, at_pos(0, 0, -30, 2.f), v) > far_s * 1.9f);
    CHECK(view_lod(m, m.submeshes[0], near_s, v) == 0);
    CHECK(view_lod(m, m.submeshes[0], far_s, v) == 2);
    v.lod_scale = 4.f;
    CHECK(view_lod(m, m.submeshes[0], far_s, v) < 2);
    v.lod_scale = 1.f;
    v.force_lod = 1;
    CHECK(view_lod(m, m.submeshes[0], near_s, v) == 1);
    v.force_lod = 7;
    CHECK(view_lod(m, m.submeshes[0], near_s, v) == 2);
    // camera inside the bounds: full detail
    v.force_lod = -1;
    CHECK(view_lod(m, m.submeshes[0], screen_size(m, Mat4{}, v), v) == 0);
  }
  // ---- import settings round trip ----
  {
    ImportSettings s;
    s.lods = 3;
    s.lod_reduction = 0.4f;
    s.lod_screen_size = 0.3f;
    ImportSettings r;
    CHECK(import_settings_from_json(import_settings_to_json(s), &r) && r == s);
    std::string err;
    CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"lods":9})", &r, &err));
    CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"lod_reduction":1.5})", &r, &err));
    gltf::Asset a;
    a.meshes.resize(1);
    a.meshes[0].primitives.push_back(uv_sphere(16, 8));
    apply_import_settings(a, s);
    CHECK(a.meshes[0].primitives[0].lods.size() >= 2);
    CHECK(a.meshes[0].primitives[0].lods[0].screen_size == 0.3f);
  }
  // ---- every sample model: valid LOD lists, coarser each level; and the time for a large mesh ----
  for (const char* name : {"valley.gltf", "wave_column.gltf", "checker_cubes.gltf", "stream_sample.gltf", "morph_sheet.gltf", "import/crate.obj", "import/tentacle.fbx"}) {
    gltf::Asset a = load_model(std::string(IGNIS_SAMPLE_ASSETS) + "/" + name);
    LodOptions o;
    const size_t made = generate_lods(a, o);
    size_t tris = 0, lod_tris = 0;
    for (const auto& m : a.meshes)
      for (const auto& p : m.primitives) {
        tris += p.indices.size() / 3;
        size_t prev = p.indices.size();
        for (const auto& l : p.lods) {
          CHECK(l.indices.size() % 3 == 0 && l.indices.size() < prev);
          for (uint32_t i : l.indices) CHECK(i < p.vertex_count());
          prev = l.indices.size();
          lod_tris += l.indices.size() / 3;
        }
      }
    std::printf("%s: %zu tris, %zu lods, %zu lod tris\n", name, tris, made, lod_tris);
  }
  {  // the sample's sidecar turns LODs on
    ImportSettings used;
    gltf::Asset a = load_model(std::string(IGNIS_SAMPLE_ASSETS) + "/import/lod_sphere.obj", &used);
    CHECK(used.lods == 3);
    CHECK(a.meshes.size() == 1 && a.meshes[0].primitives.size() == 1 && a.meshes[0].primitives[0].lods.size() == 3);
    if (!a.meshes.empty() && !a.meshes[0].primitives.empty()) {
      const gltf::Primitive& p = a.meshes[0].primitives[0];
      std::printf("lod_sphere.obj: %zu verts, %zu tris", p.vertex_count(), p.indices.size() / 3);
      for (const auto& l : p.lods) std::printf(" -> %zu", l.indices.size() / 3);
      std::printf("\n");
      for (const auto& l : p.lods) CHECK(all_outward(p, l.indices) && watertight(p, l.indices));
    }
  }
  {
    const gltf::Primitive s = uv_sphere(256, 128);
    const auto t0 = std::chrono::steady_clock::now();
    const auto lv = simplify_lods(s.positions.data(), nullptr, nullptr, s.vertex_count(), s.indices, LodOptions{});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("sphere %zu tris -> %zu levels in %.0f ms\n", s.indices.size() / 3, lv.size(), ms);
    CHECK(lv.size() == 3);
  }
  std::printf("%s\n", failures ? "mesh_lod FAILED" : "mesh_lod ok");
  return failures ? 1 : 0;
}
