#include "net/lockstep.h"

#include <algorithm>
#include <cstring>

namespace ignis::net {

namespace {
enum : uint8_t { kInputs = 1, kChecksum = 2 };
void put32(std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back(uint8_t(v >> (8 * i))); }
void put64(std::vector<uint8_t>& o, uint64_t v) { put32(o, uint32_t(v)); put32(o, uint32_t(v >> 32)); }
struct Reader {
  const uint8_t* p; size_t n; bool bad = false;
  uint8_t u8() { if (n < 1) { bad = true; return 0; } --n; return *p++; }
  uint32_t u32() { if (n < 4) { bad = true; return 0; } uint32_t v = p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); p += 4; n -= 4; return v; }
  uint64_t u64() { uint64_t lo = u32(); return lo | (uint64_t(u32()) << 32); }
};
constexpr uint32_t kMaxPerPacket = 32;
constexpr uint32_t kMaxAhead = 512;   // how far past our own frame a peer's input may be (memory guard)
}  // namespace

LockstepSession::LockstepSession(const LockstepConfig& cfg, SendFn send) : cfg_(cfg), send_(std::move(send)) {
  if (cfg_.players == 0) cfg_.players = 1;
  if (cfg_.local >= cfg_.players) cfg_.local = 0;
  if (cfg_.frame_rate <= 0) cfg_.frame_rate = 60;
  peers_.resize(cfg_.players);
  for (auto& p : peers_) {
    for (uint32_t f = 0; f < cfg_.input_delay; ++f) p.inputs[f] = {};   // nobody has input before the delay has passed
    p.next = p.acked = cfg_.input_delay;
  }
  created_ = cfg_.input_delay;
}

void LockstepSession::set_local_input(const uint8_t* data, size_t size) {
  if (size > cfg_.max_input_bytes) size = cfg_.max_input_bytes;
  local_input_.assign(data, data + size);
}

bool LockstepSession::active(uint32_t slot, uint32_t frame) const { return slot < peers_.size() && frame < peers_[slot].left; }

bool LockstepSession::remove_player(uint32_t slot, uint32_t effective) {
  if (slot >= peers_.size() || slot == cfg_.local) return false;
  if (effective < frame_) return false;
  Peer& p = peers_[slot];
  if (effective < p.left) p.left = effective;
  return true;
}

bool LockstepSession::inputs_ready(uint32_t f, uint32_t* missing) const {
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    if (f >= peers_[s].left) continue;
    if (!peers_[s].inputs.count(f)) { if (missing) *missing = s; return false; }
  }
  return true;
}

uint32_t LockstepSession::ready_frame() const {
  uint32_t f = frame_;
  while (inputs_ready(f, nullptr)) ++f;
  return f;
}

uint32_t LockstepSession::min_acked() const {
  uint32_t m = created_;
  for (uint32_t s = 0; s < peers_.size(); ++s)
    if (s != cfg_.local && peers_[s].left > frame_) m = std::min(m, peers_[s].acked);
  return m;
}

void LockstepSession::create_local() {
  // Our input for frame `created_` is whatever the controls say now; it is final once created.
  Peer& me = peers_[cfg_.local];
  me.inputs[created_] = local_input_;
  ++created_;
  me.next = created_;
  for (uint32_t s = 0; s < peers_.size(); ++s)
    if (s != cfg_.local) peers_[s].dirty = true;
}

void LockstepSession::send_inputs(uint32_t slot, bool force) {
  Peer& p = peers_[slot];
  if (p.left != ~0u && p.left <= frame_) return;
  const uint32_t first = p.acked;
  const uint32_t total = created_ > first ? created_ - first : 0;
  const double interval = 1.0 / cfg_.frame_rate;
  if (!force && !p.dirty && now_ - p.last_send < 0.1) return;           // idle: a keepalive every 100 ms carries the ack
  if (!force && total > 0 && now_ - p.last_send < interval * 0.5) return;
  const uint32_t count = std::min(total, kMaxPerPacket);
  std::vector<uint8_t> out;
  out.push_back(kInputs);
  put32(out, first);
  out.push_back(uint8_t(count));
  put32(out, peers_[slot].next);   // what we have received of theirs: they stop resending below it
  const Peer& me = peers_[cfg_.local];
  for (uint32_t i = 0; i < count; ++i) {
    auto it = me.inputs.find(first + i);
    const size_t n = it == me.inputs.end() ? 0 : it->second.size();
    out.push_back(uint8_t(n));
    if (n) out.insert(out.end(), it->second.begin(), it->second.end());
  }
  send_(slot, false, out.data(), out.size());
  ++st_.packets_out;
  p.last_send = now_;
  p.dirty = false;
}

