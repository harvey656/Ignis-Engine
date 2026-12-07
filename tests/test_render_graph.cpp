#include <memory>
#include <string>
#include <vector>

#include "check.h"
#include "render/render_graph.h"
using namespace ignis;

int main() {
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
  g.add_pass("ssao", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(gbufA); b.write(ssao); }, exec);
  g.add_pass("lighting", QueueType::Graphics, [&](PassBuilder& b) { b.read(gbufA); b.read(gbufB); b.read(ssao); b.write(lit); }, exec);
  g.add_pass("bloom", QueueType::AsyncCompute, [&](PassBuilder& b) { b.read(lit); b.write(bloom); }, exec);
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
  CHECK(be->stats().frames == 1 && be->stats().passes == 5 && be->stats().barriers == plan.barriers.size());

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
