// Ignis job system: work-stealing task scheduler with counter-based joins.
//
// Status: v0 runs jobs on a pool of OS threads. A waiting thread *helps*
// execute jobs instead of blocking (so nested parallelism cannot deadlock).
// True stackful fibers (suspend a job mid-flight) are a planned upgrade; the
// public API (submit/Counter/wait/parallel_for) is designed not to change.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace ignis {

class JobSystem {
public:
  using Job = std::function<void()>;

  // Join primitive: incremented on submit, decremented when the job finishes.
  struct Counter {
    std::atomic<int64_t> value{0};
    bool done() const { return value.load(std::memory_order_acquire) == 0; }
  };

  // threads == 0 -> hardware_concurrency() workers.
  explicit JobSystem(uint32_t threads = 0);
  ~JobSystem();
  JobSystem(const JobSystem&) = delete;
  JobSystem& operator=(const JobSystem&) = delete;

  uint32_t worker_count() const { return worker_count_; }

  // Schedule a job. `counter` (optional) is incremented now and decremented on completion.
  void submit(Job job, Counter* counter = nullptr);

  // Block until counter hits zero, executing other jobs in the meantime.
  void wait(Counter& counter);

  // Split [0,count) into chunks of >= grain and run fn(begin,end) on each. Blocks until done.
  void parallel_for(size_t count, size_t grain, const std::function<void(size_t, size_t)>& fn);

private:
  struct Task {
    Job fn;
    Counter* counter;
  };
  struct Queue {
    std::mutex m;
    std::deque<Task> q;
  };

  bool try_run_one(uint32_t self);
  void worker_main(uint32_t index);

  std::vector<std::unique_ptr<Queue>> queues_;  // one per worker + one shared "external" queue (last)
  uint32_t worker_count_ = 0;  // fixed before any thread starts (workers read it concurrently)
  std::vector<std::thread> workers_;
  std::atomic<int64_t> pending_{0};
  std::atomic<bool> stop_{false};
  std::atomic<uint32_t> rr_{0};
  std::mutex sleep_m_;
  std::condition_variable sleep_cv_;
};

}  // namespace ignis
