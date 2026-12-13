#include "net/host.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

extern "C" {
#include "monocypher.h"
}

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

void random_bytes(uint8_t* p, size_t n) {
  std::random_device rd;
  for (size_t i = 0; i < n;) {
    const uint32_t v = rd();
    for (int k = 0; k < 4 && i < n; ++k, ++i) p[i] = uint8_t(v >> (8 * k));
  }
}
bool all_zero(const uint8_t* p, size_t n) { uint8_t acc = 0; for (size_t i = 0; i < n; ++i) acc |= p[i]; return acc == 0; }
void put64le(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; ++i) v.push_back(uint8_t(x >> (8 * i))); }
// Transcript of one handshake: both salts and the three public keys involved.
std::vector<uint8_t> transcript(uint64_t cs, uint64_t ss, const uint8_t* client_eph, const uint8_t* server_eph, const uint8_t* static_pk) {
  std::vector<uint8_t> t;
  put64le(t, cs); put64le(t, ss);
  t.insert(t.end(), client_eph, client_eph + 32);
  if (server_eph) t.insert(t.end(), server_eph, server_eph + 32);
  if (static_pk) t.insert(t.end(), static_pk, static_pk + 32);
  return t;
}
constexpr size_t kSealHeader = 11;                 // magic, type, token stay in the clear (and are authenticated)
constexpr size_t kSecureOverhead = 8 + 16;         // nonce counter + tag
constexpr uint32_t kReplayWindow = 1024;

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

  // security
  uint8_t eph_sk[32] = {}, eph_pk[32] = {}, auth_mac[16] = {}, peer_eph[32] = {};
  uint8_t tx_key[32] = {}, rx_key[32] = {};
  bool keyed = false;
  uint64_t tx_ctr = 0, rx_max = 0;
  bool rx_any = false;
  uint64_t rx_win[kReplayWindow / 64] = {};
  std::vector<uint8_t> accept_pkt;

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
  overhead_ = kHeader;
  if (cfg_.security.enabled) {
    overhead_ += kSecureOverhead;
    id_sk_ = cfg_.security.identity_secret;
    if (all_zero(id_sk_.data(), 32)) random_bytes(id_sk_.data(), 32);
    crypto_x25519_public_key(id_pk_.data(), id_sk_.data());
    std::vector<uint8_t> k{'i', 'g', 'n', 'i', 's', '-', 'a', 'u', 't', 'h'};
    k.insert(k.end(), cfg_.security.auth_secret.begin(), cfg_.security.auth_secret.end());
    crypto_blake2b(auth_key_.data(), 32, k.data(), k.size());
  }
}

void make_identity(std::array<uint8_t, 32>* secret, std::array<uint8_t, 32>* pub) {
  random_bytes(secret->data(), 32);
  crypto_x25519_public_key(pub->data(), secret->data());
}
std::string key_to_hex(const std::array<uint8_t, 32>& key) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (uint8_t b : key) { s.push_back(d[b >> 4]); s.push_back(d[b & 15]); }
  return s;
}
bool key_from_hex(const std::string& hex, std::array<uint8_t, 32>* key) {
  if (hex.size() != 64) return false;
  auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  for (size_t i = 0; i < 32; ++i) {
    const int a = nib(hex[2 * i]), b = nib(hex[2 * i + 1]);
    if (a < 0 || b < 0) return false;
    (*key)[i] = uint8_t(a * 16 + b);
  }
  return true;
}

// Authenticated encryption of a payload packet: the first 11 bytes (magic, type, token) stay readable but are authenticated, then an 8-byte counter, the encrypted rest, a 16-byte tag.
void Host::seal(Conn& c, std::vector<uint8_t>* pkt) {
  const size_t body = pkt->size() - kSealHeader;
  std::vector<uint8_t> out(pkt->begin(), pkt->begin() + kSealHeader);
  const uint64_t ctr = ++c.tx_ctr;
  put64le(out, ctr);
  uint8_t nonce[24] = {};
  for (int i = 0; i < 8; ++i) nonce[i] = uint8_t(ctr >> (8 * i));
  out.resize(kSealHeader + 8 + body + 16);
  crypto_aead_lock(out.data() + kSealHeader + 8, out.data() + kSealHeader + 8 + body, c.tx_key, nonce, out.data(), kSealHeader + 8, pkt->data() + kSealHeader, body);
  *pkt = std::move(out);
}

