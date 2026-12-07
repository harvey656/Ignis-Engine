#include <set>

#include "check.h"
#include "core/ecs.h"
using namespace ignis;

struct Pos { float x, y, z; };
struct Vel { float x, y, z; };
struct Tag { char c; };

int main() {
  World w;
  Entity a = w.create(Pos{1, 2, 3}, Vel{1, 0, 0});
  Entity b = w.create(Pos{4, 5, 6});
  CHECK(w.entity_count() == 2);
  CHECK(w.get<Pos>(a)->y == 2);
  CHECK(w.has<Vel>(a) && !w.has<Vel>(b));

  // add component migrates archetype and preserves data
  w.add(b, Vel{0, 1, 0});
  CHECK(w.get<Pos>(b)->z == 6 && w.get<Vel>(b)->y == 1);
  CHECK(w.get<Pos>(a)->x == 1);  // `a` survives swap-remove fix-up

  // iteration
  int n = 0;
  w.each<Pos, Vel>([&](Entity, Pos& p, Vel& v) { p.x += v.x + v.y; ++n; });
  CHECK(n == 2);
  CHECK(w.get<Pos>(a)->x == 2 && w.get<Pos>(b)->x == 5);

  // remove
  w.remove<Vel>(a);
  CHECK(!w.has<Vel>(a) && w.get<Pos>(a)->x == 2);

  // destroy + generation check
  w.destroy(a);
  CHECK(!w.alive(a));
  Entity c = w.create(Tag{'x'});
  CHECK(c.index == a.index && c.generation != a.generation);  // slot reused, old handle stale
  CHECK(!w.alive(a) && w.alive(c));
  CHECK(w.get<Pos>(b)->x == 5);

  // large parallel iteration, mixed archetypes
  World big;
  JobSystem js(4);
  std::set<uint32_t> dummy;
  for (int i = 0; i < 50000; ++i) {
    Entity e = big.create(Pos{float(i), 0, 0});
    if (i % 3 == 0) big.add(e, Vel{1, 1, 1});
  }
  big.each_parallel<Pos, Vel>(js, [](Entity, Pos& p, Vel& v) { p.y += v.y; });
  size_t moved = 0;
  big.each<Pos>([&](Entity, Pos& p) { moved += p.y == 1; });
  CHECK(moved == 16667);
  CHECK(big.archetype_count() >= 3);
  std::puts("ecs OK");
}
