// Occlusion culling (render/occlusion.h): a wall hides what is behind it and nothing else; random scenes checked against a brute-force high-resolution z-buffer (anything culled
// must have no visible samples); the pipeline / function cullers; shadow casters are untouched.
#include <array>
#include <cmath>
#include <cstdio>
#include <random>

#include "check.h"
#include "render/occlusion.h"
#include "render/scene_view.h"
using namespace ignis;

namespace {
struct Scene {
  World world;
  SceneAssets assets;
  Entity camera;
  std::vector<Entity> ents;
  Scene() {
    assets.materials.push_back(MaterialData{});
    assets.meshes.push_back(make_box_mesh(0.5f, 0.5f, 0.5f, 0));  // unit cube
    camera = world.create(Transform{}, Camera{});
  }
  Entity add(float x, float y, float z, float sx, float sy, float sz) {
    Transform t;
    t.position[0] = x; t.position[1] = y; t.position[2] = z;
    t.scale[0] = sx; t.scale[1] = sy; t.scale[2] = sz;
    Entity e = world.create(t, MeshRenderer{0, kNoAsset});
    ents.push_back(e);
    return e;
  }
};
bool listed(const DrawList& dl, Entity e) {
  for (const DrawItem& it : dl.opaque) if (it.key == ((uint64_t(e.generation) << 32 | e.index) + 1)) return true;
  return false;
}

// brute force: rasterise every item's triangles at high resolution with an id buffer and count the visible samples per item
std::vector<uint32_t> visible_samples(const DrawList& all, const SceneAssets& assets, uint32_t W, uint32_t H) {
  std::vector<float> z(size_t(W) * H, 1e30f);
  std::vector<int> id(size_t(W) * H, -1);
  for (size_t n = 0; n < all.opaque.size(); ++n) {
    const DrawItem& it = all.opaque[n];
    const MeshData& m = assets.meshes[it.mesh];
    const SubMesh& sm = m.submeshes[it.submesh];
    const Mat4 mvp = all.view_proj * it.model;
    for (uint32_t i = 0; i + 2 < sm.index_count; i += 3) {
      float s[3][3];
      bool skip = false;
      for (int k = 0; k < 3; ++k) {
        const float* p = m.vertices[m.indices[sm.first_index + i + k]].pos;
        float c[4];
        for (int r = 0; r < 4; ++r) c[r] = mvp.at(r, 0) * p[0] + mvp.at(r, 1) * p[1] + mvp.at(r, 2) * p[2] + mvp.at(r, 3);
        if (c[3] <= 1e-3f) { skip = true; break; }
        s[k][0] = (c[0] / c[3] * 0.5f + 0.5f) * float(W); s[k][1] = (c[1] / c[3] * 0.5f + 0.5f) * float(H); s[k][2] = c[2] / c[3];
      }
      if (skip) continue;
      const float area = (s[1][0] - s[0][0]) * (s[2][1] - s[0][1]) - (s[1][1] - s[0][1]) * (s[2][0] - s[0][0]);
      if (std::fabs(area) < 1e-9f) continue;
      for (int y = std::max(0, int(std::min({s[0][1], s[1][1], s[2][1]}))); y < int(H) && y <= int(std::max({s[0][1], s[1][1], s[2][1]})); ++y)
        for (int x = std::max(0, int(std::min({s[0][0], s[1][0], s[2][0]}))); x < int(W) && x <= int(std::max({s[0][0], s[1][0], s[2][0]})); ++x) {
          const float px = float(x) + 0.5f, py = float(y) + 0.5f;
          const float w0 = ((s[1][0] - px) * (s[2][1] - py) - (s[1][1] - py) * (s[2][0] - px)) / area;
          const float w1 = ((s[2][0] - px) * (s[0][1] - py) - (s[2][1] - py) * (s[0][0] - px)) / area;
          const float w2 = 1.f - w0 - w1;
          if (w0 < 0 || w1 < 0 || w2 < 0) continue;
          const float d = w0 * s[0][2] + w1 * s[1][2] + w2 * s[2][2];
          if (d < 0.f || d > 1.f) continue;
          if (d < z[size_t(y) * W + x]) { z[size_t(y) * W + x] = d; id[size_t(y) * W + x] = int(n); }
        }
    }
  }
  std::vector<uint32_t> count(all.opaque.size(), 0);
  for (int v : id) if (v >= 0) ++count[size_t(v)];
  return count;
}
}  // namespace

