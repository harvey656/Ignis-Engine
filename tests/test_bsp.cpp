// BSP tree, portals and PVS (engine/brush/bsp.h): rooms carved out of a block, joined by a straight or a U-shaped corridor, sealed or leaking.
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <deque>

#include "brush/bsp.h"

using namespace ignis;
using namespace ignis::brush;

static int failures = 0;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } \
  } while (0)

namespace {

struct Level {
  std::deque<Brush> brushes;   // stable addresses
  std::vector<CsgBrush> in;
  void box(float x0, float y0, float z0, float x1, float y1, float z1, BrushOp op) {
    const float half[3] = {(x1 - x0) * 0.5f, (y1 - y0) * 0.5f, (z1 - z0) * 0.5f};
    Brush b = make_box(half);
    b.op = uint32_t(op);
    b.order = uint32_t(brushes.size());
    brushes.push_back(b);
    Mat4 m;
    m.m[12] = (x0 + x1) * 0.5f; m.m[13] = (y0 + y1) * 0.5f; m.m[14] = (z0 + z1) * 0.5f;
    in.push_back({&brushes.back(), m, true});
  }
};

// A 60 x 10 x 20 block with room A (x -25..-15) and room B (x 15..25) carved out.
Level rooms() {
  Level l;
  l.box(-30, 0, -10, 30, 10, 10, BrushOp::Add);
  l.box(-25, 1, -5, -15, 6, 5, BrushOp::Subtract);
  l.box(15, 1, -5, 25, 6, 5, BrushOp::Subtract);
  return l;
}

const float kA[3] = {-20, 3, 0}, kB[3] = {20, 3, 0};

int32_t leaf(const BspTree& t, const float p[3]) { return t.leaf_at(p); }

}  // namespace

