#include "net/p2p.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "net/determinism.h"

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
  kJoinOffer = 15, // coordinator -> late joiner {slot, players, coord, seed, config, frame, active mask, roster}
  kJoinProp = 16,  // coordinator -> peers {u8 slot, u32 frame}: pause at `frame`
  kJoinAck = 17,   // peer -> coordinator {u8 slot, u8 ok}
  kJoinGo = 18,    // coordinator -> peers {u8 slot, u32 frame}: the player is in from `frame`
  kJoinCancel = 19,// coordinator -> peers {u8 slot}
  kJoinState = 20, // coordinator -> joiner {u32 frame, u32 total, u32 offset, u64 hash, bytes}
};
enum : uint8_t { kRejectFull = 1, kRejectStarted = 2, kRejectBusy = 3, kRejectNotHost = 4, kRejectNoJoin = 5 };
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
double kTakeoverGrace = 3.0;
double kJoinAckTimeout = 5.0, kJoinGoTimeout = 15.0, kJoinSettle = 20.0, kJoinerTimeout = 30.0;
constexpr uint32_t kChunk = 16384;
constexpr size_t kMaxState = 8u << 20;   // a successor that nobody backs up gives up after this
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
  if (phase_ == Phase::Lobby && joining_ && now - joining_since_ > kJoinerTimeout) { finish(Phase::Failed, "the snapshot of the running match never arrived"); return; }
  if (phase_ == Phase::Running && ls_) {
    join_tick();
    ls_->update(now);
    join_tick();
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
        std::vector<uint8_t> rej{kReject, 0};
        if (phase_ == Phase::Running) {
          if (!is_coord()) rej[1] = kRejectNotHost;
          else if (!late_join_) rej[1] = kRejectStarted;
          else { begin_join(conn); return; }
          send_ctl(conn, rej); rejected_[conn] = now_;
          return;
        }
        if (!host_role_) return;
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
        if (!members_[s].used && phase_ != Phase::Running) members_[s].used = true;   // (a late joiner becomes a member when the join is agreed)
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
        if (!members_[s].used) sent_ready_ = false;   // the mesh has grown: say again when it is complete
        members_[s].used = true;
        if (members_[s].addr.ip != ip || members_[s].addr.port != port) members_[s].addr = Address{ip, uint16_t(port)};
      }
      dial_missing();
      break;
    }
    case kReject: {
      if (conn != host_conn_) return;
      const uint8_t why = r.u8();
      finish(Phase::Failed, why == kRejectFull ? "the lobby is full" : why == kRejectBusy ? "another player is joining right now, try again" : why == kRejectNotHost ? "this peer is not the host of the match" : why == kRejectNoJoin ? "the match cannot take late joiners" : "the match has already started");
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
      c.absent = r.u32();
      late_join_ = r.u8() != 0;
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
    case kJoinOffer: {
      if (conn != host_conn_ || phase_ != Phase::Connecting) return;
      const uint32_t slot = r.u8(), players = r.u8(), coord = r.u8();
      const uint64_t seed = r.u64();
      LockstepConfig c;
      c.frame_rate = r.u32() / 1000.0;
      c.input_delay = r.u8();
      c.checksum_interval = r.u16();
      c.max_input_bytes = r.u8();
      c.max_catchup = r.u8();
      c.history = r.u16();
      c.rollback = r.u8() != 0;
      c.max_rollback = r.u8();
      const uint32_t frame = r.u32(), mask = r.u32(), late = r.u8(), n = r.u8();
      if (r.bad || players < 2 || players > 16 || slot >= players || coord >= players || !save_ || !load_) { finish(Phase::Failed, save_ && load_ ? "bad join offer" : "joining a running match needs the state callbacks (set_state_io)"); return; }
      members_.assign(players, Member());
      for (uint32_t i = 0; i < n && !r.bad; ++i) {
        const uint32_t s = r.u8(), ip = r.u32(), port = r.u16();
        if (r.bad || s >= players || s == slot) continue;
        members_[s].used = true;
        members_[s].addr = Address{ip, uint16_t(port)};
      }
      if (r.bad) { finish(Phase::Failed, "bad join offer"); return; }
      slot_ = slot; players_ = players; seed_ = seed; coord_ = coord; late_join_ = late != 0;
      members_[slot_].used = true;
      members_[coord] = Member{true, true, false, host_addr_, host_conn_};
      slot_of_conn_[host_conn_] = coord;
      join_cfg_ = c; join_frame_ = frame; join_mask_ = mask;
      joining_ = true; joining_since_ = now_;
      state_.clear(); state_have_ = 0;
      phase_ = Phase::Lobby;
      dial_missing();
      break;
    }
    case kJoinState: {
      if (!joining_ || from != coord_) return;
      const uint32_t frame = r.u32(), total = r.u32(), offset = r.u32();
      const uint64_t hash = r.u64();
      if (r.bad || frame != join_frame_ || total > kMaxState || offset > total || r.n > total - offset) { finish(Phase::Failed, "bad state snapshot"); return; }
      if (state_.size() != total) { state_.assign(total, 0); state_have_ = 0; }
      state_hash_ = hash;
      std::memcpy(state_.data() + offset, r.p, r.n);
      state_have_ += r.n;
      if (state_have_ >= total) finish_join();
      break;
    }
    case kJoinProp: {
      if (from != coord_ || !ls_ || phase_ != Phase::Running) return;
      const uint32_t slot = r.u8(), frame = r.u32();
      if (r.bad || slot >= members_.size()) return;
      const bool ok = !join_.active && ls_->frame() < frame && late_join_;
      if (ok) { join_ = JoinOp(); join_.active = true; join_.slot = slot; join_.frame = frame; join_.started = now_; ls_->set_barrier(frame); }
      send_ctl(members_[coord_].conn, {kJoinAck, uint8_t(slot), uint8_t(ok ? 1 : 0)});
      break;
    }
    case kJoinAck: {
      if (!is_coord() || !known || !join_.active || join_.go) return;
      const uint32_t slot = r.u8(), ok = r.u8();
      if (r.bad || slot != join_.slot) return;
      if (!ok) { cancel_join("a peer could not pause in time"); return; }
      join_.acks[from] = true;
      break;
    }
    case kJoinGo: {
      if (from != coord_ || !ls_) return;
      const uint32_t slot = r.u8(), frame = r.u32();
      if (r.bad || !join_.active || slot != join_.slot || frame != join_.frame) return;
      apply_join(slot, frame);
      break;
    }
    case kJoinCancel: {
      if (from != coord_ || !join_.active || join_.go) return;
      if (ls_) ls_->set_barrier(~0u);
      join_ = JoinOp();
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
    if (joining_ && slot == coord_) { finish(Phase::Failed, "the host left while we were joining"); return; }
    if (slot == 0 && !host_role_ && !joining_) { finish(Phase::Failed, "the lobby host left"); return; }
    if (host_role_ && slot < members_.size()) { members_[slot] = Member(); broadcast_roster(); }
    (void)dial;
    return;
  }
  if (phase_ != Phase::Running) return;
  if (join_.active && !join_.go && is_coord() && slot == join_.slot) { cancel_join("the joiner dropped"); return; }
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
  for (auto& mem : members_) mem.ready = false;   // a new peer is joining the mesh: everybody confirms again when theirs is complete
  for (uint32_t s = 1; s < members_.size(); ++s)
    if (members_[s].used && members_[s].conn) send_ctl(members_[s].conn, m);
}