// Returns the packet with its body decrypted (the layout the unencrypted path uses), or false if it is forged, damaged or a replay.
bool Host::open(Conn& c, const std::vector<uint8_t>& d, std::vector<uint8_t>* plain) {
  if (!c.keyed || d.size() < kSealHeader + kSecureOverhead) return false;
  uint64_t ctr = 0;
  for (int i = 0; i < 8; ++i) ctr |= uint64_t(d[kSealHeader + i]) << (8 * i);
  if (ctr == 0) return false;
  if (c.rx_any) {   // replay window (read-only until the packet proves genuine)
    if (ctr <= c.rx_max) {
      const uint64_t back = c.rx_max - ctr;
      if (back >= kReplayWindow) return false;
      if (c.rx_win[back / 64] & (1ull << (back % 64))) return false;
    }
  }
  const size_t body = d.size() - kSealHeader - kSecureOverhead;
  uint8_t nonce[24] = {};
  for (int i = 0; i < 8; ++i) nonce[i] = uint8_t(ctr >> (8 * i));
  plain->assign(d.begin(), d.begin() + kSealHeader);
  plain->resize(kSealHeader + body);
  if (crypto_aead_unlock(plain->data() + kSealHeader, d.data() + kSealHeader + 8 + body, c.rx_key, nonce, d.data(), kSealHeader + 8, d.data() + kSealHeader + 8, body) != 0) return false;
  if (!c.rx_any || ctr > c.rx_max) {
    const uint64_t shift = c.rx_any ? ctr - c.rx_max : 0;
    if (shift >= kReplayWindow) std::memset(c.rx_win, 0, sizeof c.rx_win);
    else if (shift) {
      for (uint64_t k = kReplayWindow; k-- > 0;) {   // move every bit `shift` positions further back
        const bool set = k >= shift && (c.rx_win[(k - shift) / 64] & (1ull << ((k - shift) % 64)));
        if (set) c.rx_win[k / 64] |= 1ull << (k % 64); else c.rx_win[k / 64] &= ~(1ull << (k % 64));
      }
    }
    c.rx_win[0] |= 1ull;   // `back` 0 is the newest
    c.rx_max = ctr;
    c.rx_any = true;
  } else {
    const uint64_t back = c.rx_max - ctr;
    c.rx_win[back / 64] |= 1ull << (back % 64);
  }
  return true;
}

