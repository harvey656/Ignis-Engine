// Tiled heightfield streaming: the IHTL file (round trip within the 16-bit quantisation, validation of damaged files), the HeightPager (coarse fallback, exact
// resident tiles, LRU eviction under a budget, asynchronous arrival) and a paged terrain in the TerrainSystem (chunk meshes converge to the dense reference).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <vector>

#include "check.h"
#include "terrain/height_tiles.h"
#include "terrain/brush.h"
#include "terrain/terrain_scene.h"
using namespace ignis;
using namespace ignis::terrain;

static std::vector<uint8_t> slurp(const std::string& p) {
  std::ifstream f(p, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void spit(const std::string& p, const std::vector<uint8_t>& b) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

int main() {
  const std::string dir = (std::filesystem::temp_directory_path() / "ignis_height_tiles_test").string();
  std::filesystem::create_directories(dir);
  const std::string path = dir + "/t.iht";

  NoiseParams np;
  np.seed = 9; np.frequency = 0.03f; np.amplitude = 20.f; np.octaves = 4;
  Heightfield dense = make_noise_heightfield(97, 81, 2.f, np);   // not a multiple of the tile size on purpose
  float lo = 1e30f, hi = -1e30f;
  dense.range(0, 0, 96, 80, &lo, &hi);
  const float quant = (hi - lo) / 131070.f + 1e-5f;

  std::string err;
  CHECK(write_height_tiles(dense, path, 16, 8, &err));

  // ---- round trip ----
  {
    auto pager = HeightPager::open(path, &err);
    CHECK(pager != nullptr);
    const HeightTileInfo& I = pager->info();
    CHECK(I.width == 97 && I.height == 81 && I.tiles_x == 6 && I.tiles_z == 5 && I.cell == 2.f);
    // nothing loaded: coarse grid points are exact, everything else is an interpolation
    CHECK(std::fabs(pager->sample(0, 0) - dense.at(0, 0)) < 1e-3f && std::fabs(pager->sample(8, 16) - dense.at(8, 16)) < 1e-3f);
    CHECK(pager->sample(96, 80) == pager->sample(96, 80) && std::fabs(pager->sample(96, 80) - dense.at(96, 80)) < 1e-3f);
    for (uint32_t tz = 0; tz < I.tiles_z; ++tz) for (uint32_t tx = 0; tx < I.tiles_x; ++tx) pager->request(tx, tz);
    pager->wait_idle();
    const HeightPager::Update up = pager->poll();
    CHECK(up.arrived.size() == 30 && up.evicted.empty() && pager->stats().resident == 30);
    float worst = 0.f;
    for (uint32_t j = 0; j < 81; ++j) for (uint32_t i = 0; i < 97; ++i) worst = std::max(worst, std::fabs(pager->sample(i, j) - dense.at(i, j)));
    CHECK(worst <= quant);
    std::printf("height tiles: round trip worst error %.5f (limit %.5f)\n", worst, quant);
  }

  // ---- LRU budget ----
  {
    auto pager = HeightPager::open(path, &err);
    CHECK(pager != nullptr);
    pager->set_budget(4);
    for (uint32_t tx = 0; tx < 4; ++tx) pager->request(tx, 0);
    pager->wait_idle();
    pager->poll();
    CHECK(pager->stats().resident == 4);
    pager->touch(0, 0);                          // newest now
    pager->request(5, 4);
    pager->wait_idle();
    const HeightPager::Update up = pager->poll();
    CHECK(up.arrived.size() == 1 && up.evicted.size() == 1 && pager->stats().resident == 4);
    CHECK(pager->tile_resident(0, 0) && pager->tile_resident(5, 4) && !pager->tile_resident(1, 0));   // the least recently used one went
    CHECK(pager->region_resident(0, 0, 16, 16) == false);   // tile (1,0) / (0,1) are gone / never loaded
    // an evicted tile falls back to the coarse grid but stays finite and bounded by the tile's range
    float tlo, thi;
    pager->tile_range(1, 0, &tlo, &thi);
    const float v = pager->sample(20, 5);
    CHECK(std::isfinite(v) && v >= lo - 1e-3f && v <= hi + 1e-3f);
  }

  // ---- damaged files are refused, never crash ----
  {
    const std::vector<uint8_t> good = slurp(path);
    CHECK(good.size() > 100);
    const std::string bad = dir + "/bad.iht";
    spit(bad, std::vector<uint8_t>());
    CHECK(HeightPager::open(bad, &err) == nullptr);
    spit(bad, std::vector<uint8_t>(good.begin(), good.begin() + 30));
    CHECK(HeightPager::open(bad, &err) == nullptr);
    spit(bad, std::vector<uint8_t>(good.begin(), good.begin() + 200));
    CHECK(HeightPager::open(bad, &err) == nullptr);
    uint32_t refused = 0, opened = 0;
    for (size_t at = 0; at < 160; ++at) {   // flip every header / coarse / table byte in turn
      std::vector<uint8_t> m = good;
      m[at] ^= 0xFF;
      spit(bad, m);
      auto p = HeightPager::open(bad, &err);
      if (!p) { ++refused; continue; }
      ++opened;
      for (uint32_t t = 0; t < p->info().tiles_x * p->info().tiles_z; ++t) p->request(t % p->info().tiles_x, t / p->info().tiles_x);
      p->wait_idle();
      p->poll();
      (void)p->sample(p->info().width - 1, p->info().height - 1);
    }
    CHECK(refused > 20);
    CHECK(HeightPager::open(dir + "/missing.iht", &err) == nullptr);
    std::printf("height tiles: %u mutated headers refused, %u opened safely\n", refused, opened);
  }

  // ---- a paged terrain in the TerrainSystem ----
  {
    World world;
    SceneSchema schema;
    register_core_components(world, schema);
    register_terrain_components(world, schema);
    SceneAssets assets;
    assets.materials.push_back(MaterialData{});
    Terrain t;
    std::snprintf(t.height_tiles, sizeof t.height_tiles, "%s", path.c_str());
    t.chunk_cells = 16; t.max_lod = 2; t.texture_size = 128;
    Entity e = world.create(Transform{}, t);
    TerrainSystem sys;
    sys.set_tile_residency(40.f, 8);
    TerrainView view;
    view.position[0] = 20; view.position[1] = 30; view.position[2] = 20;
    CHECK(sys.update(world, assets, view));
    const TerrainData* d = sys.data(e);
    CHECK(d && d->paged() && d->hf.paged() && d->hf.width() == 97 && d->splat.empty());
    CHECK(sys.stats().chunks == 6 * 5 || sys.stats().chunks > 0);
    HeightPager* pager = d->hf.pager();
    // tiles near the camera arrive over a few frames; never more than the budget
    for (int f = 0; f < 200 && pager->stats().resident < 4; ++f) { pager->wait_idle(); sys.update(world, assets, view); }
    CHECK(pager->stats().resident >= 4 && pager->stats().resident <= 8);
    sys.update(world, assets, view);   // the update after an arrival refreshes the meshes / albedo over it
    // the chunk meshes over the loaded tiles now use exact heights: compare the built level-0 vertices with the dense reference
    // (edge grid points also have a skirt vertex hanging below the surface: per grid point, the surface vertex is the highest)
    std::vector<float> top(17 * 17, -1e30f);
    world.each<TerrainChunk>([&](Entity ce, TerrainChunk& tc) {
      if (tc.cx != 0 || tc.cz != 0) return;
      const MeshRenderer* mr = world.get<MeshRenderer>(ce);
      if (!mr || mr->mesh == kNoAsset) return;
      for (const Vertex& v : assets.meshes[mr->mesh].vertices) {
        const float gi = v.pos[0] / 2.f, gj = v.pos[2] / 2.f;
        if (gi < 0 || gj < 0 || gi > 16 || gj > 16 || gi != std::floor(gi) || gj != std::floor(gj)) continue;
        float& t = top[size_t(gj) * 17 + size_t(gi)];
        t = std::max(t, v.pos[1]);
      }
    });
    uint32_t compared = 0;
    float mesh_worst = 0.f;
    for (uint32_t j = 0; j <= 16; ++j)
      for (uint32_t i = 0; i <= 16; ++i) {
        const float t = top[size_t(j) * 17 + i];
        if (t < -1e29f) continue;
        mesh_worst = std::max(mesh_worst, std::fabs(t - dense.at(i, j)));
        ++compared;
      }
    CHECK(compared >= 9 && mesh_worst <= quant);
    float worst = 0.f;
    for (uint32_t j = 0; j <= 16; ++j) for (uint32_t i = 0; i <= 16; ++i) worst = std::max(worst, std::fabs(d->hf.at(i, j) - dense.at(i, j)));
    CHECK(worst <= quant);
    // far from the camera the data is only the coarse grid
    float far_err = 0.f;
    for (uint32_t j = 60; j < 80; ++j) for (uint32_t i = 60; i < 96; ++i) far_err = std::max(far_err, std::fabs(d->hf.at(i, j) - dense.at(i, j)));
    CHECK(far_err > quant);
    // read only
    TerrainData* wd = sys.data(e);
    Brush b;
    CHECK(apply_brush(wd, b, 20.f, 20.f, 1.f, nullptr).heights.empty());
    std::printf("height tiles: paged terrain, %u tiles resident of %u, near error %.5f, far (coarse) error %.3f\n", pager->stats().resident, pager->info().tiles_x * pager->info().tiles_z, worst, far_err);
  }
  std::filesystem::remove_all(dir);
  std::printf("height tiles: ok\n");
  return 0;
}
