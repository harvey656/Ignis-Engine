#include "net/p2p.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace ignis::net {

namespace {
enum : uint8_t {
  kLockstep = 0,   // payload for LockstepSession follows
  kHello = 1,      // {u8 kind (0 join, 1 mesh), u8 slot}
  kWelcome = 2,    // {u8 slot, u8 players, roster}
  kRoster = 3,     // {roster}
  kReject = 4,     // {u8 reason}
  kReady = 5,      // peer -> host: my mesh is complete
  kStart = 6,      // {u64 seed, config}
  kGone = 7,       // peer -> host {u8 slot}
  kFreezeReq = 8,  // host -> peers {u8 slot}
  kReport = 9,     // peer -> host {u8 slot, u32 next}
  kLeave = 10,     // host -> peers {u8 slot, u32 frame, u8 holder}
  kRelayReq = 11,  // {u8 slot, u32 from, u32 to}
  kRelay = 12,     // {u8 slot, u32 from, u32 count, count * (u8 len, bytes)}
  kKick = 13,      // host -> removed peer
  kCoordLost = 14, // peer -> next in line {u8 old coordinator}
};
enum : uint8_t { kRejectFull = 1, kRejectStarted = 2 };
constexpr uint32_t kJoin = 0xFFFFFFFFu;   // marks the connection to the lobby host in dialled_

void put32(std::vector<uint8_t>& o, uint32_t v) { for (int i = 0; i < 4; ++i) o.push_back(uint8_t(v >> (8 * i))); }
void put64(std::vector<uint8_t>& o, uint64_t v) { put32(o, uint32_t(v)); put32(o, uint32_t(v >> 32)); }
void put16(std::vector<uint8_t>& o, uint32_t v) { o.push_back(uint8_t(v)); o.push_back(uint8_t(v >> 8)); }
struct Reader {
  const uint8_t* p; size_t n; bool bad = false;
  uint8_t u8() { if (n < 1) { bad = true; return 0; } --n; return *p++; }
  uint32_t u16() { uint32_t a = u8(); return a | (u8() << 8); }
  uint32_t u32() { uint32_t a = u16(); return a | (u16() << 16); }
  uint64_t u64() { uint64_t lo = u32(); return lo | (uint64_t(u32()) << 32); }
};
double kDepartureTimeout = 5.0;
double kTakeoverGrace = 3.0;   // a successor that nobody backs up gives up after this
}  // namespace

P2PSession::P2PSession(const P2POptions& opt) : opt_(opt) {
  Address bind;
  std::string port_text = opt.listen;
  const size_t colon = port_text.rfind(':');
  uint16_t port = 0;
  if (colon != std::string::npos) {
    const std::string pt = port_text.substr(colon + 1);
    port = pt.empty() ? 0 : uint16_t(std::strtoul(pt.c_str(), nullptr, 10));
  } else if (!port_text.empty()) port = uint16_t(std::strtoul(port_text.c_str(), nullptr, 10));
  host_role_ = opt.join.empty();
  if (!host_role_ && !(opt.relay.empty() ? Address::parse(opt.join, 47777, &host_addr_) : parse_peer(opt.join, &host_addr_))) { error_ = "bad join address: " + opt.join; phase_ = Phase::Failed; return; }
  if (opt.link) link_ = opt.link;
  else {
    auto udp = std::make_unique<UdpLink>(port);
    if (!udp->valid()) { error_ = "cannot bind UDP port " + std::to_string(port); phase_ = Phase::Failed; return; }
    link_ = udp.get();
    own_link_ = std::move(udp);
  }
  if (!opt.relay.empty()) {
    NatConfig nc;
    if (!Address::parse(opt.relay, 47778, &nc.server)) { error_ = "bad relay address: " + opt.relay; phase_ = Phase::Failed; return; }
    nat_ = std::make_unique<NatLink>(link_, nc);
    link_ = nat_.get();
  }
  Config tc = opt.transport;
  if (host_role_) players_ = std::clamp<uint32_t>(opt.players, 2, 16);
  tc.max_clients = 32;
  host_ = std::make_unique<Host>(link_, tc);
  host_->listen();
  members_.resize(host_role_ ? players_ : 0);
  if (host_role_) {
    members_[0].used = true;
    slot_ = 0;
    seed_ = opt.seed ? opt.seed : uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) * 0x9E3779B97F4A7C15ULL | 1;
    phase_ = Phase::Lobby;
  }
}

