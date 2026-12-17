// Resource streaming, as small interchangeable parts:
//   Source    where the bytes come from (a pack file, memory, a network cache, ...): load(id, level) -> bytes. Called on worker threads.
//   Policy    which levels of which resources should be resident, given the demand and a memory budget (BudgetPolicy is the default; replace it to change the strategy).
//   Manager   owns the residency bookkeeping, throttles and runs the loads (a worker pool, or inline), and reports what arrived / was dropped as events.
// A resource is a chain of levels, 0 = the most detailed (texture mips, mesh detail levels, audio chunks, ...). The coarsest levels are supplied by the owner when the resource is
// added (the always-there baseline); the manager streams the finer ones in and out. What a level *is* stays with the owner: TextureStreamer (stream/texture_stream.h) maps it to
// texture mips; anything else (meshes, sounds) can use the manager directly through add() / demand() / poll().
#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ignis::stream {

using ResourceId = uint64_t;

class Source {
 public:
  virtual ~Source() = default;
  // Fills `out` with the bytes of one level; false = unavailable. Must be thread-safe.
  virtual bool load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) = 0;
};

// Levels held in memory.
class MemorySource : public Source {
 public:
  void set(ResourceId id, uint32_t level, std::vector<uint8_t> bytes);
  bool load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) override;
  uint64_t loads() const { std::lock_guard<std::mutex> l(m_); return loads_; }

 private:
  mutable std::mutex m_;
  std::unordered_map<uint64_t, std::vector<uint8_t>> data_;  // key: id * 64 + level
  uint64_t loads_ = 0;
};

// A single-file container of levels ("IPAK"): written once, read by offset, so loading a level touches only its bytes.
struct PackEntry {
  ResourceId id = 0;
  std::vector<std::vector<uint8_t>> levels;  // level 0 first
};
bool write_pack(const std::string& path, const std::vector<PackEntry>& entries);
class PackSource : public Source {
 public:
  PackSource() = default;
  bool open(const std::string& path);                 // reads the directory only
  bool has(ResourceId id) const { return dir_.count(id) != 0; }
  uint32_t level_count(ResourceId id) const;
  uint64_t level_bytes(ResourceId id, uint32_t level) const;
  bool load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) override;

 private:
  struct Loc { uint64_t offset, size; };
  std::string path_;
  std::unordered_map<ResourceId, std::vector<Loc>> dir_;
  std::mutex m_;
};

struct ResourceDesc {
  ResourceId id = 0;
  std::vector<uint64_t> level_bytes;  // level 0 first
  uint32_t baseline = 0;              // the owner holds levels >= baseline already (never evicted); the manager streams levels [0, baseline)
  bool exact_sizes = false;           // level_bytes are exact: a load of any other size counts as failed (else they are estimates for the budget)
  uint32_t levels() const { return uint32_t(level_bytes.size()); }
};

// What the policy sees of one resource.
struct PolicyEntry {
  ResourceId id = 0;
  const ResourceDesc* desc = nullptr;
  uint32_t resident = 0;      // finest level resident now
  uint32_t wanted = 0;        // finest level the demand asks for (before the budget)
  float priority = 0;         // larger = more important
  uint64_t last_demand = 0;   // frame of the latest demand
  uint32_t target = 0;        // the policy's answer: the finest level that should be resident
};
class Policy {
 public:
  virtual ~Policy() = default;
  // Sets entry.target for every entry so that the resident bytes of all targets fit `budget` where possible (the baseline always stays).
  virtual void plan(std::vector<PolicyEntry>& entries, uint64_t budget, uint64_t frame) = 0;
};
// Wants what is demanded; while over budget, the least important resources (then the least recently demanded) give up their finest level first.
class BudgetPolicy : public Policy {
 public:
  uint64_t idle_frames = 600;  // resources not demanded for this long drop to their baseline
  void plan(std::vector<PolicyEntry>& entries, uint64_t budget, uint64_t frame) override;
};

struct ManagerOptions {
  uint64_t budget_bytes = 256ull << 20;   // streamed (non-baseline) bytes allowed resident
  uint32_t workers = 2;                   // 0 = load inline inside update() (deterministic; for tests and tools)
  uint32_t max_requests_per_update = 8;   // new loads started per update()
  uint64_t max_bytes_per_update = 16ull << 20;
  std::shared_ptr<Policy> policy;         // default BudgetPolicy
};

struct StreamEvent {
  enum Kind { Loaded, Evicted } kind = Loaded;
  ResourceId id = 0;
  uint32_t level = 0;                     // Loaded: the level in `data` (arrives coarse to fine, each level once its coarser neighbour is in). Evicted: the new finest resident level
  std::vector<uint8_t> data;
};

struct StreamStats {
  uint64_t resident_bytes = 0;            // streamed bytes resident (excluding baselines)
  uint64_t budget_bytes = 0;
  uint32_t resources = 0, pending = 0;
  uint64_t loads_issued = 0, loads_done = 0, loads_failed = 0, evictions = 0, bytes_loaded = 0;
  double load_ms = 0.0, max_load_ms = 0.0;  // time the source spent in load() (worker threads, summed) and the slowest single load
};

class Manager {
 public:
  Manager(Source* source, const ManagerOptions& opt = {});
  ~Manager();
  Manager(const Manager&) = delete;
  Manager& operator=(const Manager&) = delete;

  void add(const ResourceDesc& desc);       // starts at its baseline
  void remove(ResourceId id);
  // The finest level wanted this frame (0 = full detail) and how important it is (e.g. screen coverage, 1 / distance). Resources with no demand drift back to their baseline.
  void demand(ResourceId id, uint32_t level, float priority);
  // Runs the policy, starts loads (within the per-update limits), evicts what exceeds the budget. Call once per frame.
  void update(uint64_t frame);
  // Next completed event, in order per resource; false when none.
  bool poll(StreamEvent* out);
  // Waits until nothing is in flight (tests, loading screens).
  void wait_idle();
  uint32_t resident_level(ResourceId id) const;
  StreamStats stats() const;
  void set_budget(uint64_t bytes);

 private:
  struct Res {
    ResourceDesc desc;
    uint32_t resident = 0;      // finest level resident (== baseline when only the baseline is)
    uint32_t requested = 0;     // finest level requested or resident
    uint32_t wanted = 0;
    float priority = 0;
    uint64_t last_demand = 0, retry_frame = 0;
    std::vector<std::vector<uint8_t>> arrived;  // by level, waiting for their coarser neighbour
    std::vector<char> have;                      // by level: arrived
  };
  struct Job { ResourceId id; uint32_t level; };
  void worker();
  void run_job(const Job& j);
  void deliver(Res& r, ResourceId id);
  Source* source_;
  ManagerOptions opt_;
  mutable std::mutex m_;
  std::condition_variable cv_, idle_cv_;
  std::unordered_map<ResourceId, Res> res_;
  std::deque<Job> queue_;
  std::deque<StreamEvent> events_;
  std::vector<std::thread> threads_;
  uint32_t inflight_ = 0;
  bool stop_ = false;
  StreamStats stats_;
  uint64_t frame_ = 0;
};

}  // namespace ignis::stream
