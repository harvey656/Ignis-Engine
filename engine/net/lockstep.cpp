#include "net/lockstep.h"

#include <algorithm>
#include <cstring>

#include "net/determinism.h"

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
  for (uint32_t s = 0; s < cfg_.players && s < 32; ++s)
    if (s != cfg_.local && (cfg_.absent >> s & 1u)) { peers_[s].joined = ~0u; peers_[s].inputs.clear(); }
  if (cfg_.start_frame) {   // a late joiner: the frames before the snapshot are not ours to simulate; the others' inputs from there on are on their way
    const uint32_t j = cfg_.start_frame;
    frame_ = confirmed_ = checked_ = j;
    created_ = j + cfg_.input_delay;
    for (uint32_t s = 0; s < peers_.size(); ++s) {
      Peer& p = peers_[s];
      p.inputs.clear();
      if (s == cfg_.local) {
        for (uint32_t f = j; f < created_; ++f) p.inputs[f] = {};
        p.next = created_;
      } else {
        p.next = j;
        p.acked = created_;
      }
    }
  }
  rollback_ = cfg_.rollback;
  if (cfg_.max_rollback == 0) cfg_.max_rollback = 1;
}

void LockstepSession::set_local_input(const uint8_t* data, size_t size) {
  if (size > cfg_.max_input_bytes) size = cfg_.max_input_bytes;
  local_input_.assign(data, data + size);
}

bool LockstepSession::active(uint32_t slot, uint32_t frame) const { return slot < peers_.size() && frame >= peers_[slot].joined && frame < peers_[slot].left; }

uint32_t LockstepSession::freeze_player(uint32_t slot) {
  if (slot >= peers_.size() || slot == cfg_.local) return 0;
  peers_[slot].frozen = true;
  return peers_[slot].next;
}

std::vector<std::vector<uint8_t>> LockstepSession::inputs_range(uint32_t slot, uint32_t from, uint32_t to) const {
  std::vector<std::vector<uint8_t>> out;
  if (slot >= peers_.size() || to < from || to - from > 4096) return out;
  for (uint32_t f = from; f < to; ++f) {
    auto it = peers_[slot].inputs.find(f);
    if (it == peers_[slot].inputs.end()) return {};
    out.push_back(it->second);
  }
  return out;
}

bool LockstepSession::provide_inputs(uint32_t slot, uint32_t from, const std::vector<std::vector<uint8_t>>& inputs) {
  if (slot >= peers_.size() || slot == cfg_.local) return false;
  Peer& p = peers_[slot];
  for (size_t i = 0; i < inputs.size(); ++i) {
    const uint32_t f = from + uint32_t(i);
    if (inputs[i].size() > cfg_.max_input_bytes) return false;
    if (f < p.next || f >= p.left || p.inputs.count(f)) continue;
    p.inputs[f] = inputs[i];
    if (rollback_ && f < frame_) {
      auto u = used_.find(f);
      if (u != used_.end() && slot < u->second.size() && u->second[slot].data != inputs[i]) rb_ = std::min(rb_, f);
    }
  }
  while (p.inputs.count(p.next)) ++p.next;
  return true;
}

bool LockstepSession::remove_player(uint32_t slot, uint32_t effective) {
  if (slot >= peers_.size() || slot == cfg_.local) return false;
  if (effective < frame_) {
    if (!rollback_ || !snaps_.count(effective)) return false;   // with rollback the past can be replayed
    rb_ = std::min(rb_, effective);
  }
  Peer& p = peers_[slot];
  if (effective < p.left) p.left = effective;
  return true;
}

bool LockstepSession::add_player(uint32_t slot, uint32_t effective) {
  if (slot >= peers_.size() || slot == cfg_.local || effective < frame_) return false;
  Peer& p = peers_[slot];
  if (p.joined != ~0u && p.left > effective) return false;   // still (or still going to be) in the match
  p = Peer();
  p.joined = effective;
  for (uint32_t f = effective; f < effective + cfg_.input_delay; ++f) p.inputs[f] = {};
  p.next = effective + cfg_.input_delay;
  p.acked = effective;   // our inputs from there on are what it needs
  p.dirty = true;
  return true;
}

