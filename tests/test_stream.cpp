// Streaming (stream/stream.h, texture_stream.h): manager budget / priority / throttles / eviction / ordering (inline and threaded), pack round trip, texture mip streaming.
#include <cmath>
#include <cstdio>
#include <vector>

#include "check.h"
#include "stream_checks.h"
#include "stream/stream.h"
#include "stream/texture_stream.h"
using namespace ignis;
using namespace ignis::stream;

namespace {
ResourceDesc desc(ResourceId id, uint32_t levels, uint32_t baseline, uint64_t top_bytes) {
  ResourceDesc d; d.id = id; d.baseline = baseline;
  for (uint32_t l = 0; l < levels; ++l) d.level_bytes.push_back(std::max<uint64_t>(top_bytes >> (2 * l), 1));
  return d;
}
void fill(MemorySource& s, const ResourceDesc& d) {
  for (uint32_t l = 0; l < d.levels(); ++l) s.set(d.id, l, std::vector<uint8_t>(d.level_bytes[l], uint8_t(l)));
}
void drain(Manager& m, std::vector<StreamEvent>* out) { StreamEvent e; while (m.poll(&e)) out->push_back(std::move(e)); }

void test_manager(uint32_t workers) {
  MemorySource src;
  ManagerOptions o; o.workers = workers; o.budget_bytes = 1 << 20;
  Manager m(&src, o);
  ResourceDesc a = desc(1, 4, 3, 4096 * 64);  // levels 0..2 streamed
  fill(src, a); m.add(a);
  CHECK(m.resident_level(1) == 3);
  m.demand(1, 0, 1.f);
  std::vector<StreamEvent> ev;
  for (uint64_t f = 1; f < 40 && m.resident_level(1) != 0; ++f) { m.update(f); m.demand(1, 0, 1.f); m.wait_idle(); drain(m, &ev); m.update(f); }
  m.wait_idle(); drain(m, &ev);
  CHECK(m.resident_level(1) == 0);
  // events arrive coarse to fine
  uint32_t last = 99;
  for (auto& e : ev) if (e.kind == StreamEvent::Loaded) { CHECK(e.level < last); last = e.level; CHECK(e.data.size() == a.level_bytes[e.level]); }
  CHECK(last == 0);
  CHECK(m.stats().resident_bytes == a.level_bytes[0] + a.level_bytes[1] + a.level_bytes[2]);
  CHECK(m.stats().loads_done >= 3 && m.stats().load_ms >= m.stats().max_load_ms && m.stats().max_load_ms >= 0.0);   // the source's load() time is accounted
}

void test_budget_priority() {
  MemorySource src;
  ManagerOptions o; o.workers = 0; o.budget_bytes = 100;
  Manager m(&src, o);
  ResourceDesc hi = desc(1, 2, 1, 80), lo = desc(2, 2, 1, 80);
  fill(src, hi); fill(src, lo); m.add(hi); m.add(lo);
  for (uint64_t f = 1; f < 10; ++f) { m.demand(1, 0, 10.f); m.demand(2, 0, 1.f); m.update(f); std::vector<StreamEvent> e; drain(m, &e); }
  CHECK(m.resident_level(1) == 0);
  CHECK(m.resident_level(2) == 1);   // no room for both: the important one wins
  CHECK(m.stats().resident_bytes <= 100);
  // priorities swap: the other one takes over
  for (uint64_t f = 10; f < 30; ++f) { m.demand(1, 0, 1.f); m.demand(2, 0, 10.f); m.update(f); std::vector<StreamEvent> e; drain(m, &e); }
  CHECK(m.resident_level(2) == 0);
  CHECK(m.resident_level(1) == 1);
  CHECK(m.stats().evictions >= 1);
}

void test_idle_and_throttle() {
  MemorySource src;
  ManagerOptions o; o.workers = 0; o.max_requests_per_update = 1;
  auto pol = std::make_shared<BudgetPolicy>(); pol->idle_frames = 20; o.policy = pol;
  Manager m(&src, o);
  ResourceDesc a = desc(1, 4, 3, 4096);
  fill(src, a); m.add(a);
  m.demand(1, 0, 1.f); m.update(1);
  CHECK(m.stats().loads_issued == 1);  // throttled to one request per update
  for (uint64_t f = 2; f < 12; ++f) { m.demand(1, 0, 1.f); m.update(f); }
  CHECK(m.resident_level(1) == 0);
  for (uint64_t f = 12; f < 80; ++f) m.update(f);  // not demanded any more: back to the baseline
  CHECK(m.resident_level(1) == 3);
  CHECK(m.stats().resident_bytes == 0);
}

void test_failures() {
  MemorySource src;  // level 0 missing
  ManagerOptions o; o.workers = 0;
  Manager m(&src, o);
  ResourceDesc a = desc(1, 2, 1, 64);
  src.set(1, 1, std::vector<uint8_t>(16));
  m.add(a);
  m.demand(1, 0, 1.f); m.update(1);
  CHECK(m.stats().loads_failed >= 1);
  CHECK(m.resident_level(1) == 1);
  const uint64_t issued = m.stats().loads_issued;
  for (uint64_t f = 2; f < 20; ++f) { m.demand(1, 0, 1.f); m.update(f); }
  CHECK(m.stats().loads_issued == issued);  // backs off instead of retrying every frame
  src.set(1, 0, std::vector<uint8_t>(64));
  for (uint64_t f = 20; f < 200; ++f) { m.demand(1, 0, 1.f); m.update(f); }
  CHECK(m.resident_level(1) == 0);
}

void test_pack() {
  std::vector<PackEntry> es(2);
  es[0].id = 7; es[1].id = 9;
  for (int l = 0; l < 3; ++l) { es[0].levels.push_back(std::vector<uint8_t>(size_t(10 + l), uint8_t(l + 1))); es[1].levels.push_back(std::vector<uint8_t>(size_t(5 * (l + 1)), uint8_t(l + 50))); }
  const char* path = "test_stream.pak";
  CHECK(write_pack(path, es));
  PackSource p;
  CHECK(p.open(path));
  CHECK(p.has(7) && p.has(9) && !p.has(8));
  CHECK(p.level_count(9) == 3 && p.level_bytes(9, 2) == 15);
  std::vector<uint8_t> b;
  CHECK(p.load(7, 1, &b) && b == es[0].levels[1]);
  CHECK(p.load(9, 2, &b) && b == es[1].levels[2]);
  CHECK(!p.load(9, 3, &b) && !p.load(8, 0, &b));
  std::remove(path);
}

void test_texture() {
  TexScene s;
  const TextureData full = s.assets.textures[0];
  CHECK(full.mips.size() == 10);
  MemorySource src;
  for (uint32_t l = 0; l < full.mips.size(); ++l) src.set(100, l, full.mips[l]);
  ManagerOptions o; o.workers = 0; o.max_requests_per_update = 16;
  Manager m(&src, o);
  TextureStreamer ts(&m);
  CHECK(ts.add(s.assets, 0, 100, 64));
  CHECK(s.assets.textures[0].width == 64 && s.assets.textures[0].mips.size() == 7);
  const float proj_scale = 720.f / (2.f * std::tan(0.5f * 1.0f));
  uint64_t f = 1;
  auto run = [&](float dist, int n) { for (int i = 0; i < n; ++i) { DrawList dl = s.list(dist); ts.update(s.assets, dl, proj_scale, f++); } };
  run(2.f, 10);   // close: full resolution
  CHECK(ts.wanted_level(0) <= 1);
  CHECK(ts.resident_level(0) == ts.wanted_level(0));
  const TextureData& t = s.assets.textures[0];
  CHECK(t.mips.size() == full.mips.size() - ts.resident_level(0));
  CHECK(t.mips[0] == full.mips[ts.resident_level(0)]);          // exactly the source bytes
  CHECK(t.width == full.mip_width(ts.resident_level(0)));
  const uint32_t rev = t.revision;
  run(400.f, 20);   // far: still resident (not idle), but never asks for more than needed; no change in revision unless levels changed
  CHECK(ts.wanted_level(0) >= 4);
  run(400.f, 700);  // long idle at a distance: drops to the baseline
  CHECK(ts.resident_level(0) == 3);
  CHECK(t.mips.size() == 7 && t.width == 64);
  CHECK(t.revision > rev);
  // hints: pinned
  TextureHint h; h.pinned = true; ts.set_hint(0, h);
  run(400.f, 10);
  CHECK(ts.resident_level(0) == 0);
}
// Block-compressed textures stream whole levels as stored (level sizes in blocks), and keep a top level of whole 4x4 blocks resident.
void test_texture_bc() {
  TexScene s;
  TextureData& t0 = s.assets.textures[0];
  t0.format = TextureFormat::BC1;
  for (uint32_t l = 0; l < t0.mips.size(); ++l) t0.mips[l].assign(t0.level_bytes(l), uint8_t(l + 1));
  const TextureData full = t0;
  CHECK(full.mips[0].size() == 128 * 128 * 8 && full.mips.back().size() == 8);
  MemorySource src;
  for (uint32_t l = 0; l < full.mips.size(); ++l) src.set(100, l, full.mips[l]);
  src.set(100, 1, std::vector<uint8_t>(full.mips[1].size() * 4, 0));  // RGBA8-sized bytes for a BC level: ignored
  ManagerOptions o; o.workers = 0; o.max_requests_per_update = 16;
  Manager m(&src, o);
  TextureStreamer ts(&m);
  CHECK(ts.add(s.assets, 0, 100, 64));
  CHECK(s.assets.textures[0].width == 64 && s.assets.textures[0].mips.size() == 7);
  const float proj_scale = 720.f / (2.f * std::tan(0.5f * 1.0f));
  uint64_t f = 1;
  for (int i = 0; i < 10; ++i) { DrawList dl = s.list(2.f); ts.update(s.assets, dl, proj_scale, f++); }
  const TextureData& t = s.assets.textures[0];
  CHECK(ts.resident_level(0) == 2);   // level 1 came back the wrong size: a failed load, streaming stops below it
  CHECK(m.stats().loads_failed >= 1);
  CHECK(t.mips[0] == full.mips[2] && t.width == 128 && t.format == TextureFormat::BC1);
  // A small block-compressed texture whose next level is not whole blocks keeps its top level.
  SceneAssets a;
  TextureData sm;
  sm.width = 20; sm.height = 12; sm.format = TextureFormat::BC7;
  for (uint32_t l = 0; l < 5; ++l) sm.mips.push_back(std::vector<uint8_t>(sm.level_bytes(l), 1));
  a.textures.push_back(sm);
  TextureStreamer ts2(&m);
  CHECK(ts2.add(a, 0, 200, 1));
  CHECK(a.textures[0].width == 20 && a.textures[0].mips.size() == 5);
}
}  // namespace

int main() {
  test_manager(0);
  test_manager(3);
  test_budget_priority();
  test_idle_and_throttle();
  test_failures();
  test_pack();
  test_texture();
  test_texture_bc();
  std::printf("stream ok\n");
  return 0;
}