P2PSession::~P2PSession() = default;

uint32_t P2PSession::joined() const {
  uint32_t n = 0;
  for (auto& m : members_) n += m.used ? 1 : 0;
  return n;
}

bool P2PSession::rtt_of(uint32_t slot, double* rtt, double* loss) const {
  if (slot >= members_.size() || !members_[slot].conn) return false;
  Stats st;
  if (!host_->stats(members_[slot].conn, &st)) return false;
  if (rtt) *rtt = st.rtt;
  if (loss) *loss = st.loss;
  return true;
}

void P2PSession::finish(Phase p, const std::string& why) {
  if (phase_ == Phase::Ended || phase_ == Phase::Failed) return;
  phase_ = p;
  error_ = why;
  if (p == Phase::Failed && host_) host_->disconnect_all(now_);
  if (end_cb_) end_cb_(why);
}

void P2PSession::leave() {
  if (phase_ == Phase::Ended || phase_ == Phase::Failed) return;
  host_->disconnect_all(now_);
  finish(Phase::Ended, "left the match");
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------

void P2PSession::update(double now) {
  if (phase_ == Phase::Failed || !host_) return;
  now_ = now;
  if (nat_) nat_->update(now);
  if (!host_role_ && !host_conn_ && phase_ == Phase::Connecting) {
    host_conn_ = host_->connect(host_addr_, now);
    if (!host_conn_) { finish(Phase::Failed, "cannot reach the lobby host"); return; }
    dialled_[host_conn_] = kJoin;
  }
  host_->update(now);
  Event e;
  while (host_->poll(&e)) {
    if (e.type == Event::Type::Connected) on_connected(e.conn);
    else if (e.type == Event::Type::Message) on_message(e.conn, e.data);
    else if (e.type == Event::Type::Disconnected) on_disconnected(e.conn, e.reason);
  }
  for (auto it = rejected_.begin(); it != rejected_.end();) {   // give a rejected joiner time to read why
    if (now - it->second > 1.0) { host_->disconnect(it->first, now); it = rejected_.erase(it); } else ++it;
  }
  if (phase_ == Phase::Lobby) {
    if (now - last_dial_ > 0.5) { last_dial_ = now; dial_missing(); }
    maybe_ready();
    maybe_start();
  }
  if (phase_ == Phase::Running && ls_) {
    ls_->update(now);
    if (is_coord() && !departing_.empty()) {
      for (auto& [s, d] : departing_) {
        if (d.decided || now - d.started < kDepartureTimeout) continue;
        // Survivors that never answered are gone as well.
        for (uint32_t i = 0; i < members_.size(); ++i)
          if (members_[i].used && members_[i].alive && i != s && !departing_.count(i) && !d.reports.count(i)) { gone(i); break; }
      }
      check_departures();
    }
  }
  if (suspect_since_ >= 0 && phase_ == Phase::Running && now - suspect_since_ > kTakeoverGrace) { finish(Phase::Ended, "the host left"); return; }   // nobody else saw it: we are the one that dropped out
  host_->update(now);   // flush what the callbacks above queued
}

void P2PSession::on_connected(uint32_t conn) {
  auto it = dialled_.find(conn);
  if (it == dialled_.end()) return;     // someone dialled us: they identify themselves with a Hello
  std::vector<uint8_t> hello{kHello};
  if (it->second == kJoin) { hello.push_back(0); hello.push_back(0); }
  else {
    hello.push_back(1);
    hello.push_back(uint8_t(slot_));
    slot_of_conn_[conn] = it->second;
    members_[it->second].conn = conn;
  }
  send_ctl(conn, hello);
}

void P2PSession::on_message(uint32_t conn, const std::vector<uint8_t>& data) {
  if (data.empty()) return;
  Reader r{data.data() + 1, data.size() - 1};
  const uint8_t type = data[0];
  auto sit = slot_of_conn_.find(conn);
  const bool known = sit != slot_of_conn_.end();
  const uint32_t from = known ? sit->second : 0xFFFFFFFFu;

  if (type == kLockstep) {
    if (!known) return;
    if (ls_) ls_->on_message(from, r.p, r.n);
    else if (early_.size() < 256) early_.emplace_back(from, std::vector<uint8_t>(r.p, r.p + r.n));
    return;
  }
  switch (type) {
    case kHello: {
      const uint8_t kind = r.u8(), s = r.u8();
      if (r.bad) return;
      if (kind == 0) {   // a joiner asks for a slot (we are the host)
        if (!host_role_) return;
        std::vector<uint8_t> rej{kReject, 0};
        if (phase_ != Phase::Lobby) { rej[1] = kRejectStarted; send_ctl(conn, rej); rejected_[conn] = now_; return; }
        uint32_t slot = 0;
        for (uint32_t i = 1; i < members_.size(); ++i) if (!members_[i].used) { slot = i; break; }
        if (!slot) { rej[1] = kRejectFull; send_ctl(conn, rej); rejected_[conn] = now_; return; }
        members_[slot] = Member{true, true, false, host_->address_of(conn), conn};
        slot_of_conn_[conn] = slot;
        std::vector<uint8_t> w{kWelcome, uint8_t(slot), uint8_t(players_)};
        send_ctl(conn, w);
        broadcast_roster();
      } else if (s < members_.size() || (!host_role_ && s < 16)) {   // a peer's mesh connection
        if (known || s == slot_) return;
        if (s >= members_.size()) members_.resize(s + 1);
        slot_of_conn_[conn] = s;
        members_[s].conn = conn;
        if (!members_[s].used) members_[s].used = true;
      }
      break;
    }
    case kWelcome: {
      if (host_role_ || conn != host_conn_) return;
      slot_ = r.u8();
      players_ = r.u8();
      if (r.bad || players_ < 2 || players_ > 16 || slot_ == 0 || slot_ >= players_) { finish(Phase::Failed, "bad welcome from the lobby host"); return; }
      members_.resize(players_);
      members_[0] = Member{true, true, false, host_addr_, host_conn_};
      slot_of_conn_[host_conn_] = 0;
      members_[slot_].used = true;
      phase_ = Phase::Lobby;
      break;
    }
    case kRoster: {
      if (host_role_ || conn != host_conn_ || members_.empty()) return;
      const uint32_t n = r.u8();
      for (uint32_t i = 0; i < n && !r.bad; ++i) {
        const uint32_t s = r.u8(), ip = r.u32(), port = r.u16();
        if (r.bad || s >= members_.size() || s == slot_ || s == 0) continue;
        members_[s].used = true;
        if (members_[s].addr.ip != ip || members_[s].addr.port != port) members_[s].addr = Address{ip, uint16_t(port)};
      }
      dial_missing();
      break;
    }
    case kReject: {
      if (conn != host_conn_) return;
      finish(Phase::Failed, r.u8() == kRejectFull ? "the lobby is full" : "the match has already started");
      break;
    }
    case kReady: {
      if (!host_role_ || !known || from >= members_.size()) return;
      members_[from].ready = true;
      break;
    }
    case kStart: {
      if (host_role_ || from != 0 || phase_ != Phase::Lobby) return;
      LockstepConfig c;
      const uint64_t seed = r.u64();
      c.frame_rate = r.u32() / 1000.0;
      c.input_delay = r.u8();
      c.checksum_interval = r.u16();
      c.max_input_bytes = r.u8();
      c.max_catchup = r.u8();
      c.history = r.u16();
      c.rollback = r.u8() != 0;
      c.max_rollback = r.u8();
      if (r.bad) { finish(Phase::Failed, "bad start message"); return; }
      begin(seed, c);
      break;
    }
    case kGone: {
      if (!is_coord() || phase_ != Phase::Running || !known) return;
      const uint32_t s = r.u8();
      if (!r.bad && s < members_.size()) gone(s);
      break;
    }
    case kCoordLost: {   // a peer lost the coordinator and thinks we are next in line
      if (!known || phase_ != Phase::Running || !opt_.host_migration) return;
      const uint32_t c = r.u8();
      if (!r.bad) coordinator_lost(c, from, true);
      break;
    }
    case kFreezeReq: {
      if (!ls_ || !known) return;
      const uint32_t s = r.u8();
      if (r.bad || s >= members_.size()) return;
      if (from != coord_) {   // the coordinator is gone and the next in line has taken over: it announces itself by asking us to freeze the old one
        if (!opt_.host_migration || s != coord_ || from != next_coordinator(coord_)) return;
        coord_ = from;
        if (host_cb_) host_cb_(coord_);
      }
      std::vector<uint8_t> rep{kReport, uint8_t(s)};
      put32(rep, ls_->freeze_player(s));
      send_ctl(members_[coord_].conn, rep);
      break;
    }
    case kReport: {
      if (!is_coord() || !known) return;
      const uint32_t s = r.u8(), next = r.u32();
      if (r.bad) return;
      auto d = departing_.find(s);
      if (d != departing_.end()) d->second.reports[from] = next;
      check_departures();
      break;
    }
    case kLeave: {
      if (is_coord() || from != coord_ || !ls_) return;
      const uint32_t s = r.u8(), frame = r.u32(), holder = r.u8();
      if (!r.bad && s < members_.size()) apply_leave(s, frame, holder);
      break;
    }
    case kRelayReq: {
      if (!known || !ls_) return;
      const uint32_t s = r.u8(), f0 = r.u32(), f1 = r.u32();
      if (r.bad || s >= members_.size()) return;
      auto in = ls_->inputs_range(s, f0, f1);
      std::vector<uint8_t> out{kRelay, uint8_t(s)};
      put32(out, f0);
      put32(out, in.empty() && f1 > f0 ? 0xFFFFFFFFu : uint32_t(in.size()));   // 0xFFFFFFFF: cannot serve
      for (auto& v : in) { out.push_back(uint8_t(v.size())); out.insert(out.end(), v.begin(), v.end()); }
      send_ctl(conn, out);
      break;
    }
    case kRelay: {
      if (!known || !ls_) return;
      const uint32_t s = r.u8(), f0 = r.u32(), count = r.u32();
      if (r.bad || s >= members_.size()) return;
      auto aw = awaiting_relay_.find(s);
      if (aw == awaiting_relay_.end()) return;
      if (count == 0xFFFFFFFFu) { finish(Phase::Ended, "cannot recover a departed player's inputs (history too short)"); return; }
      std::vector<std::vector<uint8_t>> in;
      for (uint32_t i = 0; i < count && !r.bad; ++i) { const uint32_t n = r.u8(); if (r.n < n) { r.bad = true; break; } in.emplace_back(r.p, r.p + n); r.p += n; r.n -= n; }
      if (r.bad) return;
      ls_->provide_inputs(s, f0, in);
      if (ls_->received_until(s) >= aw->second) {
        const uint32_t frame = aw->second;
        awaiting_relay_.erase(aw);
        if (ls_->remove_player(s, frame)) { members_[s].alive = false; if (left_cb_) left_cb_(s, frame); }
        else finish(Phase::Ended, "desynchronised while removing a player");
      }
      break;
    }
    case kKick:
      if (from == coord_) finish(Phase::Ended, "removed from the match by the host");
      break;
    default: break;
  }
}

void P2PSession::on_disconnected(uint32_t conn, DisconnectReason why) {
  auto sit = slot_of_conn_.find(conn);
  const bool dial = dialled_.count(conn) != 0;
  dialled_.erase(conn);
  rejected_.erase(conn);
  if (sit == slot_of_conn_.end()) {
    if (conn == host_conn_ && phase_ == Phase::Connecting) finish(Phase::Failed, std::string("cannot reach the lobby host (") + reason_name(why) + ")");
    return;
  }
  const uint32_t slot = sit->second;
  slot_of_conn_.erase(sit);
  if (slot < members_.size()) members_[slot].conn = 0;
  if (phase_ == Phase::Lobby) {
    if (slot == 0 && !host_role_) { finish(Phase::Failed, "the lobby host left"); return; }
    if (host_role_ && slot < members_.size()) { members_[slot] = Member(); broadcast_roster(); }
    (void)dial;
    return;
  }
  if (phase_ != Phase::Running) return;
  if (slot == coord_ && !is_coord()) {
    if (!opt_.host_migration) { finish(Phase::Ended, "the host left"); return; }
    coordinator_lost(slot, slot_, why == DisconnectReason::Remote);   // (a host that says goodbye needs no second opinion)
    return;
  }
  if (slot < members_.size() && members_[slot].alive) {
    if (is_coord()) gone(slot);
    else {
      std::vector<uint8_t> g{kGone, uint8_t(slot)};
      send_ctl(members_[coord_].conn, g);
    }
  }
  if (coord_wait_ != kJoin && slot == coord_wait_) coordinator_lost(coord_, slot_, false);   // the one we were waiting on to take over has gone as well
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------

void P2PSession::broadcast_roster() {
  std::vector<uint8_t> m{kRoster, 0};
  uint32_t n = 0;
  for (uint32_t s = 1; s < members_.size(); ++s)
    if (members_[s].used) { m.push_back(uint8_t(s)); put32(m, members_[s].addr.ip); put16(m, members_[s].addr.port); ++n; }
  m[1] = uint8_t(n);
  for (uint32_t s = 1; s < members_.size(); ++s)
    if (members_[s].used && members_[s].conn) send_ctl(members_[s].conn, m);
}

void P2PSession::dial_missing() {
  if (host_role_ || phase_ != Phase::Lobby) return;
  for (uint32_t s = 1; s < slot_; ++s) {
    Member& m = members_[s];
    if (!m.used || m.conn || !m.addr.valid()) continue;
    bool busy = false;
    for (auto& [c, to] : dialled_) if (to == s) busy = true;
    if (busy) continue;
    const uint32_t c = host_->connect(m.addr, now_);
    if (c) dialled_[c] = s;
  }
}

bool P2PSession::mesh_complete() const {
  if (members_.size() != players_) return false;
  for (uint32_t s = 0; s < players_; ++s)
    if (s != slot_ && (!members_[s].used || !members_[s].conn)) return false;
  return true;
}

void P2PSession::maybe_ready() {
  if (host_role_ || sent_ready_ || !mesh_complete()) return;
  sent_ready_ = true;
  send_ctl(members_[0].conn, {kReady});
}

bool P2PSession::start() {
  if (!host_role_ || phase_ != Phase::Lobby || !mesh_complete()) return false;
  for (uint32_t s = 1; s < players_; ++s) if (!members_[s].ready) return false;
  std::vector<uint8_t> m{kStart};
  put64(m, seed_);
  const LockstepConfig& c = opt_.lockstep;
  put32(m, uint32_t(c.frame_rate * 1000.0 + 0.5));
  m.push_back(uint8_t(c.input_delay));
  put16(m, c.checksum_interval);
  m.push_back(uint8_t(std::min<uint32_t>(c.max_input_bytes, 255)));
  m.push_back(uint8_t(c.max_catchup));
  put16(m, std::max<uint32_t>(c.history, 120));
  m.push_back(c.rollback ? 1 : 0);
  m.push_back(uint8_t(c.max_rollback));
  for (uint32_t s = 1; s < players_; ++s) send_ctl(members_[s].conn, m);
  LockstepConfig used = c;
  used.history = std::max<uint32_t>(c.history, 120);
  begin(seed_, used);
  return true;
}

void P2PSession::maybe_start() {
  if (host_role_ && opt_.auto_start) start();
}

void P2PSession::begin(uint64_t seed, const LockstepConfig& cfg) {
  seed_ = seed;
  LockstepConfig c = cfg;
  c.players = players_;
  c.local = slot_;
  LockstepSession* ls = nullptr;
  ls_ = std::make_unique<LockstepSession>(c, [this](uint32_t slot, bool reliable, const uint8_t* d, size_t n) {
    if (slot >= members_.size() || !members_[slot].conn) return;
    std::vector<uint8_t> buf(n + 1);
    buf[0] = kLockstep;
    std::memcpy(buf.data() + 1, d, n);
    host_->send(members_[slot].conn, reliable ? Channel::Reliable : Channel::Unreliable, buf);
  });
  ls = ls_.get();
  ls->set_step(step_);
  ls->set_checksum(checksum_);
  if (save_) ls->set_state_io(save_, load_);
  ls->on_desync(desync_);
  if (!input_.empty()) ls->set_local_input(input_);
  phase_ = Phase::Running;
  if (start_cb_) start_cb_(slot_, players_, seed_);
  for (auto& [s, msg] : early_) ls->on_message(s, msg.data(), msg.size());
  early_.clear();
}

// ---- leaving --------------------------------------------------------------------------------------------------------------------------------------------------

// Host: a player is gone (connection lost, reported by a peer, or silent past the departure timeout).
void P2PSession::gone(uint32_t slot) {
  if (!is_coord() || phase_ != Phase::Running || slot == slot_ || slot >= members_.size() || !members_[slot].used) return;
  if (!members_[slot].alive || departing_.count(slot)) return;
  start_departure(slot);
}

void P2PSession::start_departure(uint32_t slot) {
  Departure d;
  d.started = now_;
  d.reports[slot_] = ls_->freeze_player(slot);
  departing_[slot] = d;
  std::vector<uint8_t> req{kFreezeReq, uint8_t(slot)};
  for (uint32_t s = 0; s < members_.size(); ++s)
    if (s != slot && s != slot_ && members_[s].used && members_[s].alive && !departing_.count(s) && members_[s].conn) send_ctl(members_[s].conn, req);
  if (members_[slot].conn) { send_ctl(members_[slot].conn, {kKick}); }
  check_departures();
}

void P2PSession::check_departures() {
  if (!is_coord() || !ls_) return;
  for (auto& [slot, d] : departing_) {
    if (d.decided) continue;
    uint32_t newest = 0, holder = 0;
    bool all = true;
    for (uint32_t s = 0; s < members_.size(); ++s) {
      if (!members_[s].used || s == slot || departing_.count(s) || !members_[s].alive) continue;
      auto it = d.reports.find(s);
      if (it == d.reports.end()) { all = false; break; }
      if (it->second >= newest) { newest = it->second; holder = s; }
    }
    if (!all) continue;
    d.decided = true;
    std::vector<uint8_t> m{kLeave, uint8_t(slot)};
    put32(m, newest);
    m.push_back(uint8_t(holder));
    for (uint32_t s = 0; s < members_.size(); ++s)
      if (s != slot && s != slot_ && members_[s].used && members_[s].alive && !departing_.count(s) && members_[s].conn) send_ctl(members_[s].conn, m);
    apply_leave(slot, newest, holder);
  }
}

// Every survivor: remove `slot` from `frame` on; first fetch the leaver's inputs we are missing from the peer that has the most.
void P2PSession::apply_leave(uint32_t slot, uint32_t frame, uint32_t holder) {
  if (!ls_ || slot >= members_.size()) return;
  ls_->freeze_player(slot);
  const uint32_t have = ls_->received_until(slot);
  if (have >= frame) {
    if (ls_->remove_player(slot, frame)) { members_[slot].alive = false; if (left_cb_) left_cb_(slot, frame); }
    else finish(Phase::Ended, "desynchronised while removing a player");
    return;
  }
  if (holder >= members_.size() || !members_[holder].conn) { finish(Phase::Ended, "cannot recover a departed player's inputs"); return; }
  awaiting_relay_[slot] = frame;
  std::vector<uint8_t> req{kRelayReq, uint8_t(slot)};
  put32(req, have);
  put32(req, frame);
  send_ctl(members_[holder].conn, req);
}

// ---- host migration -------------------------------------------------------------------------------------------------------------------------------------------

// The slot that referees departures after `after` is gone: the lowest slot behind it that is alive and that we can still reach (ourselves included).
uint32_t P2PSession::next_coordinator(uint32_t after) const {
  for (uint32_t s = after + 1; s < members_.size(); ++s)
    if (members_[s].used && members_[s].alive && (s == slot_ || members_[s].conn)) return s;
  return kJoin;
}

// The coordinator `old` is gone as far as `reporter` can tell. Whoever is next in line takes over and removes it like any other leaver; the rest wait for that.
// A peer only takes over when another peer confirms the loss (or it is told so): one that has lost everybody is the one that dropped out, not the host.
void P2PSession::coordinator_lost(uint32_t old, uint32_t reporter, bool confirmed) {
  if (phase_ != Phase::Running || !ls_ || old != coord_ || old == slot_) return;
  const uint32_t next = next_coordinator(old);
  if (next == kJoin) { finish(Phase::Ended, "the host left"); return; }
  if (next != slot_) {   // not us: tell the one who is (it may not have noticed yet)
    if (reporter != slot_ && next <= reporter) return;   // (views differ: do not bounce it back)
    coord_wait_ = next;
    send_ctl(members_[next].conn, {kCoordLost, uint8_t(old)});
    return;
  }
  if (reporter == slot_ && !confirmed) {   // only we noticed so far (and it was not an announced departure): wait for company
    if (suspect_since_ < 0) suspect_since_ = now_;
    return;
  }
  coord_ = slot_;
  coord_wait_ = kJoin;
  suspect_since_ = -1;
  members_[old].conn = 0;
  if (host_cb_) host_cb_(coord_);
  gone(old);
  for (uint32_t s = 0; s < members_.size(); ++s)   // anyone else we cannot reach goes too
    if (s != slot_ && members_[s].used && members_[s].alive && !members_[s].conn && !departing_.count(s)) gone(s);
}

}  // namespace ignis::net
