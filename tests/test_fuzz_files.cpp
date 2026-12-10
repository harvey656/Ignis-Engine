// Hardening: every file / payload reader must survive corrupt input (bit flips, truncation, random bytes) without crashing or over-allocating, and the streaming manager must
// hold its invariants under a threaded random workload. Deterministic (fixed seeds); run it under ASan/UBSan for the real value.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <atomic>
#include <random>
#include <thread>
#include <string>
#include <vector>

#include "check.h"
#include "stream/mesh_stream.h"
#include "stream/stream.h"
#include "terrain/scatter.h"
#include "terrain/terrain.h"
#include "terrain/voxel.h"
using namespace ignis;
using namespace ignis::stream;
using namespace ignis::terrain;

namespace {
using Bytes = std::vector<uint8_t>;
Bytes read_all(const std::string& p) { std::ifstream f(p, std::ios::binary); return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); }
void write_all(const std::string& p, const Bytes& b) { std::ofstream f(p, std::ios::binary | std::ios::trunc); f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size())); }

// A mutated copy: random bit flips, a truncation, a chunk of random bytes, or an overwritten header word.
Bytes mutate(const Bytes& src, std::mt19937& rng) {
  Bytes b = src;
  auto r = [&](size_t n) { return n ? size_t(rng() % n) : size_t(0); };
  switch (rng() % 5) {
    case 0: for (int i = 0, n = 1 + int(rng() % 8); i < n && !b.empty(); ++i) b[r(b.size())] ^= uint8_t(1u << (rng() % 8)); break;
    case 1: b.resize(r(b.size() + 1)); break;
    case 2: for (size_t i = 0, n = 1 + r(32); i < n && !b.empty(); ++i) b[r(b.size())] = uint8_t(rng()); break;
    case 3: if (b.size() >= 4) { size_t o = r(std::min<size_t>(b.size() - 3, 40)); uint32_t v = (rng() & 1) ? 0xffffffffu : uint32_t(rng()); for (int k = 0; k < 4; ++k) b[o + k] = uint8_t(v >> (8 * k)); } break;
    default: { Bytes rnd(r(256)); for (auto& x : rnd) x = uint8_t(rng()); b = rnd; }
  }
  return b;
}

constexpr int kIter = 1500;

void fuzz_pack() {
  std::string p = "fuzz_pack.tmp";
  std::vector<PackEntry> es;
  for (ResourceId id = 1; id <= 4; ++id) { PackEntry e; e.id = id; for (int l = 0; l < 3; ++l) e.levels.push_back(Bytes(size_t(40 >> l) + 3, uint8_t(id + l))); es.push_back(e); }
  CHECK(write_pack(p, es));
  Bytes good = read_all(p);
  { PackSource s; CHECK(s.open(p)); Bytes o; CHECK(s.load(2, 1, &o)); CHECK(o.size() == 23); }
  std::mt19937 rng(1);
  int opened = 0;
  for (int i = 0; i < kIter; ++i) {
    write_all(p, mutate(good, rng));
    PackSource s;
    if (!s.open(p)) continue;
    ++opened;
    for (ResourceId id = 0; id <= 5; ++id) for (uint32_t l = 0; l < s.level_count(id) + 1; ++l) { Bytes o; if (s.load(id, l, &o)) CHECK(o.size() == s.level_bytes(id, l)); }
  }
  std::remove(p.c_str());
  std::printf("  pack: %d/%d mutated files still opened\n", opened, kIter);
}

void fuzz_mask() {
  std::string p = "fuzz_mask.tmp";
  ScatterMask m; m.reset(9, 7, 64.f, 48.f, true); m.paint(30, 20, 10, -1.f, 0.5f);
  std::string err; CHECK(save_scatter_mask(m, p, &err));
  Bytes good = read_all(p);
  std::mt19937 rng(2);
  for (int i = 0; i < kIter; ++i) {
    write_all(p, mutate(good, rng));
    ScatterMask o; std::string e;
    if (load_scatter_mask(&o, p, &e)) { CHECK(o.valid()); (void)o.sample(1.f, 2.f); (void)o.sample(-1e9f, 1e9f); }
  }
  std::remove(p.c_str());
}

void fuzz_voxel() {
  std::string p = "fuzz_vox.tmp";
  VoxelVolume v; v.resize(6, 5, 4, 0.5f);
  for (int i = 0; i < 40; ++i) v.set(i % 6, (i / 6) % 5, i % 4, uint8_t(1 + i % 3));
  std::string err; CHECK(save_voxel_file(v, p, &err));
  Bytes good = read_all(p);
  std::mt19937 rng(3);
  for (int i = 0; i < kIter; ++i) {
    write_all(p, mutate(good, rng));
    VoxelVolume o; std::string e;
    if (load_voxel_file(&o, p, &e)) { CHECK(o.valid()); }
  }
  std::remove(p.c_str());
}

void fuzz_splat() {
  std::string p = "fuzz_splat.tmp";
  TerrainData d; d.hf = Heightfield(8, 6, 1.f);
  d.splat.assign(size_t(8) * 6 * 4, 0);
  for (size_t i = 0; i < d.splat.size(); i += 4) d.splat[i] = 255;
  write_all(p, d.splat);
  Bytes good = d.splat;
  std::mt19937 rng(4);
  for (int i = 0; i < kIter; ++i) {
    write_all(p, mutate(good, rng));
    TerrainData t; t.hf = Heightfield(8, 6, 1.f); std::string e;
    if (load_splat_file(p, &t, &e)) {
      CHECK(t.splat.size() == good.size());
      for (size_t k = 0; k < t.splat.size(); k += 4) CHECK(int(t.splat[k]) + t.splat[k + 1] + t.splat[k + 2] + t.splat[k + 3] == 255);
    }
  }
  std::remove(p.c_str());
}

