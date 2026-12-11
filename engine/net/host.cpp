#include "net/host.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

namespace ignis::net {

const char* reason_name(DisconnectReason r) {
  switch (r) {
    case DisconnectReason::Requested: return "requested";
    case DisconnectReason::Remote: return "closed by the other end";
    case DisconnectReason::TimedOut: return "timed out";
    case DisconnectReason::Rejected: return "rejected";
    case DisconnectReason::Full: return "server full";
    case DisconnectReason::BadProtocol: return "protocol mismatch";
  }
  return "";
}

namespace {

constexpr uint16_t kMagic = 0x4749;   // "IG"
enum PacketType : uint8_t { kRequest = 1, kChallenge = 2, kResponse = 3, kAccept = 4, kDenied = 5, kDisconnect = 6, kPayload = 10 };
constexpr size_t kRequestSize = 512;  // connect requests are padded so a challenge (much smaller) can never amplify
constexpr size_t kHeader = 19;        // magic u16, type u8, token u64, seq u16, ack u16, ack_bits u32
constexpr size_t kReliableOverhead = 11, kUnreliableOverhead = 3, kSequencedOverhead = 5;
constexpr uint32_t kRecvWindow = 2048;
constexpr double kPendingLifetime = 5.0, kUnreliableLifetime = 1.0;
constexpr size_t kSentRing = 256;

struct Writer {
  std::vector<uint8_t>& b;
  void u8(uint8_t v) { b.push_back(v); }
  void u16(uint16_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
  void u32(uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }
  void u64(uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back(uint8_t(v >> (8 * i))); }
  void bytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
};
struct Reader {
  const uint8_t* p; size_t n; size_t i = 0; bool bad = false;
  Reader(const uint8_t* d, size_t sz) : p(d), n(sz) {}
  bool has(size_t k) { if (i + k > n) { bad = true; return false; } return true; }
  uint8_t u8() { return has(1) ? p[i++] : 0; }
  uint16_t u16() { if (!has(2)) return 0; const uint16_t v = uint16_t(p[i] | (p[i + 1] << 8)); i += 2; return v; }
  uint32_t u32() { if (!has(4)) return 0; uint32_t v = 0; for (int k = 0; k < 4; ++k) v |= uint32_t(p[i + k]) << (8 * k); i += 4; return v; }
  uint64_t u64() { if (!has(8)) return 0; uint64_t v = 0; for (int k = 0; k < 8; ++k) v |= uint64_t(p[i + k]) << (8 * k); i += 8; return v; }
  const uint8_t* take(size_t k) { if (!has(k)) return nullptr; const uint8_t* r = p + i; i += k; return r; }
  size_t left() const { return n - i; }
};

inline bool seq_greater(uint16_t a, uint16_t b) { return (a > b && a - b <= 32768) || (a < b && b - a > 32768); }

std::vector<uint8_t> simple_packet(uint8_t type) {
  std::vector<uint8_t> v;
  Writer w{v};
  w.u16(kMagic); w.u8(type);
  return v;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- connection state

struct Host::Conn {
  enum class State { Connecting, Challenged, Connected };
  struct Frame { uint32_t id = 0; uint16_t idx = 0, count = 1; std::vector<uint8_t> data; double last_sent = -1; int tries = 0; };
  struct OutMsg { Channel ch; uint16_t seq = 0; std::vector<uint8_t> data; double queued = 0; uint32_t tag = 0; };
  struct SentPacket { bool used = false, acked = false; uint16_t seq = 0; double time = 0; std::vector<uint32_t> frames, tracked; };

  uint32_t id = 0;
  Address addr;
  bool outgoing = false;
  State state = State::Connected;
  uint64_t client_salt = 0, server_salt = 0, token = 0;
  double created = 0, last_recv = 0, last_send = -1, last_request = 0;

  uint16_t local_seq = 0, loss_cursor = 0;
  bool got_any = false;
  uint16_t remote_seq = 0;
  uint32_t recv_bits = 0;
  bool need_ack = false;
  SentPacket sent[kSentRing];

  std::deque<OutMsg> out;
  uint16_t seq_out = 0;
  uint32_t next_tag = 1;
  std::map<uint32_t, Frame> pending;     // reliable frames waiting for an ack, by id
  uint32_t next_frame = 0;

  uint32_t next_deliver = 0;
  std::map<uint32_t, Frame> ooo;
  std::vector<uint8_t> assembling;
  uint16_t assembling_next = 0;
  bool assembling_active = false;
  bool has_seq_in = false;
  uint16_t seq_in = 0;

  Stats st;
  double bucket = 0, bucket_time = 0;

  double rto(int tries) const { const double base = st.rtt > 0 ? st.rtt * 1.5 + 0.02 : 0.2; return std::min(1.0, base) * double(1 << std::min(tries, 4)) > 2.0 ? 2.0 : std::min(1.0, base) * double(1 << std::min(tries, 4)); }
};

// ---------------------------------------------------------------------------------------------- host

Host::Host(Link* link, const Config& cfg) : link_(link), cfg_(cfg) {
  cfg_.mtu = std::min<uint32_t>(std::max<uint32_t>(cfg_.mtu, 576), 1472);
  if (cfg_.send_window > kRecvWindow / 2) cfg_.send_window = kRecvWindow / 2;
  rng_ = cfg.seed ? cfg.seed : ((uint64_t(std::random_device{}()) << 32) ^ std::random_device{}());
  if (!rng_) rng_ = 0x9E3779B97F4A7C15ull;
}
Host::~Host() = default;

uint64_t Host::random64() {
  rng_ ^= rng_ >> 12; rng_ ^= rng_ << 25; rng_ ^= rng_ >> 27;
  return rng_ * 0x2545F4914F6CDD1Dull;
}

uint32_t Host::connect(const Address& server, double now) {
  if (!server.valid()) return 0;
  now_ = now;
  if (auto it = by_addr_.find(server); it != by_addr_.end()) return it->second;
  auto c = std::make_unique<Conn>();
  c->id = next_id_++;
  c->addr = server;
  c->outgoing = true;
  c->state = Conn::State::Connecting;
  c->client_salt = random64() | 1;
  c->created = c->last_recv = c->last_request = now;
  std::vector<uint8_t> req = simple_packet(kRequest);
  Writer w{req};
  w.u32(cfg_.protocol); w.u64(c->client_salt);
  req.resize(kRequestSize, 0);
  send_raw(server, req);
  const uint32_t id = c->id;
  by_addr_[server] = id;
  conns_[id] = std::move(c);
  return id;
}

bool Host::poll(Event* e) {
  if (events_.empty()) return false;
  *e = std::move(events_.front());
  events_.pop_front();
  return true;
}

bool Host::connected(uint32_t conn) const { auto it = conns_.find(conn); return it != conns_.end() && it->second->state == Conn::State::Connected; }
Address Host::address_of(uint32_t conn) const { auto it = conns_.find(conn); return it == conns_.end() ? Address{} : it->second->addr; }
std::vector<uint32_t> Host::connections() const {
  std::vector<uint32_t> v;
  for (const auto& kv : conns_) if (kv.second->state == Conn::State::Connected) v.push_back(kv.first);
  return v;
}
size_t Host::client_count() const {
  size_t n = 0;
  for (const auto& kv : conns_) if (!kv.second->outgoing && kv.second->state == Conn::State::Connected) ++n;
  return n;
}
bool Host::stats(uint32_t conn, Stats* out) const {
  auto it = conns_.find(conn);
  if (it == conns_.end()) return false;
  *out = it->second->st;
  out->reliable_pending = uint32_t(it->second->pending.size());
  out->since_received = std::max(0.0, now_ - it->second->last_recv);
  return true;
}

bool Host::send(uint32_t conn, Channel ch, const uint8_t* data, size_t size) {
  auto it = conns_.find(conn);
  if (it == conns_.end() || it->second->state != Conn::State::Connected || (!data && size)) return false;
  Conn& c = *it->second;
  if (ch == Channel::Reliable) {
    if (size > cfg_.max_message) return false;
    const size_t chunk = cfg_.mtu - kHeader - kReliableOverhead;
    const size_t frags = std::max<size_t>(1, (size + chunk - 1) / chunk);
    if (frags > 65535 || c.pending.size() + frags > cfg_.send_window) return false;
    for (size_t f = 0; f < frags; ++f) {
      Conn::Frame fr;
      fr.id = c.next_frame++;
      fr.idx = uint16_t(f);
      fr.count = uint16_t(frags);
      const size_t off = f * chunk, n = std::min(chunk, size - off);
      fr.data.assign(data + off, data + off + n);
      c.pending[fr.id] = std::move(fr);
    }
    return true;
  }
  const size_t overhead = ch == Channel::Sequenced ? kSequencedOverhead : kUnreliableOverhead;
  if (size + overhead > cfg_.mtu - kHeader) return false;
  Conn::OutMsg m;
  m.ch = ch;
  m.seq = ch == Channel::Sequenced ? c.seq_out++ : 0;
  m.data.assign(data, data + size);
  m.queued = now_;
  c.out.push_back(std::move(m));
  return true;
}

uint32_t Host::send_tracked(uint32_t conn, Channel ch, const uint8_t* data, size_t size) {
  if (ch == Channel::Reliable) return 0;
  auto it = conns_.find(conn);
  if (it == conns_.end()) return 0;
  const uint32_t tag = it->second->next_tag;
  if (!send(conn, ch, data, size)) return 0;
  it->second->out.back().tag = tag;
  ++it->second->next_tag;
  if (!it->second->next_tag) it->second->next_tag = 1;
  return tag;
}

void Host::broadcast(Channel ch, const uint8_t* data, size_t size) { for (uint32_t id : connections()) send(id, ch, data, size); }

void Host::drop(uint32_t id, DisconnectReason why, bool notify_remote) {
  auto it = conns_.find(id);
  if (it == conns_.end()) return;
  Conn& c = *it->second;
  if (notify_remote && c.state != Conn::State::Connecting) {
    std::vector<uint8_t> p = simple_packet(kDisconnect);
    Writer w{p};
    w.u64(c.token);
    for (int i = 0; i < 3; ++i) send_raw(c.addr, p);
  }
  by_addr_.erase(c.addr);
  Event e;
  e.type = Event::Type::Disconnected;
  e.conn = id;
  e.reason = why;
  events_.push_back(std::move(e));
  conns_.erase(it);
}

void Host::disconnect(uint32_t conn, double now) { now_ = now; drop(conn, DisconnectReason::Requested, true); }
void Host::disconnect_all(double now) { now_ = now; std::vector<uint32_t> ids; for (auto& kv : conns_) ids.push_back(kv.first); for (uint32_t id : ids) drop(id, DisconnectReason::Requested, true); }

// ---- receiving ----

void Host::handle(const Datagram& d) {
  Reader r(d.data.data(), d.data.size());
  if (r.u16() != kMagic) { ++rejected_; return; }
  const uint8_t type = r.u8();
  if (r.bad) { ++rejected_; return; }

  switch (type) {
    case kRequest: {
      if (!listening_) return;
      const uint32_t proto = r.u32();
      const uint64_t cs = r.u64();
      if (r.bad || d.data.size() < kRequestSize) { ++rejected_; return; }
      if (proto != cfg_.protocol) {
        std::vector<uint8_t> p = simple_packet(kDenied);
        Writer w{p};
        w.u64(cs); w.u8(uint8_t(DisconnectReason::BadProtocol));
        send_raw(d.from, p);
        return;
      }
      if (auto it = by_addr_.find(d.from); it != by_addr_.end()) {
        Conn& c = *conns_[it->second];
        if (!c.outgoing && c.client_salt == cs) {   // the client missed our accept: say it again
          std::vector<uint8_t> p = simple_packet(kAccept);
          Writer w{p};
          w.u64(c.token);
          send_raw(d.from, p);
        }
        return;
      }
      if (client_count() >= cfg_.max_clients) {
        std::vector<uint8_t> p = simple_packet(kDenied);
        Writer w{p};
        w.u64(cs); w.u8(uint8_t(DisconnectReason::Full));
        send_raw(d.from, p);
        return;
      }
      if (pending_.size() >= cfg_.max_pending && !pending_.count(d.from)) {
        for (auto it = pending_.begin(); it != pending_.end();) it = now_ - it->second.created > kPendingLifetime ? pending_.erase(it) : std::next(it);
        if (pending_.size() >= cfg_.max_pending) return;
      }
      Pending& p = pending_[d.from];
      if (p.client_salt != cs) { p.client_salt = cs; p.server_salt = random64() | 1; p.created = now_; }
      std::vector<uint8_t> ch = simple_packet(kChallenge);
      Writer w{ch};
      w.u64(cs); w.u64(p.server_salt);
      send_raw(d.from, ch);
      return;
    }
    case kChallenge: {
      const uint64_t cs = r.u64(), ss = r.u64();
      auto it = by_addr_.find(d.from);
      if (r.bad || it == by_addr_.end()) { ++rejected_; return; }
      Conn& c = *conns_[it->second];
      if (!c.outgoing || c.client_salt != cs || c.state == Conn::State::Connected) return;
      c.server_salt = ss;
      c.token = cs ^ ss;
      c.state = Conn::State::Challenged;
      c.last_request = now_;
      c.last_recv = now_;
      std::vector<uint8_t> p = simple_packet(kResponse);
      Writer w{p};
      w.u64(c.token);
      send_raw(d.from, p);
      return;
    }
    case kResponse: {
      const uint64_t token = r.u64();
      if (r.bad || !listening_) { ++rejected_; return; }
      if (auto it = by_addr_.find(d.from); it != by_addr_.end()) {   // duplicate response: repeat the accept
        Conn& c = *conns_[it->second];
        if (!c.outgoing && c.token == token) {
          std::vector<uint8_t> p = simple_packet(kAccept);
          Writer w{p};
          w.u64(c.token);
          send_raw(d.from, p);
        }
        return;
      }
      auto pit = pending_.find(d.from);
      if (pit == pending_.end() || (pit->second.client_salt ^ pit->second.server_salt) != token) { ++rejected_; return; }
      if (client_count() >= cfg_.max_clients) return;
      auto c = std::make_unique<Conn>();
      c->id = next_id_++;
      c->addr = d.from;
      c->outgoing = false;
      c->state = Conn::State::Connected;
      c->client_salt = pit->second.client_salt;
      c->server_salt = pit->second.server_salt;
      c->token = token;
      c->created = c->last_recv = now_;
      c->last_send = now_;
      pending_.erase(pit);
      const uint32_t id = c->id;
      by_addr_[d.from] = id;
      conns_[id] = std::move(c);
      std::vector<uint8_t> p = simple_packet(kAccept);
      Writer w{p};
      w.u64(token);
      send_raw(d.from, p);
      Event e;
      e.type = Event::Type::Connected;
      e.conn = id;
      events_.push_back(std::move(e));
      return;
    }
    case kAccept: {
      const uint64_t token = r.u64();
      auto it = by_addr_.find(d.from);
      if (r.bad || it == by_addr_.end()) { ++rejected_; return; }
      Conn& c = *conns_[it->second];
      if (!c.outgoing || c.state != Conn::State::Challenged || c.token != token) return;
      c.state = Conn::State::Connected;
      c.last_recv = now_;
      Event e;
      e.type = Event::Type::Connected;
      e.conn = c.id;
      events_.push_back(std::move(e));
      return;
    }
    case kDenied: {
      const uint64_t cs = r.u64();
      const uint8_t why = r.u8();
      auto it = by_addr_.find(d.from);
      if (r.bad || it == by_addr_.end()) { ++rejected_; return; }
      Conn& c = *conns_[it->second];
      if (!c.outgoing || c.state == Conn::State::Connected || c.client_salt != cs) return;
      drop(c.id, why == uint8_t(DisconnectReason::Full) ? DisconnectReason::Full : why == uint8_t(DisconnectReason::BadProtocol) ? DisconnectReason::BadProtocol : DisconnectReason::Rejected, false);
      return;
    }
    case kDisconnect: {
      const uint64_t token = r.u64();
      auto it = by_addr_.find(d.from);
      if (r.bad || it == by_addr_.end()) { ++rejected_; return; }
      if (conns_[it->second]->token != token) { ++rejected_; return; }
      drop(it->second, DisconnectReason::Remote, false);
      return;
    }
    case kPayload: {
      auto it = by_addr_.find(d.from);
      if (it == by_addr_.end()) { ++rejected_; return; }
      Conn& c = *conns_[it->second];
      if (c.state == Conn::State::Challenged && c.outgoing) {   // the accept was lost but data arrived: the server clearly accepted us
        Reader pr(d.data.data(), d.data.size());
        pr.u16(); pr.u8();
        if (pr.u64() == c.token) {
          c.state = Conn::State::Connected;
          Event e;
          e.type = Event::Type::Connected;
          e.conn = c.id;
          events_.push_back(std::move(e));
        }
      }
      if (c.state != Conn::State::Connected) return;
      handle_payload(c, d.data.data(), d.data.size());
      return;
    }
    default: ++rejected_; return;
  }
}

void Host::handle_payload(Conn& c, const uint8_t* p, size_t n) {
  Reader r(p, n);
  r.u16(); r.u8();
  const uint64_t token = r.u64();
  const uint16_t seq = r.u16(), ack = r.u16();
  const uint32_t bits = r.u32();
  if (r.bad || token != c.token) { ++rejected_; return; }

  // packet sequence bookkeeping: duplicates and very old packets are dropped here, so no message is ever delivered twice by the network
  if (!c.got_any) { c.got_any = true; c.remote_seq = seq; c.recv_bits = 0; }
  else if (seq_greater(seq, c.remote_seq)) {
    const uint16_t shift = uint16_t(seq - c.remote_seq);
    c.recv_bits = (shift < 32 ? c.recv_bits << shift : 0u) | (shift <= 32 ? 1u << (shift - 1) : 0u);
    c.remote_seq = seq;
  } else {
    const uint16_t d = uint16_t(c.remote_seq - seq);
    if (d == 0 || d > 32) return;
    if (c.recv_bits & (1u << (d - 1))) return;
    c.recv_bits |= 1u << (d - 1);
  }
  c.last_recv = now_;
  c.st.packets_received++;
  c.st.bytes_received += n;

  // acks
  auto ack_one = [&](uint16_t s, bool newest) {
    Conn::SentPacket& sp = c.sent[s % kSentRing];
    if (!sp.used || sp.seq != s || sp.acked) return;
    sp.acked = true;
    for (uint32_t f : sp.frames) c.pending.erase(f);
    sp.frames.clear();
    for (uint32_t t : sp.tracked) { Event e; e.type = Event::Type::Acked; e.conn = c.id; e.tag = t; events_.push_back(std::move(e)); }
    sp.tracked.clear();
    c.st.loss *= 0.99;
    if (newest) {
      const double sample = std::max(0.0, now_ - sp.time);
      if (c.st.rtt <= 0) { c.st.rtt = sample; c.st.rtt_var = sample * 0.5; }
      else { c.st.rtt_var = 0.75 * c.st.rtt_var + 0.25 * std::fabs(sample - c.st.rtt); c.st.rtt = 0.875 * c.st.rtt + 0.125 * sample; }
    }
  };
  ack_one(ack, true);
  for (int i = 0; i < 32; ++i) if (bits & (1u << i)) ack_one(uint16_t(ack - 1 - i), false);
  // packets that fell out of the ack window unacknowledged are lost (their reliable frames are resent by timer)
  while (c.loss_cursor != ack && seq_greater(uint16_t(ack - 32), c.loss_cursor)) {
    Conn::SentPacket& sp = c.sent[c.loss_cursor % kSentRing];
    if (sp.used && sp.seq == c.loss_cursor && !sp.acked) {
      c.st.packets_lost++; c.st.loss = c.st.loss * 0.99 + 0.01; sp.used = false;
      for (uint32_t t : sp.tracked) { Event e; e.type = Event::Type::Lost; e.conn = c.id; e.tag = t; events_.push_back(std::move(e)); }
      sp.tracked.clear();
    }
    ++c.loss_cursor;
  }

  // messages
  bool any = false;
  while (r.left() > 0) {
    const uint8_t kind = r.u8();
    if (kind == 0) {
      const uint16_t len = r.u16();
      const uint8_t* d = r.take(len);
      if (r.bad) break;
      any = true;
      Event e; e.type = Event::Type::Message; e.conn = c.id; e.channel = Channel::Unreliable; e.data.assign(d, d + len);
      events_.push_back(std::move(e));
    } else if (kind == 1) {
      const uint16_t sq = r.u16(), len = r.u16();
      const uint8_t* d = r.take(len);
      if (r.bad) break;
      any = true;
      if (!c.has_seq_in || seq_greater(sq, c.seq_in)) {
        c.has_seq_in = true; c.seq_in = sq;
        Event e; e.type = Event::Type::Message; e.conn = c.id; e.channel = Channel::Sequenced; e.data.assign(d, d + len);
        events_.push_back(std::move(e));
      }
    } else if (kind == 2) {
      Conn::Frame f;
      f.id = r.u32(); f.idx = r.u16(); f.count = r.u16();
      const uint16_t len = r.u16();
      const uint8_t* d = r.take(len);
      if (r.bad || f.count == 0 || f.idx >= f.count || len > cfg_.mtu) { r.bad = true; break; }
      any = true;
      if (f.id < c.next_deliver || f.id >= c.next_deliver + kRecvWindow || c.ooo.count(f.id)) continue;
      f.data.assign(d, d + len);
      c.ooo[f.id] = std::move(f);
      while (true) {
        auto it = c.ooo.find(c.next_deliver);
        if (it == c.ooo.end()) break;
        Conn::Frame fr = std::move(it->second);
        c.ooo.erase(it);
        ++c.next_deliver;
        if (fr.idx == 0) { c.assembling.clear(); c.assembling_next = 0; c.assembling_active = true; }
        if (!c.assembling_active || fr.idx != c.assembling_next) { c.assembling_active = false; c.assembling.clear(); continue; }
        c.assembling.insert(c.assembling.end(), fr.data.begin(), fr.data.end());
        ++c.assembling_next;
        if (c.assembling.size() > cfg_.max_message) { c.assembling_active = false; c.assembling.clear(); continue; }
        if (fr.idx + 1 == fr.count) {
          c.assembling_active = false;
          Event e; e.type = Event::Type::Message; e.conn = c.id; e.channel = Channel::Reliable; e.data = std::move(c.assembling);
          c.assembling.clear();
          events_.push_back(std::move(e));
        }
      }
    } else { r.bad = true; break; }
  }
  if (r.bad) ++rejected_;
  if (any) c.need_ack = true;
}

// ---- sending ----

bool Host::build_packet(Conn& c, std::vector<uint8_t>* out, bool force) {
  out->clear();
  Writer w{*out};
  w.u16(kMagic); w.u8(kPayload); w.u64(c.token);
  w.u16(c.local_seq); w.u16(c.remote_seq); w.u32(c.recv_bits);
  size_t budget = cfg_.mtu - kHeader;
  std::vector<uint32_t> frames, tracked;
  bool body = false;
  while (!c.out.empty()) {
    Conn::OutMsg& m = c.out.front();
    if (now_ - m.queued > kUnreliableLifetime) {
      if (m.tag) { Event e; e.type = Event::Type::Lost; e.conn = c.id; e.tag = m.tag; events_.push_back(std::move(e)); }
      c.out.pop_front(); continue;
    }
    const size_t need = m.data.size() + (m.ch == Channel::Sequenced ? kSequencedOverhead : kUnreliableOverhead);
    if (need > budget) break;
    if (m.ch == Channel::Sequenced) { w.u8(1); w.u16(m.seq); } else w.u8(0);
    w.u16(uint16_t(m.data.size()));
    w.bytes(m.data.data(), m.data.size());
    budget -= need;
    body = true;
    if (m.tag) tracked.push_back(m.tag);
    c.out.pop_front();
  }
  for (auto& kv : c.pending) {
    Conn::Frame& f = kv.second;
    if (f.last_sent >= 0 && now_ - f.last_sent < c.rto(f.tries)) continue;
    const size_t need = f.data.size() + kReliableOverhead;
    if (need > budget) break;
    w.u8(2); w.u32(f.id); w.u16(f.idx); w.u16(f.count); w.u16(uint16_t(f.data.size()));
    w.bytes(f.data.data(), f.data.size());
    budget -= need;
    f.last_sent = now_;
    ++f.tries;
    frames.push_back(f.id);
    body = true;
  }
  if (!body && !force) return false;
  Conn::SentPacket& sp = c.sent[c.local_seq % kSentRing];
  sp.used = true; sp.acked = false; sp.seq = c.local_seq; sp.time = now_; sp.frames = std::move(frames); sp.tracked = std::move(tracked);
  ++c.local_seq;
  return body;
}

void Host::flush(Conn& c) {
  std::vector<uint8_t> pkt;
  for (int guard = 0; guard < 64; ++guard) {
    const bool force = c.need_ack || now_ - c.last_send >= cfg_.keepalive || c.last_send < 0;
    if (cfg_.max_bandwidth > 0) {
      c.bucket = std::min(c.bucket + (now_ - c.bucket_time) * cfg_.max_bandwidth, cfg_.max_bandwidth * 0.1 + cfg_.mtu);
      c.bucket_time = now_;
      if (c.bucket < 0) return;
    }
    const bool body = build_packet(c, &pkt, force);
    if (!body && !force) return;
    send_raw(c.addr, pkt);
    c.last_send = now_;
    c.need_ack = false;
    c.bucket -= double(pkt.size());
    c.st.packets_sent++;
    c.st.bytes_sent += pkt.size();
    if (!body) return;   // an ack / keepalive goes out once
  }
}

void Host::update(double now) {
  now_ = std::max(now_, now);
  Datagram d;
  for (int n = 0; n < 4096 && link_->receive(&d); ++n) handle(d);
  for (auto it = pending_.begin(); it != pending_.end();) it = now_ - it->second.created > kPendingLifetime ? pending_.erase(it) : std::next(it);

  std::vector<uint32_t> ids;
  for (auto& kv : conns_) ids.push_back(kv.first);
  for (uint32_t id : ids) {
    auto it = conns_.find(id);
    if (it == conns_.end()) continue;
    Conn& c = *it->second;
    if (c.state != Conn::State::Connected) {
      if (now_ - c.created > cfg_.connect_timeout) { drop(id, DisconnectReason::TimedOut, false); continue; }
      if (now_ - c.last_request >= cfg_.connect_retry) {
        c.last_request = now_;
        if (c.state == Conn::State::Connecting) {
          std::vector<uint8_t> req = simple_packet(kRequest);
          Writer w{req};
          w.u32(cfg_.protocol); w.u64(c.client_salt);
          req.resize(kRequestSize, 0);
          send_raw(c.addr, req);
        } else {
          std::vector<uint8_t> p = simple_packet(kResponse);
          Writer w{p};
          w.u64(c.token);
          send_raw(c.addr, p);
        }
      }
      continue;
    }
    if (now_ - c.last_recv > cfg_.timeout) { drop(id, DisconnectReason::TimedOut, false); continue; }
    flush(c);
  }
}

}  // namespace ignis::net