bool LockstepSession::snapshot_at(uint32_t frame, std::vector<uint8_t>* out) {
  if (!save_ || frame_ != frame) return false;
  if (rollback_ && (confirmed_ < frame || rb_ != ~0u)) return false;
  *out = save_();
  return true;
}

bool LockstepSession::inputs_ready(uint32_t f, uint32_t* missing) const {
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    if (f >= peers_[s].left || f < peers_[s].joined) continue;
    if (!peers_[s].inputs.count(f)) { if (missing) *missing = s; return false; }
  }
  return true;
}

// Both loops stop at `created_`: no frame past our own newest input can be ready (this also bounds them if the peer table is ever left with nobody in it).
void LockstepSession::advance_confirmed() {
  while (confirmed_ < created_ && inputs_ready(confirmed_, nullptr)) ++confirmed_;
}

uint32_t LockstepSession::ready_frame() const {
  if (rollback_) return confirmed_;
  uint32_t f = frame_;
  while (f < created_ && inputs_ready(f, nullptr)) ++f;
  return f;
}

uint32_t LockstepSession::min_acked() const {
  uint32_t m = created_;
  for (uint32_t s = 0; s < peers_.size(); ++s)
    if (s != cfg_.local && peers_[s].left > frame_ && peers_[s].joined != ~0u) m = std::min(m, peers_[s].acked);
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
  if ((p.left != ~0u && p.left <= frame_) || p.joined == ~0u) return;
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
  if (p.joined == ~0u) { ++st_.rejected; return false; }   // not in the match (yet)
  if (type == kInputs) {
    const uint32_t first = r.u32();
    const uint32_t count = r.u8();
    const uint32_t ack = r.u32();
    if (r.bad || count > kMaxPerPacket) { ++st_.rejected; return false; }
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t n = r.u8();
      if (r.bad || n > cfg_.max_input_bytes || r.n < n) { ++st_.rejected; return false; }
      const uint32_t f = first + i;
      if (!p.frozen && f >= p.next && f < frame_ + kMaxAhead && f < p.left && !p.inputs.count(f)) {
        auto& slot_in = p.inputs[f];
        slot_in.assign(r.p, r.p + n);
        if (rollback_ && f < frame_) {   // we guessed this one: if the guess was wrong, replay from here
          auto u = used_.find(f);
          if (u != used_.end() && slot < u->second.size() && u->second[slot].data != slot_in) rb_ = std::min(rb_, f);
        }
      }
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

void LockstepSession::simulate(bool resim) {
  const uint32_t f = frame_;
  std::vector<PlayerInput> in(peers_.size());
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    in[s].active = f >= peers_[s].joined && f < peers_[s].left;
    if (!in[s].active) continue;
    auto it = peers_[s].inputs.find(f);
    if (it != peers_[s].inputs.end()) in[s].data = it->second;
    else if (rollback_ && s != cfg_.local) {   // guess: the player keeps doing what they did last
      auto lb = peers_[s].inputs.lower_bound(f);
      if (lb != peers_[s].inputs.begin()) in[s].data = std::prev(lb)->second;
    }
  }
  if (rollback_) {
    snaps_[f] = save_ ? save_() : std::vector<uint8_t>();
    used_[f] = in;
  }
  resim_ = resim;
  if (step_) step_(f, in);
  resim_ = false;
  ++frame_;
  if (rollback_) return;   // pruning and checksums happen in confirm()
  // Forget inputs nobody needs any more.
  const uint32_t keep_from = frame_ > cfg_.history ? frame_ - cfg_.history : 0;
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    // Our own inputs stay until every peer has acknowledged them (they are resent from the peer's ack).
    const uint32_t from = s == cfg_.local ? std::min(keep_from, min_acked()) : keep_from;
    peers_[s].inputs.erase(peers_[s].inputs.begin(), peers_[s].inputs.lower_bound(from));
  }
  if (cfg_.checksum_interval && checksum_ && f % cfg_.checksum_interval == 0) publish_sum(f, checksum_());
}