void P2PSession::dial_missing() {
  if (host_role_ || phase_ != Phase::Lobby) return;
  for (uint32_t s = 0; s < members_.size() && (joining_ || s < slot_); ++s) {
    if (s == 0 && !joining_) continue;
    if (s == slot_) continue;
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
    if (s != slot_ && members_[s].used && !members_[s].conn) return false;
  return true;
}

void P2PSession::maybe_ready() {
  if (host_role_ || joining_ || sent_ready_ || !mesh_complete()) return;
  sent_ready_ = true;
  send_ctl(members_[0].conn, {kReady});
}

bool P2PSession::start() {
  if (!host_role_ || phase_ != Phase::Lobby || !mesh_complete()) return false;
  if (joined() < std::clamp<uint32_t>(opt_.min_players ? opt_.min_players : players_, 2, players_)) return false;
  uint32_t absent = 0;
  for (uint32_t s = 0; s < players_; ++s) if (!members_[s].used) absent |= 1u << s;
  for (uint32_t s = 1; s < players_; ++s) if (members_[s].used && !members_[s].ready) return false;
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
  put32(m, absent);
  m.push_back(opt_.late_join ? 1 : 0);
  late_join_ = opt_.late_join;
  for (uint32_t s = 1; s < players_; ++s) if (members_[s].used) send_ctl(members_[s].conn, m);
  LockstepConfig used = c;
  used.history = std::max<uint32_t>(c.history, 120);
  used.absent = absent;
  begin(seed_, used);
  return true;
}

void P2PSession::maybe_start() {
  if (host_role_ && opt_.auto_start) start();
}

void P2PSession::begin(uint64_t seed, const LockstepConfig& cfg, const std::vector<uint8_t>* state) {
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
  if (state && load_) load_(*state);   // a late joiner: the callback above set up the simulation, the snapshot brings it to the frame we enter at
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

// ---- late join --------------------------------------------------------------------------------------------------------------------------------------------------

// Coordinator: a peer asks to join a running match. Pick a slot and a frame far enough ahead for everybody to hear about it, ask everyone to pause there,
// and when they all have (and we have the state of that frame) say go.
void P2PSession::begin_join(uint32_t conn) {
  std::vector<uint8_t> rej{kReject, 0};
  auto refuse = [&](uint8_t why) { rej[1] = why; send_ctl(conn, rej); rejected_[conn] = now_; };
  if (!ls_ || !save_ || !load_) { refuse(kRejectNoJoin); return; }
  if (join_.active || joining_) { refuse(kRejectBusy); return; }
  uint32_t slot = players_;
  for (uint32_t i = 0; i < members_.size(); ++i) if (i != slot_ && (!members_[i].used || !members_[i].alive)) { slot = i; break; }
  if (slot >= players_) { refuse(kRejectFull); return; }
  const LockstepConfig& lc = ls_->config();
  const uint32_t margin = uint32_t(lc.frame_rate) + 2 * (lc.input_delay + (lc.rollback ? lc.max_rollback : 0)) + 10;
  join_ = JoinOp();
  join_.active = true;
  join_.slot = slot;
  join_.frame = ls_->frame() + margin;
  join_.conn = conn;
  join_.started = now_;
  // the joiner's slot: connected, but not in the match until `go`
  if (members_[slot].conn && members_[slot].conn != conn) host_->disconnect(members_[slot].conn, now_);
  members_[slot] = Member{true, false, false, host_->address_of(conn), conn};
  slot_of_conn_[conn] = slot;
  uint32_t mask = 0;
  std::vector<uint8_t> offer{kJoinOffer, uint8_t(slot), uint8_t(players_), uint8_t(slot_)};
  put64(offer, seed_);
  put32(offer, uint32_t(lc.frame_rate * 1000.0 + 0.5));
  offer.push_back(uint8_t(lc.input_delay));
  put16(offer, lc.checksum_interval);
  offer.push_back(uint8_t(std::min<uint32_t>(lc.max_input_bytes, 255)));
  offer.push_back(uint8_t(lc.max_catchup));
  put16(offer, lc.history);
  offer.push_back(lc.rollback ? 1 : 0);
  offer.push_back(uint8_t(lc.max_rollback));
  for (uint32_t i = 0; i < members_.size(); ++i) if (i != slot && members_[i].used && members_[i].alive && !departing_.count(i)) mask |= 1u << i;
  mask |= 1u << slot;   // (the joiner itself is in from the join frame)
  put32(offer, join_.frame);
  put32(offer, mask);
  offer.push_back(1);
  const size_t count_at = offer.size();
  offer.push_back(0);
  uint32_t n = 0;
  for (uint32_t i = 0; i < members_.size(); ++i)
    if (i != slot && members_[i].used && members_[i].alive && !departing_.count(i)) { offer.push_back(uint8_t(i)); put32(offer, members_[i].addr.ip); put16(offer, members_[i].addr.port); ++n; }
  offer[count_at] = uint8_t(n);
  send_ctl(conn, offer);
  ls_->set_barrier(join_.frame);
  std::vector<uint8_t> prop{kJoinProp, uint8_t(slot)};
  put32(prop, join_.frame);
  for (uint32_t i = 0; i < members_.size(); ++i)
    if (i != slot_ && i != slot && members_[i].used && members_[i].alive && !departing_.count(i)) send_ctl(members_[i].conn, prop);
}

void P2PSession::cancel_join(const char*) {
  if (!join_.active) return;
  if (is_coord()) {
    std::vector<uint8_t> m{kJoinCancel, uint8_t(join_.slot)};
    for (uint32_t i = 0; i < members_.size(); ++i)
      if (i != slot_ && i != join_.slot && members_[i].used && members_[i].alive && members_[i].conn) send_ctl(members_[i].conn, m);
    if (join_.conn) {
      send_ctl(join_.conn, {kReject, kRejectBusy});
      rejected_[join_.conn] = now_;
    }
    if (join_.slot < members_.size()) { slot_of_conn_.erase(members_[join_.slot].conn); members_[join_.slot] = Member(); }
  }
  if (ls_) ls_->set_barrier(~0u);
  join_ = JoinOp();
}

// Every peer, at the agreed frame: the player is in from `frame` on.
void P2PSession::apply_join(uint32_t slot, uint32_t frame) {
  if (!ls_ || slot >= members_.size()) return;
  if (!ls_->add_player(slot, frame)) { finish(Phase::Ended, "desynchronised while adding a player"); return; }
  members_[slot].used = true;
  members_[slot].alive = true;
  departing_.erase(slot);
  awaiting_relay_.erase(slot);
  ls_->set_barrier(~0u);
  join_.go = true;
  join_.go_at = now_;
  if (joined_cb_) joined_cb_(slot, frame);
}

// Coordinator: send go once everyone has paused and we hold the state; then stream the state. Everyone: watch the join through.
void P2PSession::join_tick() {
  if (!join_.active || !ls_) return;
  const uint32_t slot = join_.slot;
  if (!join_.go) {
    if (is_coord()) {
      if (!join_.have_blob && ls_->snapshot_at(join_.frame, &join_.blob)) {
        Hasher h;
        h.bytes(join_.blob.data(), join_.blob.size());
        join_.hash = h.digest();
        join_.have_blob = true;
        if (join_.blob.size() > kMaxState) { cancel_join("state too large"); return; }
      }
      bool all = join_.have_blob;
      for (uint32_t i = 0; i < members_.size() && all; ++i)
        if (i != slot_ && i != slot && members_[i].used && members_[i].alive && !departing_.count(i) && !join_.acks.count(i)) all = false;
      if (all) {
        std::vector<uint8_t> go{kJoinGo, uint8_t(slot)};
        put32(go, join_.frame);
        for (uint32_t i = 0; i < members_.size(); ++i)
          if (i != slot_ && i != slot && members_[i].used && members_[i].alive && !departing_.count(i)) send_ctl(members_[i].conn, go);
        apply_join(slot, join_.frame);
      } else if (now_ - join_.started > kJoinAckTimeout) { cancel_join("peers did not answer"); return; }
    } else if (now_ - join_.started > kJoinGoTimeout) { ls_->set_barrier(~0u); join_ = JoinOp(); return; }   // the coordinator vanished before it said go
    return;
  }
  // after go
  if (join_.have_blob && join_.sent < join_.blob.size() && members_[slot].conn) {
    while (join_.sent < join_.blob.size()) {
      const size_t n = std::min<size_t>(kChunk, join_.blob.size() - join_.sent);
      std::vector<uint8_t> m{kJoinState};
      put32(m, join_.frame);
      put32(m, uint32_t(join_.blob.size()));
      put32(m, uint32_t(join_.sent));
      put64(m, join_.hash);
      m.insert(m.end(), join_.blob.begin() + long(join_.sent), join_.blob.begin() + long(join_.sent + n));
      if (!host_->send(members_[slot].conn, Channel::Reliable, m)) break;   // backpressure: the rest follows on later updates
      join_.sent += n;
    }
  }
  if (ls_->received_until(slot) > join_.frame + ls_->config().input_delay) {   // they are up and running
    join_ = JoinOp();
    return;
  }
  if (is_coord() && now_ - join_.go_at > kJoinSettle) {   // it never came up: remove them again like anybody else who drops out
    join_ = JoinOp();
    gone(slot);
  }
}

// Joiner: the snapshot is complete: enter the match.
void P2PSession::finish_join() {
  Hasher h;
  h.bytes(state_.data(), state_.size());
  if (h.digest() != state_hash_) { finish(Phase::Failed, "the state snapshot arrived damaged"); return; }
  LockstepConfig c = join_cfg_;
  c.start_frame = join_frame_;
  c.absent = ~join_mask_ & (players_ >= 32 ? ~0u : ((1u << players_) - 1u));
  const std::vector<uint8_t> state = std::move(state_);
  state_.clear();
  joining_ = false;
  for (uint32_t i = 0; i < members_.size(); ++i) if (join_mask_ >> i & 1u) { members_[i].used = true; members_[i].alive = true; }
  begin(seed_, c, &state);
  for (uint32_t i = 0; i < members_.size(); ++i) if (!(join_mask_ >> i & 1u)) members_[i].alive = false;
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