bool LockstepSession::on_message(uint32_t slot, const uint8_t* data, size_t size) {
  if (slot >= peers_.size() || slot == cfg_.local || size < 1) { ++st_.rejected; return false; }
  Reader r{data, size};
  const uint8_t type = r.u8();
  Peer& p = peers_[slot];
  if (type == kInputs) {
    const uint32_t first = r.u32();
    const uint32_t count = r.u8();
    const uint32_t ack = r.u32();
    if (r.bad || count > kMaxPerPacket) { ++st_.rejected; return false; }
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t n = r.u8();
      if (r.bad || n > cfg_.max_input_bytes || r.n < n) { ++st_.rejected; return false; }
      const uint32_t f = first + i;
      if (f >= p.next && f < frame_ + kMaxAhead && f < p.left && !p.inputs.count(f)) p.inputs[f].assign(r.p, r.p + n);
      r.p += n; r.n -= n;
    }
    while (p.inputs.count(p.next)) ++p.next;
    // `ack` is the peer's `next` for our frames: everything below it has arrived.
    if (ack > p.acked && ack <= created_) p.acked = ack;
    ++st_.packets_in;
    return true;
  }
  if (type == kChecksum) {
    const uint32_t f = r.u32();
    const uint64_t sum = r.u64();
    if (r.bad) { ++st_.rejected; return false; }
    check_sum(slot, f, sum);
    ++st_.packets_in;
    return true;
  }
  ++st_.rejected;
  return false;
}

void LockstepSession::check_sum(uint32_t player, uint32_t f, uint64_t sum) {
  peers_[player].checksums[f] = sum;
  auto it = local_sums_.find(f);
  if (it == local_sums_.end()) return;
  ++st_.checks;
  peers_[player].checksums.erase(f);
  if (it->second != sum && !st_.desynced) {
    st_.desynced = true;
    st_.desync_frame = f;
    st_.desync_player = player;
    if (desync_) desync_(f, player, it->second, sum);
  }
}

void LockstepSession::simulate() {
  const uint32_t f = frame_;
  std::vector<PlayerInput> in(peers_.size());
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    in[s].active = f < peers_[s].left;
    if (in[s].active) { auto it = peers_[s].inputs.find(f); if (it != peers_[s].inputs.end()) in[s].data = it->second; }
  }
  if (step_) step_(f, in);
  ++frame_;
  // Forget inputs nobody needs any more.
  const uint32_t keep_from = frame_ > cfg_.history ? frame_ - cfg_.history : 0;
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    // Our own inputs stay until every peer has acknowledged them (they are resent from the peer's ack).
    const uint32_t from = s == cfg_.local ? std::min(keep_from, min_acked()) : keep_from;
    peers_[s].inputs.erase(peers_[s].inputs.begin(), peers_[s].inputs.lower_bound(from));
  }
  if (cfg_.checksum_interval && checksum_ && f % cfg_.checksum_interval == 0) {
    const uint64_t sum = checksum_();
    local_sums_[f] = sum;
    std::vector<uint8_t> out;
    out.push_back(kChecksum);
    put32(out, f);
    put64(out, sum);
    for (uint32_t s = 0; s < peers_.size(); ++s)
      if (s != cfg_.local && !(peers_[s].left <= frame_)) { send_(s, true, out.data(), out.size()); ++st_.packets_out; }
    for (uint32_t s = 0; s < peers_.size(); ++s) {
      if (s == cfg_.local) continue;
      auto it = peers_[s].checksums.find(f);
      if (it != peers_[s].checksums.end()) check_sum(s, f, it->second);
    }
    while (local_sums_.size() > 64) local_sums_.erase(local_sums_.begin());
    for (auto& p : peers_) while (p.checksums.size() > 64) p.checksums.erase(p.checksums.begin());
  }
}

uint32_t LockstepSession::update(double now) {
  now_ = now;
  if (!started_) { started_ = true; last_ = now; }
  const double dt = std::max(0.0, now - last_);
  last_ = now;
  const double step = step_dt();
  if (!paused_) acc_ = std::min(acc_ + dt, step * cfg_.max_catchup + step);
  uint32_t done = 0;
  bool stalled = false;
  while (!paused_ && acc_ >= step && done < cfg_.max_catchup) {
    while (created_ <= frame_ + cfg_.input_delay && created_ - min_acked() < kMaxPerPacket) create_local();
    uint32_t missing = 0;
    if (!inputs_ready(frame_, &missing)) { stalled = true; slowest_ = missing; break; }
    simulate();
    acc_ -= step;
    ++done;
  }
  if (done) stall_ = 0;
  else if (stalled) { ++stalled_updates_; stall_ += dt; }
  for (uint32_t s = 0; s < peers_.size(); ++s)
    if (s != cfg_.local) send_inputs(s, false);
  return done;
}

LockstepStats LockstepSession::stats() const {
  LockstepStats s = st_;
  s.frame = frame_;
  s.local_ahead = created_ > frame_ ? created_ - frame_ : 0;
  s.frames_stalled = stalled_updates_;
  s.stall_seconds = stall_;
  s.slowest = slowest_;
  return s;
}

}  // namespace ignis::net
