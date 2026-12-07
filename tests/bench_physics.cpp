// Physics benchmark (not a ctest): milliseconds per fixed step for a few heavy scenes.  bench_physics [scene] [steps]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "physics/physics.h"
using namespace ignis;

static uint32_t rng_state = 12345;
static float rnd() { rng_state = rng_state * 1664525u + 1013904223u; return float(rng_state >> 8) / float(1 << 24); }

static Entity add(World& w, float x, float y, float z, float h, bool sphere, bool dynamic) {
  Entity e = w.create();
  Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z;
  Collider c; c.size[0] = c.size[1] = c.size[2] = h;
  if (sphere) c.shape = uint32_t(ColliderShape::Sphere);
  w.add(e, t); w.add(e, c);
  if (dynamic) { RigidBody rb; w.add(e, rb); }
  return e;
}

// Best of 5 chunks (the machine running this is rarely quiet).
static double time_steps(PhysicsWorld& p, World& w, int n) {
  double best = 1e30;
  const int chunk = n / 5 > 0 ? n / 5 : 1;
  for (int c = 0; c < 5; ++c) {
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < chunk; ++i) p.step(w, 1.f / 120);
    best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / chunk);
  }
  return best;
}

int main(int argc, char** argv) {
  int which = argc > 1 ? std::atoi(argv[1]) : 0, steps = argc > 2 ? std::atoi(argv[2]) : 120;
  if (which == 0 || which == 1) {  // scattered static scenery + a rain of mixed bodies
    World w; PhysicsWorld p;
    add(w, 0, -0.5f, 0, 1.f, false, false);
    for (int i = 0; i < 5000; ++i) add(w, (rnd() - .5f) * 200, 0.5f + 2 * rnd(), (rnd() - .5f) * 200, 0.5f, false, false);
    for (int i = 0; i < 2000; ++i) add(w, (rnd() - .5f) * 60, 3 + rnd() * 40, (rnd() - .5f) * 60, 0.3f + 0.2f * rnd(), i & 1, true);
    p.step(w, 1.f / 120);
    std::printf("rain   (5000 static, 2000 dynamic): %.2f ms/step over %d steps after warmup\n", time_steps(p, w, steps), steps);
  }
  if (which == 0 || which == 2) {  // a settled heap: lots of resting contacts
    World w; PhysicsWorld p;
    Transform ft; ft.position[1] = -0.5f; ft.scale[0] = ft.scale[2] = 100;
    Entity f = w.create(); w.add(f, ft); w.add(f, Collider{});
    for (int y = 0; y < 20; ++y)
      for (int x = 0; x < 12; ++x)
        for (int z = 0; z < 12; ++z) add(w, (x - 6) * 1.05f, 0.5f + y * 1.02f, (z - 6) * 1.05f, 0.5f, false, true);
    for (int i = 0; i < 240; ++i) p.step(w, 1.f / 120);  // let it settle / fall asleep partially
    std::printf("heap   (2880 stacked boxes):          %.2f ms/step over %d steps\n", time_steps(p, w, steps), steps);
  }
  return 0;
}
