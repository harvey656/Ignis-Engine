#include "stream/stream.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace ignis::stream {

void MemorySource::set(ResourceId id, uint32_t level, std::vector<uint8_t> bytes) {
  std::lock_guard<std::mutex> l(m_);
  data_[id * 64 + level] = std::move(bytes);
}
bool MemorySource::load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) {
  std::lock_guard<std::mutex> l(m_);
  auto it = data_.find(id * 64 + level);
  if (it == data_.end()) return false;
  *out = it->second;
  ++loads_;
  return true;
}

// ---- pack: "IPAK", u32 version, u32 count, per entry { u64 id, u32 levels, per level { u64 offset, u64 size } }, then the data ----
bool write_pack(const std::string& path, const std::vector<PackEntry>& entries) {
  std::ofstream f(path, std::ios::binary);
  if (!f) return false;
  auto w32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
  auto w64 = [&](uint64_t v) { f.write(reinterpret_cast<const char*>(&v), 8); };
  f.write("IPAK", 4);
  w32(1);
  w32(uint32_t(entries.size()));
  uint64_t head = 12;
  for (const PackEntry& e : entries) head += 12 + 16 * e.levels.size();
  uint64_t off = head;
  for (const PackEntry& e : entries) {
    w64(e.id);
    w32(uint32_t(e.levels.size()));
    for (const auto& l : e.levels) { w64(off); w64(l.size()); off += l.size(); }
  }
  for (const PackEntry& e : entries)
    for (const auto& l : e.levels) f.write(reinterpret_cast<const char*>(l.data()), std::streamsize(l.size()));
  return bool(f);
}

bool PackSource::open(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  char magic[4];
  uint32_t version = 0, count = 0;
  f.read(magic, 4);
  f.read(reinterpret_cast<char*>(&version), 4);
  f.read(reinterpret_cast<char*>(&count), 4);
  if (!f || std::memcmp(magic, "IPAK", 4) != 0 || version != 1) return false;
  std::error_code ec;
  const uint64_t file_size = uint64_t(std::filesystem::file_size(path, ec));
  if (ec) return false;
  dir_.clear();
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = 0;
    uint32_t levels = 0;
    f.read(reinterpret_cast<char*>(&id), 8);
    f.read(reinterpret_cast<char*>(&levels), 4);
    if (!f || levels > 64) { dir_.clear(); return false; }
    std::vector<Loc> locs(levels);
    for (Loc& l : locs) { f.read(reinterpret_cast<char*>(&l.offset), 8); f.read(reinterpret_cast<char*>(&l.size), 8); }
    if (!f) { dir_.clear(); return false; }
    for (const Loc& l : locs) if (l.offset > file_size || l.size > file_size - l.offset) { dir_.clear(); return false; }   // a corrupt directory must not make load() allocate the moon
    dir_[id] = std::move(locs);
  }
  path_ = path;
  return true;
}
uint32_t PackSource::level_count(ResourceId id) const { auto it = dir_.find(id); return it == dir_.end() ? 0u : uint32_t(it->second.size()); }
uint64_t PackSource::level_bytes(ResourceId id, uint32_t level) const {
  auto it = dir_.find(id);
  return it == dir_.end() || level >= it->second.size() ? 0 : it->second[level].size;
}
bool PackSource::load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) {
  auto it = dir_.find(id);
  if (it == dir_.end() || level >= it->second.size()) return false;
  const Loc l = it->second[level];
  std::lock_guard<std::mutex> lock(m_);
  std::ifstream f(path_, std::ios::binary);
  if (!f) return false;
  f.seekg(std::streamoff(l.offset));
  out->resize(size_t(l.size));
  f.read(reinterpret_cast<char*>(out->data()), std::streamsize(l.size));
  return bool(f);
}