void LockstepSession::publish_sum(uint32_t f, uint64_t sum) {
  if (corrupt_next_) { sum ^= 0x5A5A5A5A5A5A5A5AULL; corrupt_next_ = false; }
  local_sums_[f] = sum;
  std::vector<uint8_t> out;
  out.push_back(kChecksum);
  put32(out, f);
  put64(out, sum);
  for (uint32_t s = 0; s < peers_.size(); ++s)
    if (s != cfg_.local && !(peers_[s].left <= frame_) && peers_[s].joined != ~0u) { send_(s, true, out.data(), out.size()); ++st_.packets_out; }
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    if (s == cfg_.local) continue;
    auto it = peers_[s].checksums.find(f);
    if (it != peers_[s].checksums.end()) check_sum(s, f, it->second);
  }
  while (local_sums_.size() > 64) local_sums_.erase(local_sums_.begin());
  for (auto& p : peers_) while (p.checksums.size() > 64) p.checksums.erase(p.checksums.begin());
}

void LockstepSession::do_rollback() {
  auto it = snaps_.find(rb_);
  const uint32_t target = frame_;
  if (it == snaps_.end() || !load_) { rb_ = ~0u; return; }
  load_(it->second);
  ++st_.rollbacks;
  frame_ = rb_;
  snaps_.erase(snaps_.lower_bound(rb_), snaps_.end());
  used_.erase(used_.lower_bound(rb_), used_.end());
  rb_ = ~0u;
  while (frame_ < target) { simulate(true); ++st_.resimulated; }
}

// Rollback mode: frames below confirmed_ have every real input, so they are final: check their checksums, then forget their snapshots and inputs.
void LockstepSession::confirm() {
  advance_confirmed();
  const uint32_t limit = std::min(confirmed_, frame_);
  if (cfg_.checksum_interval) {
    for (uint32_t f = checked_; f < limit; ++f) {
      if (f % cfg_.checksum_interval) continue;
      std::vector<uint8_t> blob;
      if (f + 1 == frame_) blob = save_ ? save_() : std::vector<uint8_t>();   // the state after f is the live one
      else { auto it = snaps_.find(f + 1); if (it == snaps_.end()) continue; blob = it->second; }
      Hasher h;
      h.bytes(blob.data(), blob.size());
      publish_sum(f, h.digest());
    }
  }
  checked_ = std::max(checked_, limit);
  snaps_.erase(snaps_.begin(), snaps_.lower_bound(limit));
  used_.erase(used_.begin(), used_.lower_bound(limit));
  const uint32_t keep_back = std::max<uint32_t>(1, cfg_.history);   // at least one older input stays as the basis of guesses
  const uint32_t keep_from = confirmed_ > keep_back ? confirmed_ - keep_back : 0;
  for (uint32_t s = 0; s < peers_.size(); ++s) {
    const uint32_t from = s == cfg_.local ? std::min(keep_from, min_acked()) : keep_from;
    peers_[s].inputs.erase(peers_[s].inputs.begin(), peers_[s].inputs.lower_bound(from));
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
  if (rollback_ && rb_ != ~0u) do_rollback();
  while (!paused_ && acc_ >= step && done < cfg_.max_catchup && frame_ < barrier_) {
    while (created_ <= frame_ + cfg_.input_delay && created_ - min_acked() < kMaxPerPacket) create_local();
    uint32_t missing = 0;
    if (rollback_) {
      advance_confirmed();
      if (created_ <= frame_ || frame_ >= confirmed_ + cfg_.max_rollback) { inputs_ready(confirmed_, &missing); stalled = true; slowest_ = missing; break; }
    } else if (!inputs_ready(frame_, &missing)) { stalled = true; slowest_ = missing; break; }
    simulate();
    acc_ -= step;
    ++done;
  }
  if (rollback_) confirm();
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
  s.confirmed = rollback_ ? confirmed_ : frame_;
  return s;
}

}  // namespace ignis::net
