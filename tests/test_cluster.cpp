// Cluster geometry: clustering invariants, the simplification hierarchy (monotone errors, enclosing spheres), crack-free cuts and the screen-error selection.
#include <cmath>
#include <cstdio>
#include <map>
#include <set>

#include "check.h"
#include "cluster/cluster.h"
using namespace ignis;
using namespace ignis::cluster;

static MeshData make_sphere(int lon, int lat, float radius) {
  MeshData m;
  for (int j = 0; j <= lat; ++j)
    for (int i = 0; i <= lon; ++i) {
      const float t = 3.14159265f * float(j) / float(lat), a = 6.2831853f * float(i % lon) / float(lon);
      Vertex v{};
      v.normal[0] = std::sin(t) * std::cos(a); v.normal[1] = std::cos(t); v.normal[2] = std::sin(t) * std::sin(a);
      for (int k = 0; k < 3; ++k) v.pos[k] = v.normal[k] * radius;
      v.uv[0] = float(i) / float(lon); v.uv[1] = float(j) / float(lat);
      m.vertices.push_back(v);
    }
  for (int j = 0; j < lat; ++j)
    for (int i = 0; i < lon; ++i) {
      const uint32_t a = uint32_t(j * (lon + 1) + i), b = a + 1, c = a + uint32_t(lon + 1), d = c + 1;
      m.indices.insert(m.indices.end(), {a, b, c, b, d, c});
    }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  m.submeshes.push_back(sm);
  return m;
}
static MeshData make_grid(int n, float cell) {  // a bumpy height grid
  MeshData m;
  for (int z = 0; z <= n; ++z)
    for (int x = 0; x <= n; ++x) {
      Vertex v{};
      v.pos[0] = float(x) * cell; v.pos[2] = float(z) * cell;
      v.pos[1] = 3.f * std::sin(float(x) * 0.21f) * std::cos(float(z) * 0.17f) + 0.4f * std::sin(float(x) * 0.9f + float(z) * 0.7f);
      v.normal[1] = 1.f;
      m.vertices.push_back(v);
    }
  for (int z = 0; z < n; ++z)
    for (int x = 0; x < n; ++x) {
      const uint32_t a = uint32_t(z * (n + 1) + x), b = a + 1, c = a + uint32_t(n + 1), d = c + 1;
      m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
    }
  SubMesh sm;
  sm.index_count = uint32_t(m.indices.size());
  m.submeshes.push_back(sm);
  return m;
}

static double area(const ClusterMesh& cm, const std::vector<uint32_t>& sel) {
  double a = 0;
  for (uint32_t ci : sel) {
    const Cluster& c = cm.clusters[ci];
    for (uint32_t t = 0; t < c.index_count; t += 3) {
      const float *p0 = cm.vertices[cm.indices[c.first_index + t]].pos, *p1 = cm.vertices[cm.indices[c.first_index + t + 1]].pos, *p2 = cm.vertices[cm.indices[c.first_index + t + 2]].pos;
      const double e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]}, e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
      const double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
      a += 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    }
  }
  return a;
}
// Edges used by exactly one triangle of the selection (identified by vertex index): zero on a closed surface without cracks.
static size_t open_edges(const ClusterMesh& cm, const std::vector<uint32_t>& sel) {
  std::map<std::pair<uint32_t, uint32_t>, int> ec;
  for (uint32_t ci : sel) {
    const Cluster& c = cm.clusters[ci];
    for (uint32_t t = 0; t < c.index_count; t += 3)
      for (int e = 0; e < 3; ++e) {
        uint32_t a = cm.indices[c.first_index + t + uint32_t(e)], b = cm.indices[c.first_index + t + uint32_t((e + 1) % 3)];
        if (a > b) std::swap(a, b);
        ++ec[{a, b}];
      }
  }
  size_t open = 0;
  for (const auto& kv : ec) if (kv.second == 1) ++open;
  return open;
}