// Session keys from the two Diffie-Hellman results. The server's static key signs the transcript (server_mac), so a client that pins the key knows who it talks to.
bool Host::derive_keys(Conn& c, bool is_server, const uint8_t* server_eph, const uint8_t* static_pk, const uint8_t* client_eph, uint8_t mac_out[16]) {
  uint8_t dh1[32], dh2[32];
  if (is_server) {
    crypto_x25519(dh1, c.eph_sk, client_eph);
    crypto_x25519(dh2, id_sk_.data(), client_eph);
  } else {
    crypto_x25519(dh1, c.eph_sk, server_eph);
    crypto_x25519(dh2, c.eph_sk, static_pk);
  }
  if (all_zero(dh1, 32) || all_zero(dh2, 32)) return false;   // a low-order public key
  std::vector<uint8_t> t = transcript(c.client_salt, c.server_salt, client_eph, server_eph, static_pk);
  std::vector<uint8_t> kmsg(dh2, dh2 + 32);
  kmsg.insert(kmsg.end(), t.begin(), t.end());
  static const char label[] = "ignis-net-keys";
  kmsg.insert(kmsg.end(), label, label + sizeof label - 1);
  uint8_t keys[64];
  crypto_blake2b_keyed(keys, 64, dh1, 32, kmsg.data(), kmsg.size());
  if (is_server) { std::memcpy(c.rx_key, keys, 32); std::memcpy(c.tx_key, keys + 32, 32); }
  else { std::memcpy(c.tx_key, keys, 32); std::memcpy(c.rx_key, keys + 32, 32); }
  std::vector<uint8_t> amsg;
  static const char alabel[] = "ignis-server-auth";
  amsg.insert(amsg.end(), alabel, alabel + sizeof alabel - 1);
  amsg.insert(amsg.end(), t.begin(), t.end());
  crypto_blake2b_keyed(mac_out, 16, dh2, 32, amsg.data(), amsg.size());
  crypto_wipe(dh1, 32); crypto_wipe(dh2, 32); crypto_wipe(keys, 64);
  c.keyed = true;
  return true;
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
  if (cfg_.security.enabled) {
    random_bytes(c->eph_sk, 32);
    crypto_x25519_public_key(c->eph_pk, c->eph_sk);
  }
  std::vector<uint8_t> req = simple_packet(kRequest);
  Writer w{req};
  w.u32(cfg_.protocol); w.u64(c->client_salt);
  w.u8(cfg_.security.enabled ? 1 : 0); w.bytes(c->eph_pk, 32);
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
    const size_t chunk = cfg_.mtu - overhead_ - kReliableOverhead;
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
  if (size + overhead > cfg_.mtu - overhead_) return false;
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
    if (cfg_.security.enabled) {
      if (c.keyed) for (int i = 0; i < 3; ++i) { std::vector<uint8_t> q = p; seal(c, &q); send_raw(c.addr, q); }
    } else {
      for (int i = 0; i < 3; ++i) send_raw(c.addr, p);
    }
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
      const uint8_t sec_flag = r.u8();
      const uint8_t* ceph = r.take(32);
      if (r.bad || d.data.size() < kRequestSize) { ++rejected_; return; }
      if (proto != cfg_.protocol || (sec_flag != 0) != cfg_.security.enabled) {
        std::vector<uint8_t> p = simple_packet(kDenied);
        Writer w{p};
        w.u64(cs); w.u8(uint8_t(DisconnectReason::BadProtocol));
        send_raw(d.from, p);
        return;
      }
      if (auto it = by_addr_.find(d.from); it != by_addr_.end()) {
        Conn& c = *conns_[it->second];
        if (!c.outgoing && c.client_salt == cs) {   // the client missed our accept: say it again
          if (!c.accept_pkt.empty()) send_raw(d.from, c.accept_pkt);
          else {
            std::vector<uint8_t> p = simple_packet(kAccept);
            Writer w{p};
            w.u64(c.token);
            send_raw(d.from, p);
          }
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
      if (p.client_salt != cs) { p.client_salt = cs; p.server_salt = random64() | 1; p.created = now_; std::memcpy(p.eph.data(), ceph, 32); }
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
      if (cfg_.security.enabled) {   // prove we know the password without sending it
        const std::vector<uint8_t> t = transcript(cs, ss, c.eph_pk, nullptr, nullptr);
        crypto_blake2b_keyed(c.auth_mac, 16, auth_key_.data(), 32, t.data(), t.size());
      }
      std::vector<uint8_t> p = simple_packet(kResponse);
      Writer w{p};
      w.u64(c.token);
      if (cfg_.security.enabled) w.bytes(c.auth_mac, 16);
      send_raw(d.from, p);
      return;
    }
    case kResponse: {
      const uint64_t token = r.u64();
      const uint8_t* amac = cfg_.security.enabled ? r.take(16) : nullptr;
      if (r.bad || !listening_) { ++rejected_; return; }
      if (auto it = by_addr_.find(d.from); it != by_addr_.end()) {   // duplicate response: repeat the accept
        Conn& c = *conns_[it->second];
        if (!c.outgoing && c.token == token) {
          if (!c.accept_pkt.empty()) send_raw(d.from, c.accept_pkt);
          else {
            std::vector<uint8_t> p = simple_packet(kAccept);
            Writer w{p};
            w.u64(c.token);
            send_raw(d.from, p);
          }
        }
        return;
      }
      auto pit = pending_.find(d.from);
      if (pit == pending_.end() || (pit->second.client_salt ^ pit->second.server_salt) != token) { ++rejected_; return; }
      if (client_count() >= cfg_.max_clients) return;
      if (cfg_.security.enabled) {   // the address is proven; now the password
        const std::vector<uint8_t> t = transcript(pit->second.client_salt, pit->second.server_salt, pit->second.eph.data(), nullptr, nullptr);
        uint8_t want[16];
        crypto_blake2b_keyed(want, 16, auth_key_.data(), 32, t.data(), t.size());
        if (crypto_verify16(want, amac) != 0) {
          std::vector<uint8_t> p = simple_packet(kDenied);
          Writer w{p};
          w.u64(pit->second.client_salt); w.u8(uint8_t(DisconnectReason::Rejected));
          send_raw(d.from, p);
          pending_.erase(pit);
          return;
        }
      }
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
      const uint32_t id = c->id;
      Conn* cp = c.get();
      std::vector<uint8_t> p = simple_packet(kAccept);
      Writer w{p};
      w.u64(token);
      if (cfg_.security.enabled) {
        std::memcpy(cp->peer_eph, pit->second.eph.data(), 32);
        random_bytes(cp->eph_sk, 32);
        crypto_x25519_public_key(cp->eph_pk, cp->eph_sk);
        uint8_t mac[16];
        if (!derive_keys(*cp, true, cp->eph_pk, id_pk_.data(), cp->peer_eph, mac)) { pending_.erase(pit); return; }
        w.bytes(cp->eph_pk, 32); w.bytes(id_pk_.data(), 32); w.bytes(mac, 16);
        cp->accept_pkt = p;
      }
      pending_.erase(pit);
      by_addr_[d.from] = id;
      conns_[id] = std::move(c);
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
      if (cfg_.security.enabled) {
        const uint8_t* seph = r.take(32);
        const uint8_t* spk = r.take(32);
        const uint8_t* smac = r.take(16);
        if (r.bad) { ++rejected_; return; }
        const std::array<uint8_t, 32>& pin = cfg_.security.server_public;
        if (!all_zero(pin.data(), 32) && std::memcmp(pin.data(), spk, 32) != 0) { drop(c.id, DisconnectReason::Rejected, false); return; }   // not the server we trust
        uint8_t mac[16];
        if (!derive_keys(c, false, seph, spk, c.eph_pk, mac) || crypto_verify16(mac, smac) != 0) { c.keyed = false; drop(c.id, DisconnectReason::Rejected, false); return; }
      }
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
      if (cfg_.security.enabled) {   // only the peer that holds the session key can end the connection
        std::vector<uint8_t> plain;
        if (!open(*conns_[it->second], d.data, &plain)) { ++rejected_; return; }
      }
      drop(it->second, DisconnectReason::Remote, false);
      return;
    }
    case kPayload: {
      auto it = by_addr_.find(d.from);
      if (it == by_addr_.end()) { ++rejected_; return; }
      Conn& c = *conns_[it->second];
      if (cfg_.security.enabled) {
        if (c.state != Conn::State::Connected) return;
        std::vector<uint8_t> plain;
        if (!open(c, d.data, &plain)) { ++rejected_; return; }
        handle_payload(c, plain.data(), plain.size());
        return;
      }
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
  size_t budget = cfg_.mtu - overhead_;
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
    if (cfg_.security.enabled) seal(c, &pkt);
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
          w.u8(cfg_.security.enabled ? 1 : 0); w.bytes(c.eph_pk, 32);
          req.resize(kRequestSize, 0);
          send_raw(c.addr, req);
        } else {
          std::vector<uint8_t> p = simple_packet(kResponse);
          Writer w{p};
          w.u64(c.token);
          if (cfg_.security.enabled) w.bytes(c.auth_mac, 16);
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
