#include "core/jobs.h"

#include <algorithm>

namespace ignis {

namespace {
constexpr uint32_t kNoWorker = ~0u;
thread_local JobSystem* t_owner = nullptr;
thread_local uint32_t t_index = kNoWorker;
}  // namespace

JobSystem::JobSystem(uint32_t threads) {
  if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
  worker_count_ = threads;
  for (uint32_t i = 0; i <= threads; ++i) queues_.push_back(std::make_unique<Queue>());
  workers_.reserve(threads);
  for (uint32_t i = 0; i < threads; ++i) workers_.emplace_back([this, i] { worker_main(i); });
}

JobSystem::~JobSystem() {
  stop_.store(true);
  { std::lock_guard<std::mutex> l(sleep_m_); }
  sleep_cv_.notify_all();
  for (auto& w : workers_) w.join();
}

void JobSystem::submit(Job job, Counter* counter) {
  if (counter) counter->value.fetch_add(1, std::memory_order_relaxed);
  const uint32_t n = worker_count();
  // Worker threads of this system push to their own queue; outsiders use the shared one.
  const uint32_t target = (t_owner == this && t_index != kNoWorker) ? t_index : n;
  {
    std::lock_guard<std::mutex> l(queues_[target]->m);
    queues_[target]->q.push_back({std::move(job), counter});
  }
  pending_.fetch_add(1, std::memory_order_release);
  { std::lock_guard<std::mutex> l(sleep_m_); }
  sleep_cv_.notify_one();
}

bool JobSystem::try_run_one(uint32_t self) {
  const uint32_t n = worker_count();
  Task task;
  bool got = false;
  // 1. own queue, LIFO (cache-warm)
  if (self < n) {
    std::lock_guard<std::mutex> l(queues_[self]->m);
    if (!queues_[self]->q.empty()) {
      task = std::move(queues_[self]->q.back());
      queues_[self]->q.pop_back();
      got = true;
    }
  }
  // 2. shared external queue then steal from others, FIFO (oldest = biggest work)
  if (!got) {
    const uint32_t start = rr_.fetch_add(1, std::memory_order_relaxed);
    for (uint32_t k = 0; k <= n && !got; ++k) {
      const uint32_t idx = (start + k) % (n + 1);
      if (idx == self) continue;
      std::lock_guard<std::mutex> l(queues_[idx]->m);
      if (!queues_[idx]->q.empty()) {
        task = std::move(queues_[idx]->q.front());
        queues_[idx]->q.pop_front();
        got = true;
      }
    }
  }
  if (!got) return false;
  pending_.fetch_sub(1, std::memory_order_acq_rel);
  task.fn();
  if (task.counter) task.counter->value.fetch_sub(1, std::memory_order_acq_rel);
  return true;
}

void JobSystem::worker_main(uint32_t index) {
  t_owner = this;
  t_index = index;
  for (;;) {
    if (try_run_one(index)) continue;
    std::unique_lock<std::mutex> l(sleep_m_);
    sleep_cv_.wait(l, [this] { return stop_.load() || pending_.load(std::memory_order_acquire) > 0; });
    if (stop_.load() && pending_.load() == 0) return;
  }
}

void JobSystem::wait(Counter& counter) {
  const uint32_t self = (t_owner == this) ? t_index : kNoWorker;
  while (!counter.done()) {
    if (!try_run_one(self)) std::this_thread::yield();
  }
}

void JobSystem::parallel_for(size_t count, size_t grain, const std::function<void(size_t, size_t)>& fn) {
  if (count == 0) return;
  grain = std::max<size_t>(grain, 1);
  if (count <= grain || worker_count() == 0) {
    fn(0, count);
    return;
  }
  Counter c;
  for (size_t b = 0; b < count; b += grain) {
    const size_t e = std::min(count, b + grain);
    submit([&fn, b, e] { fn(b, e); }, &c);
  }
  wait(c);
}

}  // namespace ignis