int main() {
  // a sphere with seams (the lon wrap duplicates vertices): hierarchy invariants
  {
    const MeshData s = make_sphere(48, 32, 10.f);
    const ClusterMesh cm = build_cluster_mesh(s);
    CHECK(cm.leaf_clusters >= 2 * 48 * 32 / kMaxClusterTris / 2 && cm.levels >= 3);
    std::set<uint32_t> seen_tris;
    size_t leaf_tris = 0;
    for (uint32_t i = 0; i < cm.leaf_clusters; ++i) leaf_tris += cm.clusters[i].index_count / 3;
    CHECK(leaf_tris == s.indices.size() / 3);                         // every source triangle sits in exactly one leaf cluster
    for (const Cluster& c : cm.clusters) {
      CHECK(c.index_count % 3 == 0 && c.index_count / 3 <= kMaxClusterTris && c.index_count > 0);
      if (c.level == 0) CHECK(c.error == 0.f);
      if (c.parent_error != std::numeric_limits<float>::max()) {
        CHECK(c.parent_error >= c.error);                              // monotone
        const float d[3] = {c.parent_center[0] - c.center[0], c.parent_center[1] - c.center[1], c.parent_center[2] - c.center[2]};
        CHECK(std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + c.radius <= c.parent_radius + 1e-3f);  // the parent's sphere encloses the child's
      }
    }
    // triangle counts shrink level by level
    std::vector<size_t> per_level(cm.levels, 0);
    for (const Cluster& c : cm.clusters) per_level[c.level] += c.index_count / 3;
    for (uint32_t l = 1; l < cm.levels; ++l) CHECK(per_level[l] < per_level[l - 1]);
    CHECK(per_level[cm.levels - 1] < per_level[0] / 4);
    // the vertices are the source's
    CHECK(cm.vertices.size() == s.vertices.size());
    for (uint32_t i : cm.indices) CHECK(i < cm.vertices.size());

    std::vector<uint32_t> leaves;
    for (uint32_t i = 0; i < cm.leaf_clusters; ++i) leaves.push_back(i);
    const size_t seam_edges = open_edges(cm, leaves);
    CHECK(seam_edges > 0 && seam_edges < 200);
    // cuts: close up = the original surface; far = far fewer triangles; always a closed surface (no cracks), area close to the original
    const double full = area(cm, [&] { std::vector<uint32_t> v; for (uint32_t i = 0; i < cm.leaf_clusters; ++i) v.push_back(i); return v; }());
    size_t prev = ~size_t(0);
    for (float dist : {12.f, 40.f, 120.f, 400.f, 2000.f}) {
      const float cam[3] = {0.f, 0.f, dist};
      std::vector<uint32_t> sel;
      select_clusters(cm, cam, 1080.f / (2.f * std::tan(0.5f)), 1.f, &sel);
      size_t tris = 0;
      for (uint32_t i : sel) tris += cm.clusters[i].index_count / 3;
      CHECK(!sel.empty());
      CHECK(open_edges(cm, sel) == seam_edges);                         // crack free (the uv seam and the poles are open by index in the source too)
      const double a = area(cm, sel);
      CHECK(a > full * 0.85 && a < full * 1.02);
      CHECK(tris <= prev);                                              // farther = no more triangles
      prev = tris;
      if (dist == 12.f) CHECK(tris > s.indices.size() / 3 / 2);        // inside the detail range: most of the original
      std::printf("sphere dist %6.0f: %zu clusters, %zu of %zu triangles (levels %u)\n", dist, sel.size(), tris, s.indices.size() / 3, cm.levels);
      if (dist == 2000.f) CHECK(tris < s.indices.size() / 3 / 3);
    }
    // a looser threshold reduces further
    {
      const float cam[3] = {0.f, 0.f, 60.f};
      std::vector<uint32_t> a, b;
      const float scale = 1080.f / (2.f * std::tan(0.5f));
      select_clusters(cm, cam, scale, 0.5f, &a);
      select_clusters(cm, cam, scale, 8.f, &b);
      CHECK(b.size() <= a.size());
      CHECK(open_edges(cm, a) == seam_edges && open_edges(cm, b) == seam_edges);
    }
    // inside the sphere's bounds the camera sees the error undiminished: the finest clusters are chosen
    {
      const float cam[3] = {0.f, 0.f, 0.f};
      std::vector<uint32_t> sel;
      select_clusters(cm, cam, 500.f, 0.01f, &sel);
      size_t tris = 0;
      for (uint32_t i : sel) tris += cm.clusters[i].index_count / 3;
      CHECK(tris > s.indices.size() / 3 * 9 / 10);
    }
  }

  // a terrain-like grid with a border: borders stay (open edges equal the original's), counts drop with distance
  {
    const MeshData g = make_grid(64, 1.f);
    const ClusterMesh cm = build_cluster_mesh(g);
    std::vector<uint32_t> all;
    for (uint32_t i = 0; i < cm.leaf_clusters; ++i) all.push_back(i);
    const size_t border = open_edges(cm, all);
    CHECK(border == 64 * 4);
    CHECK(cm.levels >= 3);
    for (float dist : {5.f, 60.f, 300.f, 1500.f}) {
      const float cam[3] = {32.f, 10.f, 32.f + dist};
      std::vector<uint32_t> sel;
      select_clusters(cm, cam, 1080.f / (2.f * std::tan(0.4f)), 1.f, &sel);
      CHECK(open_edges(cm, sel) == border);   // no cracks inside; the outline is the original's
      size_t tris = 0;
      for (uint32_t i : sel) tris += cm.clusters[i].index_count / 3;
      std::printf("grid dist %6.0f: %zu clusters, %zu of %zu triangles\n", dist, sel.size(), tris, g.indices.size() / 3);
    }
    // error is a distance: a flat patch simplifies for free
    MeshData flat = make_grid(32, 1.f);
    for (Vertex& v : flat.vertices) v.pos[1] = 0.f;
    const ClusterMesh fm = build_cluster_mesh(flat);
    float worst = 0.f;
    for (const Cluster& c : fm.clusters) worst = std::max(worst, c.error);
    CHECK(worst < 1e-3f && fm.levels >= 2);
  }

  // materials: clusters never span two submeshes
  {
    MeshData a = make_grid(24, 1.f), b = make_grid(24, 1.f);
    MeshData m = a;
    const uint32_t vb = uint32_t(m.vertices.size());
    for (Vertex v : b.vertices) { v.pos[0] += 40.f; m.vertices.push_back(v); }
    SubMesh s0 = a.submeshes[0], s1;
    s0.material = 0;
    s1.first_index = uint32_t(m.indices.size());
    s1.base_vertex = int32_t(vb);
    s1.index_count = uint32_t(b.indices.size());
    s1.material = 3;
    m.indices.insert(m.indices.end(), b.indices.begin(), b.indices.end());
    m.submeshes = {s0, s1};
    const ClusterMesh cm = build_cluster_mesh(m);
    bool m0 = false, m3 = false;
    for (const Cluster& c : cm.clusters) {
      m0 |= c.material == 0; m3 |= c.material == 3;
      for (uint32_t t = 0; t < c.index_count; ++t) {  // all vertices of a cluster come from one of the two halves
        CHECK((cm.indices[c.first_index + t] >= vb) == (c.material == 3));
      }
    }
    CHECK(m0 && m3);
  }
  std::puts("cluster OK");
  return 0;
}