void fuzz_mesh_lod() {
  MeshLod l;
  for (int i = 0; i < 6; ++i) { Vertex v{}; v.pos[0] = float(i); l.vertices.push_back(v); }
  l.indices = {0, 1, 2, 2, 1, 3, 3, 4, 5};
  l.ranges = {0, 6, 6, 3};
  Bytes good = l.serialize();
  { MeshLod o; CHECK(o.deserialize(good)); CHECK(o.indices == l.indices && o.ranges == l.ranges); }
  std::mt19937 rng(5);
  for (int i = 0; i < kIter * 4; ++i) {
    MeshLod o;
    if (o.deserialize(mutate(good, rng))) {
      CHECK(o.indices.size() % 3 == 0);
      for (uint32_t ix : o.indices) CHECK(ix < o.vertices.size());
      for (size_t k = 0; k + 1 < o.ranges.size(); k += 2) CHECK(size_t(o.ranges[k]) + o.ranges[k + 1] <= o.indices.size());
    }
  }
}

void fuzz_cluster_level() {
  ClusterLevel l;
  l.vertex_base = 4;
  for (int i = 0; i < 6; ++i) { Vertex v{}; v.pos[0] = float(i); l.vertices.push_back(v); }
  l.indices = {0, 1, 4, 4, 5, 9, 9, 8, 7};
  for (int k = 0; k < 3; ++k) { ClusterLevel::Rec r; r.info = {}; r.info.first_index = uint32_t(k * 3); r.info.index_count = 3; r.submesh = uint32_t(k / 2); r.level = 1; l.clusters.push_back(r); }
  Bytes good = l.serialize();
  { ClusterLevel o; CHECK(o.deserialize(good)); CHECK(o.indices == l.indices); }
  std::mt19937 rng(6);
  for (int i = 0; i < kIter * 4; ++i) {
    ClusterLevel o;
    if (o.deserialize(mutate(good, rng))) {
      CHECK(o.indices.size() % 3 == 0);
      for (uint32_t ix : o.indices) CHECK(ix < o.vertex_base + o.vertices.size());
      for (const auto& r : o.clusters) CHECK(size_t(r.info.first_index) + r.info.index_count <= o.indices.size());
    }
  }
}

// A source that fails some loads and jitters the timing.
class FlakySource : public Source {
 public:
  bool load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) override {
    uint32_t h = uint32_t(id * 2654435761u) ^ (level * 40503u) ^ (n_++ * 2246822519u);
    if (h % 17 == 0) return false;
    if (h % 5 == 0) std::this_thread::yield();
    out->assign(size_t(1024) << (2 * (3 - std::min<uint32_t>(level, 3))) >> 4, uint8_t(level));
    return true;
  }
 private:
  std::atomic<uint32_t> n_{0};
};

void stress_manager(uint32_t workers) {
  FlakySource src;
  ManagerOptions o; o.workers = workers; o.budget_bytes = 300000; o.max_requests_per_update = 16;
  Manager m(&src, o);
  std::mt19937 rng(7 + workers);
  const int kRes = 60;
  std::vector<ResourceDesc> descs;
  std::vector<char> live(kRes + 1, 0);
  auto make = [&](ResourceId id) {
    ResourceDesc d; d.id = id; d.baseline = 3;
    for (uint32_t l = 0; l < 4; ++l) d.level_bytes.push_back(std::max<uint64_t>((size_t(1024) << (2 * (3 - l))) >> 4, 1));
    return d;
  };
  for (ResourceId id = 1; id <= kRes; ++id) { descs.push_back(make(id)); }
  uint64_t evicted_events = 0, loaded_events = 0;
  for (uint64_t frame = 1; frame <= 600; ++frame) {
    for (int k = 0; k < 20; ++k) {
      ResourceId id = 1 + rng() % kRes;
      switch (rng() % 8) {
        case 0: if (!live[id]) { m.add(descs[id - 1]); live[id] = 1; } break;
        case 1: if (live[id]) { m.remove(id); live[id] = 0; } break;
        default: m.demand(id, rng() % 3, float(rng() % 100) / 10.f);  // also demands unknown ids
      }
    }
    if (frame % 150 == 0) m.set_budget(frame % 300 ? 50000 : 400000);
    m.update(frame);
    StreamEvent e;
    while (m.poll(&e)) { if (e.kind == StreamEvent::Loaded) ++loaded_events; else ++evicted_events; }
    if (frame % 50 == 0) {
      m.wait_idle();
      m.update(frame);
      while (m.poll(&e)) { if (e.kind == StreamEvent::Loaded) ++loaded_events; else ++evicted_events; }
      m.wait_idle();
      StreamStats s = m.stats();
      CHECK(s.pending == 0);
      CHECK(s.resident_bytes <= s.budget_bytes);
      CHECK(s.loads_done + s.loads_failed <= s.loads_issued);
    }
  }
  m.wait_idle();
  StreamStats s = m.stats();
  CHECK(s.loads_issued > 0);
  CHECK(s.loads_failed > 0);
  CHECK(loaded_events > 0);
  std::printf("  manager(%u workers): %llu loads, %llu failed, %llu evictions\n", workers, (unsigned long long)s.loads_done, (unsigned long long)s.loads_failed, (unsigned long long)s.evictions);
}
}  // namespace

int main() {
  fuzz_pack();
  fuzz_mask();
  fuzz_voxel();
  fuzz_splat();
  fuzz_mesh_lod();
  fuzz_cluster_level();
  stress_manager(0);
  stress_manager(1);
  stress_manager(4);
  std::printf("fuzz ok\n");
  return 0;
}