// ---- policy ----
void BudgetPolicy::plan(std::vector<PolicyEntry>& entries, uint64_t budget, uint64_t frame) {
  auto streamed_bytes = [](const PolicyEntry& e, uint32_t from) {
    uint64_t b = 0;
    for (uint32_t l = from; l < e.desc->baseline; ++l) b += e.desc->level_bytes[l];
    return b;
  };
  uint64_t total = 0;
  for (PolicyEntry& e : entries) {
    e.target = frame > e.last_demand + idle_frames ? e.desc->baseline : std::min(e.wanted, e.desc->baseline);
    total += streamed_bytes(e, e.target);
  }
  if (total <= budget) return;
  // give up finest levels of the least important first
  std::vector<PolicyEntry*> order;
  for (PolicyEntry& e : entries) order.push_back(&e);
  std::sort(order.begin(), order.end(), [](const PolicyEntry* a, const PolicyEntry* b) {
    return a->priority != b->priority ? a->priority < b->priority : a->last_demand < b->last_demand;
  });
  while (total > budget) {
    bool any = false;
    for (PolicyEntry* e : order) {
      if (e->target >= e->desc->baseline) continue;
      total -= e->desc->level_bytes[e->target];
      ++e->target;
      any = true;
      if (total <= budget) break;
    }
    if (!any) break;
  }
}

// ---- manager ----
Manager::Manager(Source* source, const ManagerOptions& opt) : source_(source), opt_(opt) {
  if (!opt_.policy) opt_.policy = std::make_shared<BudgetPolicy>();
  stats_.budget_bytes = opt_.budget_bytes;
  for (uint32_t i = 0; i < opt_.workers; ++i) threads_.emplace_back([this] { worker(); });
}
Manager::~Manager() {
  {
    std::lock_guard<std::mutex> l(m_);
    stop_ = true;
  }
  cv_.notify_all();
  for (auto& t : threads_) t.join();
}

void Manager::add(const ResourceDesc& desc) {
  std::lock_guard<std::mutex> l(m_);
  Res r;
  r.desc = desc;
  r.desc.baseline = std::min(r.desc.baseline, r.desc.levels());
  r.resident = r.requested = r.wanted = r.desc.baseline;
  r.have.assign(r.desc.levels(), 0);
  r.arrived.resize(r.desc.levels());
  res_[desc.id] = std::move(r);
}
void Manager::remove(ResourceId id) {
  std::lock_guard<std::mutex> l(m_);
  auto it = res_.find(id);
  if (it == res_.end()) return;
  for (uint32_t lv = it->second.resident; lv < it->second.desc.baseline; ++lv) stats_.resident_bytes -= it->second.desc.level_bytes[lv];
  res_.erase(it);  // in-flight jobs for it are dropped when they finish
}
void Manager::demand(ResourceId id, uint32_t level, float priority) {
  std::lock_guard<std::mutex> l(m_);
  auto it = res_.find(id);
  if (it == res_.end()) return;
  Res& r = it->second;
  if (r.last_demand != frame_ + 1 || level < r.wanted) r.wanted = level;  // several demands in one frame: the finest wins
  r.priority = r.last_demand == frame_ + 1 ? std::max(r.priority, priority) : priority;
  r.last_demand = frame_ + 1;
}

void Manager::run_job(const Job& j) {
  std::vector<uint8_t> bytes;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = source_ && source_->load(j.id, j.level, &bytes);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  std::lock_guard<std::mutex> l(m_);
  --inflight_;
  stats_.load_ms += ms;
  stats_.max_load_ms = std::max(stats_.max_load_ms, ms);
  auto it = res_.find(j.id);
  if (it != res_.end() && j.level < it->second.have.size()) {
    Res& r = it->second;
    if (ok && (!r.desc.exact_sizes || bytes.size() == r.desc.level_bytes[j.level])) {
      r.arrived[j.level] = std::move(bytes);
      r.have[j.level] = 1;
      ++stats_.loads_done;
      stats_.bytes_loaded += r.arrived[j.level].size();
      deliver(r, j.id);
    } else {
      ++stats_.loads_failed;
      r.requested = r.resident;  // give up on everything above what is resident; asked for again after a pause if still wanted
      r.retry_frame = frame_ + 120;
      for (uint32_t lv = 0; lv < r.have.size(); ++lv) { r.have[lv] = 0; r.arrived[lv].clear(); }
    }
  }
  idle_cv_.notify_all();
}