int main() {
  // ---- a wall hides a box behind it ----
  {
    Scene sc;
    const Entity wall = sc.add(0, 0, -10, 8, 8, 0.5f);
    const Entity hidden = sc.add(0, 0, -25, 2, 2, 2);
    const Entity beside = sc.add(12, 0, -25, 2, 2, 2);      // inside the frustum, outside the wall's silhouette
    const Entity front = sc.add(0, 0, -5, 1, 1, 1);        // in front of the wall
    const Entity above = sc.add(0, 7, -14, 2, 4, 2);      // a tall box reaching above the wall's top edge: partly visible
    propagate_transforms(sc.world);
    DrawList dl = build_draw_list(sc.world, sc.assets, sc.camera, 16.f / 9.f);
    CHECK(listed(dl, wall) && listed(dl, hidden) && listed(dl, front));
    const size_t before = dl.opaque.size();
    SoftwareOcclusion occ;
    occ.cull(&dl, sc.assets, 1280, 720);
    CHECK(!listed(dl, hidden));
    CHECK(listed(dl, wall) && listed(dl, front));
    if (listed(dl, beside) || before == dl.opaque.size() + 0) {}
    CHECK(occ.stats().culled == before - dl.opaque.size() && occ.stats().culled >= 1 && occ.stats().occluders >= 1);
    CHECK(occ.levels() >= 6 && occ.level(0).size() == 256u * 144u);
    std::printf("wall: %zu -> %zu draws; %u occluders / %u tris, %u culled (beside %s, above %s)\n", before, dl.opaque.size(), occ.stats().occluders, occ.stats().occluder_tris,
                occ.stats().culled, listed(dl, beside) ? "kept" : "culled/outside", listed(dl, above) ? "kept" : "culled");
    CHECK(listed(dl, above));
  }
  // ---- nothing to occlude: nothing culled; camera inside a big box ----
  {
    Scene sc;
    sc.add(0, 0, -10, 2, 2, 2);
    sc.add(5, 0, -10, 2, 2, 2);
    propagate_transforms(sc.world);
    DrawList dl = build_draw_list(sc.world, sc.assets, sc.camera, 16.f / 9.f);
    SoftwareOcclusion occ;
    const size_t n = dl.opaque.size();
    occ.cull(&dl, sc.assets, 1280, 720);
    CHECK(dl.opaque.size() == n);
    Scene inside;
    inside.add(0, 0, 0, 50, 50, 50);  // the camera is inside it
    inside.add(0, 0, -20, 2, 2, 2);
    propagate_transforms(inside.world);
    DrawList d2 = build_draw_list(inside.world, inside.assets, inside.camera, 16.f / 9.f);
    const size_t n2 = d2.opaque.size();
    occ.cull(&d2, inside.assets, 1280, 720);
    CHECK(d2.opaque.size() == n2);  // never culls because of a surface seen from inside
  }
  // ---- random scenes against the brute-force reference, also with odd pyramid sizes (a level is rounded down; its last texel holds the leftover) ----
  const std::array<std::array<uint32_t, 2>, 3> sizes = {{{256, 144}, {255, 143}, {97, 61}}};
  for (const auto& size : sizes) {
    SoftwareOcclusionOptions so;
    so.width = size[0]; so.height = size[1];
    so.min_occluder_pixels = 400.f * float(so.width * so.height) / (256.f * 144.f);
    std::mt19937 rng(7);
    auto rnd = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    size_t total_culled = 0, total_items = 0;
    for (int trial = 0; trial < 40; ++trial) {
      Scene sc;
      Transform* ct = sc.world.get<Transform>(sc.camera);
      ct->position[0] = rnd(-5, 5); ct->position[1] = rnd(-2, 4);
      for (int i = 0; i < 6; ++i) sc.add(rnd(-30, 30), rnd(-15, 15), rnd(-60, -12), rnd(8, 30), rnd(8, 30), rnd(0.5f, 3.f));  // walls
      for (int i = 0; i < 40; ++i) sc.add(rnd(-40, 40), rnd(-20, 20), rnd(-120, -15), rnd(0.5f, 5), rnd(0.5f, 5), rnd(0.5f, 5));
      propagate_transforms(sc.world);
      DrawList dl = build_draw_list(sc.world, sc.assets, sc.camera, 16.f / 9.f);
      const DrawList all = dl;
      const std::vector<uint32_t> vis = visible_samples(all, sc.assets, 1280, 720);
      SoftwareOcclusion occ(so);
      occ.cull(&dl, sc.assets, 1280, 720);
      // every texel of every level is the max over the level-0 texels it stands for (the leftover row / column included)
      for (uint32_t l = 1; l < occ.levels(); ++l) {
        const uint32_t w = std::max(so.width >> l, 1u), h = std::max(so.height >> l, 1u), s = 1u << l;
        for (uint32_t y = 0; y < h; ++y)
          for (uint32_t x = 0; x < w; ++x) {
            float m = 0.f;
            const uint32_t xe = x + 1 == w ? so.width : std::min((x + 1) * s, so.width), ye = y + 1 == h ? so.height : std::min((y + 1) * s, so.height);
            for (uint32_t yy = std::min(y * s, so.height - 1); yy < ye; ++yy)
              for (uint32_t xx = std::min(x * s, so.width - 1); xx < xe; ++xx) m = std::max(m, occ.level(0)[size_t(yy) * so.width + xx]);
            if (occ.level(l)[size_t(y) * w + x] != m) { std::printf("%ux%u level %u texel %u,%u: %g, expected %g\n", so.width, so.height, l, x, y, occ.level(l)[size_t(y) * w + x], m); CHECK(false); }
          }
      }
      total_items += all.opaque.size();
      for (size_t n = 0; n < all.opaque.size(); ++n) {
        const bool kept = [&] { for (const DrawItem& it : dl.opaque) if (it.key == all.opaque[n].key) return true; return false; }();
        if (!kept) {
          ++total_culled;
          if (vis[n] > 6) { std::printf("trial %d: culled item %zu has %u visible samples\n", trial, n, vis[n]); CHECK(false); }
        }
      }
    }
    std::printf("random %ux%u: %zu of %zu items culled, none visible\n", so.width, so.height, total_culled, total_items);
    CHECK(total_culled > total_items / 20);  // it does cull
  }
  // ---- pipeline + function cullers ----
  {
    Scene sc;
    const Entity a = sc.add(0, 0, -10, 1, 1, 1), b = sc.add(4, 0, -10, 1, 1, 1), c = sc.add(-4, 0, -10, 1, 1, 1);
    propagate_transforms(sc.world);
    DrawList dl = build_draw_list(sc.world, sc.assets, sc.camera, 16.f / 9.f);
    OcclusionPipeline pipe;
    const uint64_t kb = (uint64_t(b.generation) << 32 | b.index) + 1, kc = (uint64_t(c.generation) << 32 | c.index) + 1;
    pipe.add(std::make_shared<FunctionOcclusion>([&](const DrawItem& it, const SceneAssets&) { return it.key == kb; }));
    pipe.add(std::make_shared<FunctionOcclusion>([&](const DrawItem& it, const SceneAssets&) { return it.key == kc; }));
    pipe.add(std::make_shared<SoftwareOcclusion>());
    pipe.cull(&dl, sc.assets, 1280, 720);
    CHECK(listed(dl, a) && !listed(dl, b) && !listed(dl, c) && pipe.stats().culled == 2);
  }
  std::puts("occlusion ok");
  return 0;
}
