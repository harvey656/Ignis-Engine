#include <atomic>
#include <numeric>
#include <vector>

#include "check.h"
#include "core/jobs.h"
using namespace ignis;

int main() {
  JobSystem js(4);
  CHECK(js.worker_count() == 4);

  // parallel_for covers every index exactly once
  std::vector<std::atomic<int>> hits(100000);
  js.parallel_for(hits.size(), 256, [&](size_t b, size_t e) {
    for (size_t i = b; i < e; ++i) hits[i].fetch_add(1);
  });
  for (auto& h : hits) CHECK(h.load() == 1);

  // counter join
  std::atomic<int> sum{0};
  JobSystem::Counter c;
  for (int i = 1; i <= 1000; ++i) js.submit([&sum, i] { sum += i; }, &c);
  js.wait(c);
  CHECK(sum.load() == 500500);

  // nested parallelism must not deadlock (waiter helps)
  std::atomic<int> inner{0};
  js.parallel_for(64, 1, [&](size_t, size_t) {
    js.parallel_for(64, 1, [&](size_t b, size_t e) { inner += static_cast<int>(e - b); });
  });
  CHECK(inner.load() == 64 * 64);

  // single-worker system still completes nested work
  JobSystem one(1);
  std::atomic<int> n{0};
  one.parallel_for(32, 1, [&](size_t, size_t) { one.parallel_for(8, 1, [&](size_t b, size_t e) { n += int(e - b); }); });
  CHECK(n.load() == 256);
  std::puts("jobs OK");
}
