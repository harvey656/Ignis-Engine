#include <memory>
#include <string>
#include <stdexcept>
#include <vector>

#include "check.h"
#include "render/backend.h"
#include "render/render_graph.h"
using namespace ignis;

int main() {
  {  // present modes: names and parsing (case-insensitive aliases, nothing else)
    PresentMode m = PresentMode::Off;
    CHECK(parse_present_mode("vsync", &m) && m == PresentMode::VSync);
    CHECK(parse_present_mode("ON", &m) && m == PresentMode::VSync);
    CHECK(parse_present_mode("Mailbox", &m) && m == PresentMode::Fast);
    CHECK(parse_present_mode("fast", &m) && m == PresentMode::Fast);
    CHECK(parse_present_mode("immediate", &m) && m == PresentMode::Off);
    CHECK(parse_present_mode("off", &m) && m == PresentMode::Off);
    CHECK(!parse_present_mode("of", &m) && !parse_present_mode("offf", &m) && !parse_present_mode("", &m) && !parse_present_mode(nullptr, &m));
    for (PresentMode x : {PresentMode::VSync, PresentMode::Fast, PresentMode::Off}) CHECK(parse_present_mode(present_mode_name(x), &m) && m == x);
  }

  RenderGraph g;
  auto backbuffer = g.import_resource("backbuffer");
  auto gbufA = g.create_transient("gbufA", 8 << 20);
  auto gbufB = g.create_transient("gbufB", 8 << 20);
  auto lit = g.create_transient("lit", 16 << 20);
  auto bloom = g.create_transient("bloom", 4 << 20);
  auto unused = g.create_transient("shadowUnused", 32 << 20);
  auto ssao = g.create_transient("ssao", 4 << 20);

  std::vector<std::string> ran;
  auto exec = [&](PassContext& c) { ran.push_back(c.pass_name); };

  g.add_pass("gbuffer", QueueType::Graphics, [&](PassBuilder& b) { b.write(gbufA); b.write(gbufB); }, exec);
  g.add_pass("deadShadow", QueueType::Graphics, [&](PassBuilder& b) { b.write(unused); }, exec);  // culled
  g.add_pass("ssao", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(gbufA); b.write(ssao, Usage::StorageWrite); }, exec);
  g.add_pass("lighting", QueueType::Graphics, [&](PassBuilder& b) { b.read(gbufA); b.read(gbufB); b.read(ssao); b.write(lit); }, exec);
  g.add_pass("bloom", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(lit); b.write(bloom, Usage::StorageWrite); }, exec);
  g.add_pass("tonemap", QueueType::Graphics, [&](PassBuilder& b) { b.read(lit); b.read(bloom); b.write(backbuffer); }, exec);

  CompiledGraph plan = g.compile();
  CHECK(plan.culled.size() == 1 && g.pass_name(plan.culled[0]) == "deadShadow");
  CHECK(plan.order.size() == 5);
  CHECK(plan.resource_slot[unused.id] == -1);

  // aliasing: gbuf lifetimes end before bloom starts -> bloom reuses an earlier block
  CHECK(plan.aliased_bytes < plan.naive_bytes);
  CHECK(plan.naive_bytes == (8u + 8 + 16 + 4 + 4) * (1u << 20));

  // cross-queue barrier exists (gbuffer[gfx] -> ssao[compute])
  bool cross = false;
  for (auto& b : plan.barriers) cross |= b.cross_queue;
  CHECK(cross);

  // ssao (compute) is independent of nothing here except gbuffer; bloom depends on lighting -> no overlap with lighting
  for (auto [c, gp] : plan.async_overlap) CHECK(g.pass_name(c) != g.pass_name(gp));

  std::unique_ptr<IRenderBackend> be(create_null_backend());
  g.execute(plan, *be);
  CHECK(ran.size() == 5 && ran.front() == "gbuffer" && ran.back() == "tonemap");
  CHECK(be->stats().frames == 1 && be->stats().passes == 5 && be->stats().barriers == plan.transitions.size());

  // transitions: gbufA is written (Undefined->ColorTarget) then read by ssao (ColorTarget->ShaderRead)
  bool saw_write = false, saw_read = false;
  for (auto& t : plan.transitions) {
    if (t.resource == gbufA.id && t.from == Usage::Undefined && t.to == Usage::ColorTarget) saw_write = true;
    if (t.resource == gbufA.id && t.from == Usage::ColorTarget && t.to == Usage::ShaderRead) saw_read = true;
  }
  CHECK(saw_write && saw_read);
  CHECK(plan.resource_usage[gbufA.id] == (usage_bit(Usage::ColorTarget) | usage_bit(Usage::ShaderRead)));

  // imported resource with a final state gets a trailing transition
  {
    RenderGraph pg;
    auto sc = pg.import_resource("swapchain", Usage::Undefined, Usage::Present);
    auto img = pg.create_image("hdr", {64, 64, Format::RGBA16_FLOAT});
    pg.add_pass("a", QueueType::Graphics, [&](PassBuilder& b) { b.write(img, Usage::ColorTarget); }, nullptr);
    pg.add_pass("b", QueueType::Graphics, [&](PassBuilder& b) { b.read(img); b.write(sc, Usage::ColorTarget); }, nullptr);
    auto pp = pg.compile();
    CHECK(pp.transitions.back().pass == kFinalPass && pp.transitions.back().to == Usage::Present);
    CHECK(pp.naive_bytes == 64 * 64 * 8);
    auto pp2 = pg.compile();
    CHECK(pp.signature == pp2.signature);
    RenderGraph pg2;  // different image size => different signature
    auto sc2 = pg2.import_resource("swapchain", Usage::Undefined, Usage::Present);
    auto img2 = pg2.create_image("hdr", {128, 64, Format::RGBA16_FLOAT});
    pg2.add_pass("a", QueueType::Graphics, [&](PassBuilder& b) { b.write(img2, Usage::ColorTarget); }, nullptr);
    pg2.add_pass("b", QueueType::Graphics, [&](PassBuilder& b) { b.read(img2); b.write(sc2, Usage::ColorTarget); }, nullptr);
    CHECK(pg2.compile().signature != pp.signature);
  }

  // ---- buffers + async compute rules ----
  {
    auto throws = [](auto&& fn) { try { fn(); } catch (const std::runtime_error&) { return true; } return false; };
    // compute passes may not use graphics-only usages, imported resources, or buffers with image usages
    CHECK(throws([] {
      RenderGraph x; auto i = x.create_image("i", {4, 4, Format::RGBA8_UNORM}); auto bb = x.import_resource("bb");
      x.add_pass("c", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(i, Usage::ColorTarget); }, nullptr);
      x.add_pass("g", QueueType::Graphics, [&](PassBuilder& b) { b.read(i); b.write(bb, Usage::ColorTarget); }, nullptr);
      x.compile(); }));
    CHECK(throws([] {
      RenderGraph x; auto bb = x.import_resource("bb");
      x.add_pass("c", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(bb, Usage::StorageWrite); }, nullptr);
      x.compile(); }));
    CHECK(throws([] {
      RenderGraph x; auto buf = x.create_buffer("b", 64); auto bb = x.import_resource("bb");
      x.add_pass("w", QueueType::Graphics, [&](PassBuilder& b) { b.write(buf, Usage::ColorTarget); b.write(bb, Usage::ColorTarget); }, nullptr);
      x.compile(); }));

    // compute -> graphics dependency produces a cross-queue barrier and wait_on/signals via the null backend
    RenderGraph x;
    auto bb = x.import_resource("bb", Usage::Undefined, Usage::Present);
    auto buf = x.create_buffer("particles", 4096);
    auto other = x.create_buffer("other", 4096);
    x.add_pass("sim", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(buf, Usage::StorageWrite); }, nullptr);
    x.add_pass("indep", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(other, Usage::StorageWrite); }, nullptr);
    x.add_pass("draw", QueueType::Graphics, [&](PassBuilder& b) { b.read(buf, Usage::StorageRead); b.write(bb, Usage::ColorTarget); }, nullptr);
    x.add_pass("use_other", QueueType::Graphics, [&](PassBuilder& b) { b.read(other, Usage::StorageRead); b.write(bb, Usage::ColorTarget); }, nullptr);
    auto xp = x.compile();
    int cross_count = 0;
    for (auto& b : xp.barriers) cross_count += b.cross_queue;
    CHECK(cross_count == 2);
    CHECK(xp.resource_queues[buf.id] == 3);  // both queues touch it
    std::unique_ptr<IRenderBackend> nb(create_null_backend());
    x.execute(xp, *nb);
    CHECK(nb->stats().cross_queue_waits == 2);

    // alias safety across queues: t1 (graphics) and t2 (compute) are adjacent in order but
    // independent => they run concurrently and MUST NOT share memory.
    RenderGraph y;
    auto bb2 = y.import_resource("bb", Usage::Undefined, Usage::Present);
    auto t1 = y.create_buffer("t1", 1024), t2 = y.create_buffer("t2", 1024);
    y.add_pass("g1", QueueType::Graphics, [&](PassBuilder& b) { b.write(t1, Usage::StorageWrite); }, nullptr);
    y.add_pass("c1", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(t2, Usage::StorageWrite); }, nullptr);
    y.add_pass("g2", QueueType::Graphics, [&](PassBuilder& b) { b.read(t1, Usage::StorageRead); b.read(t2, Usage::StorageRead); b.write(bb2, Usage::ColorTarget); }, nullptr);
    auto yp = y.compile();
    CHECK(yp.resource_slot[t1.id] != yp.resource_slot[t2.id]);

    // ...but same-queue sequential use may alias: u1 [c1,c2], u3 [c2,c3], u2 [c3,g] => u1 and u2 share a slot
    RenderGraph z;
    auto bb3 = z.import_resource("bb", Usage::Undefined, Usage::Present);
    auto u1 = z.create_buffer("u1", 1024), u2 = z.create_buffer("u2", 1024), u3 = z.create_buffer("u3", 1024);
    z.add_pass("c1", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(u1, Usage::StorageWrite); }, nullptr);
    z.add_pass("c2", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(u1, Usage::StorageRead); b.write(u3, Usage::StorageWrite); }, nullptr);
    z.add_pass("c3", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(u3, Usage::StorageRead); b.write(u2, Usage::StorageWrite); }, nullptr);
    z.add_pass("g", QueueType::Graphics, [&](PassBuilder& b) { b.read(u2, Usage::StorageRead); b.write(bb3, Usage::ColorTarget); }, nullptr);
    auto zp = z.compile();
    CHECK(zp.slots.size() == 2);
    CHECK(zp.resource_slot[u1.id] == zp.resource_slot[u2.id]);

    // write-after-read creates a dependency: the later writer must follow the earlier reader
    RenderGraph w;
    auto bb4 = w.import_resource("bb", Usage::Undefined, Usage::Present);
    auto buf4 = w.create_buffer("buf", 64);
    w.add_pass("init", QueueType::Graphics, [&](PassBuilder& b) { b.write(buf4, Usage::StorageWrite); }, nullptr);
    w.add_pass("reader", QueueType::Graphics, [&](PassBuilder& b) { b.read(buf4, Usage::StorageRead); b.write(bb4, Usage::ColorTarget); }, nullptr);
    w.add_pass("rewriter", QueueType::AsyncCompute, [&](PassBuilder& b) { b.write(buf4, Usage::StorageWrite); }, nullptr);
    w.add_pass("final", QueueType::Graphics, [&](PassBuilder& b) { b.read(buf4, Usage::StorageRead); b.write(bb4, Usage::ColorTarget); }, nullptr);
    auto wp = w.compile();
    bool war = false;
    for (auto& b : wp.barriers)
      if (b.resource == buf4.id && w.pass_name(b.from_pass) == "reader" && w.pass_name(b.to_pass) == "rewriter" && b.cross_queue) war = true;
    CHECK(war);
  }

  // invalid graph: read before write
  RenderGraph bad;
  auto t = bad.create_transient("t", 1);
  auto bb = bad.import_resource("bb");
  bad.add_pass("p", QueueType::Graphics, [&](PassBuilder& b) { b.read(t); b.write(bb); }, nullptr);
  bool threw = false;
  try { bad.compile(); } catch (const std::runtime_error&) { threw = true; }
  CHECK(threw);
  std::puts("render_graph OK");
}
