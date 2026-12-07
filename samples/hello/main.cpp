// Headless smoke demo: ECS + jobs + render graph through the null backend.
#include <chrono>
#include <cstdio>
#include <memory>

#include "core/ecs.h"
#include "render/render_graph.h"
using namespace ignis;

struct Position { float x, y, z; };
struct Velocity { float x, y, z; };

int main() {
  JobSystem jobs;
  World world;
  for (int i = 0; i < 1'000'000; ++i) world.create(Position{0, 0, 0}, Velocity{1, 0.5f, 0.25f});

  auto t0 = std::chrono::steady_clock::now();
  for (int frame = 0; frame < 60; ++frame)
    world.each_parallel<Position, Velocity>(jobs, [](Entity, Position& p, const Velocity& v) {
      p.x += v.x * 0.016f; p.y += v.y * 0.016f; p.z += v.z * 0.016f;
    }, 4096);
  auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::printf("%u workers, 1M entities x 60 steps: %.2f ms/step\n", jobs.worker_count(), ms / 60);

  RenderGraph g;
  auto bb = g.import_resource("backbuffer");
  auto hdr = g.create_transient("hdr", 16 << 20);
  g.add_pass("scene", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr); }, nullptr);
  g.add_pass("tonemap", QueueType::Graphics, [&](PassBuilder& b) { b.read(hdr); b.write(bb); }, nullptr);
  auto plan = g.compile();
  std::unique_ptr<IRenderBackend> be(create_null_backend());
  g.execute(plan, *be);
  std::printf("render graph: %zu passes, %zu barriers, backend=%s\n", plan.order.size(), plan.barriers.size(), be->name());
}