int main() {
  // ---- straight corridor: the rooms see each other ----
  {
    Level l = rooms();
    l.box(-15, 1, -1, 15, 4, 1, BrushOp::Subtract);
    BspTree t;
    CHECK(t.build(l.in));
    const BspStats& s = t.stats();
    std::printf("straight: polygons=%u nodes=%u leaves=%u empty=%u portals=%u areas=%u leaked=%u avg=%.1f tree=%.1fms vis=%.1fms\n", s.polygons, s.nodes,
                s.leaves, s.empty_leaves, s.portals, s.areas, s.leaked_areas, s.average_visible, s.tree_ms, s.vis_ms);
    const int32_t a = leaf(t, kA), b = leaf(t, kB);
    CHECK(a >= 0 && b >= 0 && a != b);
    CHECK(!t.leaves()[size_t(a)].solid && !t.leaves()[size_t(b)].solid);
    CHECK(t.leaf_sees(uint32_t(a), uint32_t(b)));
    CHECK(t.leaves()[size_t(a)].area == t.leaves()[size_t(b)].area);
    CHECK(!t.areas()[t.leaves()[size_t(a)].area].leaked);
    const float wall[3] = {0, 8, 0}, away[3] = {0, 50, 0};
    CHECK(leaf(t, wall) >= 0 && t.leaves()[size_t(leaf(t, wall))].solid);
    CHECK(leaf(t, away) == -1);
    CHECK(s.leaked_areas == 1);   // only the void round the block
    CHECK(s.budget_fallbacks == 0);
  }

  // ---- U-shaped corridor: rooms A and B cannot see each other ----
  {
    Level l = rooms();
    l.box(-20, 1, 5, -18, 4, 8, BrushOp::Subtract);   // north out of A
    l.box(-20, 1, 6, 20, 4, 8, BrushOp::Subtract);    // east along z 6..8
    l.box(18, 1, 5, 20, 4, 8, BrushOp::Subtract);     // south into B
    BspTree t;
    CHECK(t.build(l.in));
    const BspStats& s = t.stats();
    std::printf("u-bend: polygons=%u nodes=%u leaves=%u empty=%u portals=%u areas=%u leaked=%u avg=%.1f steps=%llu tree=%.1fms vis=%.1fms\n", s.polygons,
                s.nodes, s.leaves, s.empty_leaves, s.portals, s.areas, s.leaked_areas, s.average_visible, (unsigned long long)s.flow_steps, s.tree_ms,
                s.vis_ms);
    const int32_t a = leaf(t, kA), b = leaf(t, kB);
    CHECK(a >= 0 && b >= 0);
    CHECK(t.leaves()[size_t(a)].area == t.leaves()[size_t(b)].area);   // connected...
    CHECK(!t.leaf_sees(uint32_t(a), uint32_t(b)));                       // ...but out of sight
    CHECK(!t.leaf_sees(uint32_t(b), uint32_t(a)));
    const float corridor[3] = {0, 2, 7}, bend_a[3] = {-19, 2, 7};
    CHECK(t.leaf_sees(uint32_t(a), uint32_t(leaf(t, bend_a))));
    CHECK(t.leaf_sees(uint32_t(a), uint32_t(leaf(t, corridor))));
    CHECK(t.leaf_sees(uint32_t(b), uint32_t(leaf(t, corridor))));
    // boxes: a crate in B is hidden from A, one in the corridor is not, one poking out of the tree's box always shows
    const float cb_mn[3] = {19, 1, -1}, cb_mx[3] = {21, 3, 1};
    const float cc_mn[3] = {-1, 1, 6.5f}, cc_mx[3] = {1, 3, 7.5f};
    const float far_mn[3] = {100, 0, 0}, far_mx[3] = {101, 1, 1};
    CHECK(!t.box_visible(uint32_t(a), cb_mn, cb_mx));
    CHECK(t.box_visible(uint32_t(a), cc_mn, cc_mx));
    CHECK(t.box_visible(uint32_t(a), far_mn, far_mx));
    std::vector<uint32_t> in_box;
    bool outside = true;
    t.leaves_in_box(cb_mn, cb_mx, &in_box, &outside);
    CHECK(!in_box.empty() && !outside);

    // the culler: camera in A
    auto tree = std::make_shared<BspTree>(std::move(t));
    PvsCulling cull(tree);
    SceneAssets assets;
    MeshData mesh;
    SubMesh sm;
    sm.index_count = 3;
    sm.bmin[0] = sm.bmin[1] = sm.bmin[2] = -0.5f;
    sm.bmax[0] = sm.bmax[1] = sm.bmax[2] = 0.5f;
    mesh.submeshes.push_back(sm);
    assets.meshes.push_back(mesh);
    auto item = [](float x, float y, float z) {
      DrawItem it;
      it.model.m[12] = x; it.model.m[13] = y; it.model.m[14] = z;
      return it;
    };
    DrawList dl;
    dl.has_camera = true;
    dl.camera_position[0] = kA[0]; dl.camera_position[1] = kA[1]; dl.camera_position[2] = kA[2];
    dl.opaque = {item(20, 2, 0), item(-20, 2, 0), item(0, 2, 7), item(22, 2, 3)};
    dl.blend = {item(20, 3, 0), item(-22, 3, 0)};
    cull.cull(&dl, assets, 64, 64);
    CHECK(cull.camera_leaf() == a);
    CHECK(dl.opaque.size() == 2);
    CHECK(dl.blend.size() == 1);
    CHECK(cull.stats().tested == 6 && cull.stats().culled == 3);
    // camera inside the wall or outside the box: nothing is culled
    DrawList d2 = dl;
    d2.opaque.push_back(item(20, 2, 0));
    d2.camera_position[1] = 8.f;
    cull.cull(&d2, assets, 64, 64);
    CHECK(cull.camera_leaf() == -1 && d2.opaque.size() == 3);
  }

  // ---- a door from room A to the outside: the area leaks, so it all counts as visible ----
  {
    Level l = rooms();
    l.box(-20, 1, 5, -18, 4, 8, BrushOp::Subtract);
    l.box(-20, 1, 6, 20, 4, 8, BrushOp::Subtract);
    l.box(18, 1, 5, 20, 4, 8, BrushOp::Subtract);
    l.box(-31, 1, -1, -25, 4, 1, BrushOp::Subtract);   // the door
    BspTree t;
    CHECK(t.build(l.in));
    const int32_t a = leaf(t, kA), b = leaf(t, kB);
    CHECK(a >= 0 && b >= 0);
    CHECK(t.areas()[t.leaves()[size_t(a)].area].leaked);
    CHECK(t.leaf_sees(uint32_t(a), uint32_t(b)));
    std::printf("leak: areas=%u leaked=%u\n", t.stats().areas, t.stats().leaked_areas);
  }

  // ---- two sealed rooms with no way between them ----
  {
    Level l = rooms();
    BspTree t;
    CHECK(t.build(l.in));
    const int32_t a = leaf(t, kA), b = leaf(t, kB);
    CHECK(t.leaves()[size_t(a)].area != t.leaves()[size_t(b)].area);
    CHECK(!t.leaf_sees(uint32_t(a), uint32_t(b)));
    CHECK(t.stats().areas == 3);
  }

  // ---- a 5 x 5 grid of rooms with off-centre doors: every clear line of sight must be in the PVS ----
  {
    Level l;
    const int N = 5;
    const float cell = 8.f, wall = 1.f;
    l.box(-1, 0, -1, N * cell + 1, 6, N * cell + 1, BrushOp::Add);
    uint32_t seed = 12345;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1u << 24); };
    for (int i = 0; i < N; ++i)
      for (int j = 0; j < N; ++j) {
        const float x0 = i * cell + wall, z0 = j * cell + wall;
        l.box(x0, 1, z0, x0 + cell - wall, 5, z0 + cell - wall, BrushOp::Subtract);
        const float off = 1.f + rnd() * (cell - wall - 3.f);
        if (i + 1 < N) l.box(x0 + cell - wall - 0.1f, 1, z0 + off, x0 + cell + 0.1f, 3.5f, z0 + off + 1.5f, BrushOp::Subtract);
        const float off2 = 1.f + rnd() * (cell - wall - 3.f);
        if (j + 1 < N) l.box(x0 + off2, 1, z0 + cell - wall - 0.1f, x0 + off2 + 1.5f, 3.5f, z0 + cell + 0.1f, BrushOp::Subtract);
      }
    BspTree t;
    CHECK(t.build(l.in));
    const BspStats& s = t.stats();
    std::printf("grid: polygons=%u nodes=%u leaves=%u empty=%u portals=%u areas=%u avg=%.1f steps=%llu fallbacks=%u tree=%.1fms vis=%.1fms\n", s.polygons,
                s.nodes, s.leaves, s.empty_leaves, s.portals, s.areas, s.average_visible, (unsigned long long)s.flow_steps, s.budget_fallbacks, s.tree_ms,
                s.vis_ms);
    CHECK(s.areas == 2);
    // random pairs of points in empty space joined by a clear segment
    uint32_t clear = 0, missed = 0;
    for (int k = 0; k < 40000; ++k) {
      float p[3] = {rnd() * N * cell, 1.05f + rnd() * 3.9f, rnd() * N * cell}, q[3] = {rnd() * N * cell, 1.05f + rnd() * 3.9f, rnd() * N * cell};
      const int32_t lp = t.leaf_at(p), lq = t.leaf_at(q);
      if (lp < 0 || lq < 0 || t.leaves()[size_t(lp)].solid || t.leaves()[size_t(lq)].solid) continue;
      const float len = std::sqrt((q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]));
      const int steps = int(len / 0.02f) + 1;
      bool ok = true;
      for (int i = 1; i < steps && ok; ++i) {
        const float u = float(i) / float(steps), r[3] = {p[0] + (q[0] - p[0]) * u, p[1] + (q[1] - p[1]) * u, p[2] + (q[2] - p[2]) * u};
        const int32_t lr = t.leaf_at(r);
        ok = lr >= 0 && !t.leaves()[size_t(lr)].solid;
      }
      if (!ok) continue;
      ++clear;
      if (!t.leaf_sees(uint32_t(lp), uint32_t(lq))) {
        ++missed;
        if (missed < 4) std::printf("  missed: (%.2f %.2f %.2f) -> (%.2f %.2f %.2f)\n", p[0], p[1], p[2], q[0], q[1], q[2]);
      }
    }
    std::printf("grid: %u clear segments, %u missing from the PVS\n", clear, missed);
    CHECK(clear > 100);
    CHECK(missed == 0);
    // rooms far apart do not see each other
    const float c00[3] = {4.5f, 3, 4.5f}, c44[3] = {36.5f, 3, 36.5f};
    CHECK(!t.leaf_sees(uint32_t(t.leaf_at(c00)), uint32_t(t.leaf_at(c44))));
  }

  // ---- nothing to build from ----
  {
    BspTree t;
    CHECK(!t.build({}));
    CHECK(t.empty() && t.leaf_at(kA) == -1);
    const float mn[3] = {0, 0, 0}, mx[3] = {1, 1, 1};
    CHECK(t.box_visible(0, mn, mx));
  }

  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("bsp OK\n");
  return 0;
}
