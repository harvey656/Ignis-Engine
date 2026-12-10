// Tiled, streamable heightfield storage. A big terrain does not have to sit in memory as one dense grid: write_height_tiles() cuts a heightfield into square tiles of
// 16-bit samples in one file (IHTL), plus a coarse whole-terrain grid that stays in memory. A HeightPager opens the file, loads tiles on a worker thread on request and keeps
// the most recently used ones; Heightfield::attach_pager() makes a Heightfield read through it: a sample in a resident tile is exact (to the 16-bit quantisation), any other
// sample is interpolated from the coarse grid, so every query (height_at, normal_at, raycast, range ...) works at any time - blurry where the tile is not loaded yet.
//
// File layout (little endian):  "IHTL" | u32 version(1) | u32 width, height (samples) | f32 cell | u32 tile_cells | u32 coarse_step | f32 base, scale | u32 tiles_x, tiles_z |
//   coarse grid: cw * ch f32 (sample positions min(k * coarse_step, last)) | tile table: tiles_x * tiles_z * { u64 offset, u32 bytes, f32 lo, f32 hi } | tile payloads.
// Tile (tx, tz) covers samples [tx * tile_cells, min((tx + 1) * tile_cells, width - 1)] in x (and the same in z): neighbouring tiles share their edge samples. Its payload is
// (nx + 1) * (nz + 1) u16 values, row-major; height = base + scale * v / 65535.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ignis::terrain {

class Heightfield;

struct HeightTileInfo {
  uint32_t width = 0, height = 0;   // samples
  float cell = 1.f;
  uint32_t tile_cells = 0, coarse_step = 0;
  float base = 0.f, scale = 1.f;
  uint32_t tiles_x = 0, tiles_z = 0, coarse_w = 0, coarse_h = 0;
};

// Cuts `hf` (a dense heightfield) into tiles. Heights are quantised to 16 bits over [min, max] of the whole field (error <= (max - min) / 131070).
bool write_height_tiles(const Heightfield& hf, const std::string& path, uint32_t tile_cells, uint32_t coarse_step, std::string* err);

struct HeightPagerStats {
  uint32_t resident = 0, pending = 0, budget = 0;
  uint64_t loads = 0, evictions = 0, failures = 0, bytes_resident = 0;
};

class HeightPager {
 public:
  static std::shared_ptr<HeightPager> open(const std::string& path, std::string* err);
  ~HeightPager();
  HeightPager(const HeightPager&) = delete;
  HeightPager& operator=(const HeightPager&) = delete;

  const HeightTileInfo& info() const { return info_; }
  // Main thread only (like everything below except the worker): the height at sample (i, j) - exact in a resident tile, coarse interpolation elsewhere.
  float sample(uint32_t i, uint32_t j) const;
  uint32_t tile_index(uint32_t tx, uint32_t tz) const { return tz * info_.tiles_x + tx; }
  bool tile_resident(uint32_t tx, uint32_t tz) const { return !tiles_[tile_index(tx, tz)].data.empty(); }
  bool region_resident(uint32_t i0, uint32_t j0, uint32_t i1, uint32_t j1) const;   // every tile the inclusive sample rectangle touches is loaded
  void tile_samples(uint32_t tx, uint32_t tz, uint32_t* i0, uint32_t* j0, uint32_t* i1, uint32_t* j1) const;   // inclusive sample rectangle of a tile
  void tile_range(uint32_t tx, uint32_t tz, float* lo, float* hi) const;   // the tile's lowest / highest height (from the table, loaded or not)

  // Asks for a tile to be loaded (no-op when loaded or already requested) and marks it as used now (so it is the last to be evicted).
  void request(uint32_t tx, uint32_t tz);
  void touch(uint32_t tx, uint32_t tz);
  void set_budget(uint32_t max_resident_tiles) { budget_ = max_resident_tiles; }   // 0 = unlimited
  struct Update { std::vector<uint32_t> arrived, evicted; };   // tile indices
  // Installs the tiles the worker finished and evicts least-recently-used ones beyond the budget. Call once per frame.
  Update poll();
  void wait_idle();   // blocks until every requested tile arrived (tests); poll() afterwards installs them
  HeightPagerStats stats() const;

 private:
  HeightPager() = default;
  struct Tile { std::vector<float> data; uint64_t used = 0; bool requested = false; float lo = 0, hi = 0; uint64_t offset = 0; uint32_t bytes = 0; };
  struct Loaded { uint32_t index; std::vector<float> data; bool ok; };
  void worker_main();
  bool decode_tile(std::ifstream& f, uint32_t index, std::vector<float>* out) const;
  float coarse_sample(uint32_t i, uint32_t j) const;

  HeightTileInfo info_;
  std::string path_;
  std::vector<float> coarse_;
  std::vector<Tile> tiles_;
  uint64_t tick_ = 0;
  uint32_t budget_ = 0, resident_ = 0;
  uint64_t loads_ = 0, evictions_ = 0, failures_ = 0, bytes_resident_ = 0;
  // worker
  mutable std::mutex m_;
  std::condition_variable cv_, idle_cv_;
  std::vector<uint32_t> queue_;
  std::vector<Loaded> done_;
  uint32_t inflight_ = 0;
  bool stop_ = false;
  std::thread worker_;
};

}  // namespace ignis::terrain