// Hands out arrived levels in order: a level goes out once the next coarser one is resident.
void Manager::deliver(Res& r, ResourceId id) {
  while (r.resident > 0 && r.have[r.resident - 1]) {
    const uint32_t lv = r.resident - 1;
    StreamEvent ev;
    ev.kind = StreamEvent::Loaded;
    ev.id = id;
    ev.level = lv;
    ev.data = std::move(r.arrived[lv]);
    r.have[lv] = 0;
    r.resident = lv;
    stats_.resident_bytes += r.desc.level_bytes[lv];
    events_.push_back(std::move(ev));
  }
}

void Manager::worker() {
  for (;;) {
    Job j;
    {
      std::unique_lock<std::mutex> l(m_);
      cv_.wait(l, [&] { return stop_ || !queue_.empty(); });
      if (stop_) return;
      j = queue_.front();
      queue_.pop_front();
    }
    run_job(j);
  }
}

void Manager::update(uint64_t frame) {
  std::vector<Job> started;
  {
    std::lock_guard<std::mutex> l(m_);
    frame_ = frame;
    std::vector<PolicyEntry> entries;
    entries.reserve(res_.size());
    for (auto& kv : res_) {
      const Res& r = kv.second;
      PolicyEntry e;
      e.id = kv.first; e.desc = &r.desc; e.resident = r.resident;
      e.wanted = r.last_demand ? r.wanted : r.desc.baseline;
      e.priority = r.priority; e.last_demand = r.last_demand;
      e.target = e.resident;
      entries.push_back(e);
    }
    opt_.policy->plan(entries, opt_.budget_bytes, frame);
    std::sort(entries.begin(), entries.end(), [](const PolicyEntry& a, const PolicyEntry& b) { return a.priority > b.priority; });  // most important first
    uint32_t requests = 0;
    uint64_t bytes = 0;
    for (const PolicyEntry& e : entries) {
      Res& r = res_[e.id];
      const uint32_t target = std::min(e.target, r.desc.baseline);
      if (target > r.resident) {
        if (r.requested < r.resident) continue;  // finer levels are still arriving: let them land, evict afterwards
        for (uint32_t lv = r.resident; lv < target; ++lv) stats_.resident_bytes -= r.desc.level_bytes[lv];
        r.resident = r.requested = target;
        StreamEvent ev;
        ev.kind = StreamEvent::Evicted; ev.id = e.id; ev.level = target;
        events_.push_back(std::move(ev));
        ++stats_.evictions;
      } else if (target < r.requested && frame >= r.retry_frame) {
        for (int lv = int(r.requested) - 1; lv >= int(target); --lv) {
          const uint64_t sz = r.desc.level_bytes[size_t(lv)];
          if (requests > 0 && (requests >= opt_.max_requests_per_update || bytes + sz > opt_.max_bytes_per_update)) break;
          started.push_back({e.id, uint32_t(lv)});
          r.requested = uint32_t(lv);
          ++requests;
          bytes += sz;
        }
      }
    }
    stats_.loads_issued += started.size();
    inflight_ += uint32_t(started.size());
    if (opt_.workers > 0) for (const Job& j : started) queue_.push_back(j);
  }
  if (opt_.workers > 0) cv_.notify_all();
  else for (const Job& j : started) run_job(j);
}

bool Manager::poll(StreamEvent* out) {
  std::lock_guard<std::mutex> l(m_);
  if (events_.empty()) return false;
  *out = std::move(events_.front());
  events_.pop_front();
  return true;
}
void Manager::wait_idle() {
  std::unique_lock<std::mutex> l(m_);
  idle_cv_.wait(l, [&] { return inflight_ == 0; });
}
uint32_t Manager::resident_level(ResourceId id) const {
  std::lock_guard<std::mutex> l(m_);
  auto it = res_.find(id);
  return it == res_.end() ? 0u : it->second.resident;
}
StreamStats Manager::stats() const {
  std::lock_guard<std::mutex> l(m_);
  StreamStats s = stats_;
  s.resources = uint32_t(res_.size());
  s.pending = inflight_;
  s.budget_bytes = opt_.budget_bytes;
  return s;
}
void Manager::set_budget(uint64_t bytes) {
  std::lock_guard<std::mutex> l(m_);
  opt_.budget_bytes = bytes;
}

}  // namespace ignis::stream
