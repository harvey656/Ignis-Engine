#include "net/nat.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <random>

namespace ignis::net {

namespace {
constexpr uint16_t kMagic = 0x544E;   // "NT" (the transport's own magic is different, so the two never mix)
enum : uint8_t { kRegister = 1, kRegistered = 2, kConnect = 3, kNoPeer = 4, kPeerInfo = 5, kPunch = 6, kRelay = 7, kRelayed = 8 };
constexpr size_t kMinRequest = 32;        // requests to the server are padded to this, so no reply is larger than its request
constexpr size_t kMaxRelayPayload = 1472;

struct W {
  std::vector<uint8_t>& v;
  void u8(uint8_t x) { v.push_back(x); }
  void u16(uint16_t x) { u8(uint8_t(x)); u8(uint8_t(x >> 8)); }
  void u32(uint32_t x) { u16(uint16_t(x)); u16(uint16_t(x >> 16)); }
  void u64(uint64_t x) { u32(uint32_t(x)); u32(uint32_t(x >> 32)); }
};
struct R {
  const uint8_t* p; size_t n; size_t i = 0; bool bad = false;
  uint8_t u8() { if (i + 1 > n) { bad = true; return 0; } return p[i++]; }
  uint16_t u16() { const uint16_t a = u8(); return uint16_t(a | (u8() << 8)); }
  uint32_t u32() { const uint32_t a = u16(); return a | (uint32_t(u16()) << 16); }
  uint64_t u64() { const uint64_t a = u32(); return a | (uint64_t(u32()) << 32); }
};
std::vector<uint8_t> packet(uint8_t type) { std::vector<uint8_t> v; W w{v}; w.u16(kMagic); w.u8(type); return v; }
uint64_t splitmix(uint64_t& s) {
  uint64_t z = (s += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}
uint64_t entropy() {
  std::random_device rd;
  return (uint64_t(rd()) << 32) ^ rd() ^ uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
}
}  // namespace

bool parse_peer(const std::string& text, Address* out) {
  if (text.empty()) return false;
  if (text.find_first_not_of("0123456789") == std::string::npos) {
    const unsigned long id = std::strtoul(text.c_str(), nullptr, 10);
    if (id == 0 || id > 0xFFFFFFul) return false;
    *out = virtual_address(uint32_t(id));
    return true;
  }
  Address a;
  if (!Address::parse(text, 1, &a) || !is_virtual(a)) return false;
  *out = a;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------
// RelayServer

RelayServer::RelayServer(Link* link, const RelayConfig& cfg) : link_(link), cfg_(cfg) {
  rng_ = cfg.seed ? cfg.seed : entropy();
}

uint64_t RelayServer::next_random() { return splitmix(rng_); }

void RelayServer::update(double now) {
  now_ = now;
  Datagram d;
  while (link_->receive(&d)) handle(d);
  for (auto it = clients_.begin(); it != clients_.end();) {
    if (now - it->second.last > cfg_.peer_timeout) { by_id_.erase(it->second.id); it = clients_.erase(it); } else ++it;
  }
}

void RelayServer::handle(const Datagram& d) {
  R r{d.data.data(), d.data.size()};
  if (r.u16() != kMagic || r.bad) { ++dropped_; return; }
  const uint8_t type = r.u8();
  if (type == kRegister) {
    const uint64_t token = r.u64();
    if (r.bad || d.data.size() < kMinRequest || token == 0) { ++dropped_; return; }
    auto it = clients_.find(token);
    if (it == clients_.end()) {
      if (clients_.size() >= cfg_.max_clients) { ++dropped_; return; }
      uint32_t id;
      do { id = uint32_t(next_random() & 0xFFFFFFu); } while (id == 0 || by_id_.count(id));
      Client c;
      c.id = id; c.budget = cfg_.max_bytes_per_second; c.budget_t = now_;
      it = clients_.emplace(token, c).first;
      by_id_[id] = token;
    }
    it->second.addr = d.from;
    it->second.last = now_;
    std::vector<uint8_t> p = packet(kRegistered);
    W w{p};
    w.u32(it->second.id); w.u32(d.from.ip); w.u16(d.from.port);
    link_->send(d.from, p.data(), p.size());
    return;
  }
  const uint64_t token = r.u64();
  auto it = clients_.find(token);
  if (r.bad || it == clients_.end() || it->second.addr != d.from) { ++dropped_; return; }   // unknown, or not from where it registered
  Client& c = it->second;
  c.last = now_;
  if (type == kConnect) {
    const uint32_t target = r.u32();
    if (r.bad || d.data.size() < kMinRequest) { ++dropped_; return; }
    auto ti = by_id_.find(target);
    if (ti == by_id_.end() || target == c.id) {
      std::vector<uint8_t> p = packet(kNoPeer);
      W{p}.u32(target);
      link_->send(d.from, p.data(), p.size());
      return;
    }
    Client& t = clients_[ti->second];
    const uint64_t nonce = next_random() | 1;
    auto tell = [&](const Client& to, const Client& about) {
      std::vector<uint8_t> p = packet(kPeerInfo);
      W w{p};
      w.u32(about.id); w.u32(about.addr.ip); w.u16(about.addr.port); w.u64(nonce);
      link_->send(to.addr, p.data(), p.size());
    };
    tell(c, t);
    tell(t, c);
    ++introductions_;
    return;
  }
  if (type == kRelay) {
    const uint32_t to = r.u32();
    const size_t payload = d.data.size() - r.i;
    if (r.bad || payload == 0 || payload > kMaxRelayPayload) { ++dropped_; return; }
    c.budget = std::min<double>(cfg_.max_bytes_per_second, c.budget + (now_ - c.budget_t) * cfg_.max_bytes_per_second);
    c.budget_t = now_;
    auto ti = by_id_.find(to);
    if (ti == by_id_.end() || c.budget < double(payload)) { ++dropped_; return; }
    c.budget -= double(payload);
    std::vector<uint8_t> p = packet(kRelayed);
    W w{p};
    w.u32(c.id);
    p.insert(p.end(), d.data.begin() + long(r.i), d.data.end());
    link_->send(clients_[ti->second].addr, p.data(), p.size());
    ++relayed_;
    relayed_bytes_ += payload;
    return;
  }
  ++dropped_;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------
// NatLink

NatLink::NatLink(Link* inner, const NatConfig& cfg) : inner_(inner), cfg_(cfg) {
  uint64_t s = cfg.seed ? cfg.seed : entropy();
  token_ = splitmix(s) | 1;
}

NatLink::Path NatLink::path(const Address& peer) const {
  if (!is_virtual(peer)) return Path::None;
  auto it = peers_.find(virtual_id(peer));
  return it == peers_.end() ? Path::None : it->second.path;
}

void NatLink::send_register() {
  std::vector<uint8_t> p = packet(kRegister);
  W{p}.u64(token_);
  p.resize(kMinRequest, 0);
  inner_->send(cfg_.server, p.data(), p.size());
  last_register_ = now_;
}

void NatLink::ask(uint32_t id, Peer& p) {
  std::vector<uint8_t> v = packet(kConnect);
  W w{v};
  w.u64(token_); w.u32(id);
  v.resize(kMinRequest, 0);
  inner_->send(cfg_.server, v.data(), v.size());
  p.asked = true;
  p.started = now_;
}

void NatLink::punch(uint32_t, Peer& p, bool ack, const Address& to) {
  std::vector<uint8_t> v = packet(kPunch);
  W w{v};
  w.u32(id_); w.u64(p.nonce); w.u8(ack ? 1 : 0);
  inner_->send(to, v.data(), v.size());
}

void NatLink::update(double now) {
  now_ = now;
  pump();
  if (now - last_register_ >= (id_ ? cfg_.register_interval : 0.5)) send_register();
  for (auto& [id, p] : peers_) {
    if (p.path == Path::Punching) {
      if (now - p.started > cfg_.punch_timeout) { p.path = Path::Relayed; p.retry_at = now + cfg_.retry_interval; continue; }
      if (now - p.last_punch >= cfg_.punch_interval) { p.last_punch = now; punch(id, p, false, p.real); }
    } else if (p.path == Path::Direct) {
      if (p.last_tx > p.last_rx + cfg_.direct_timeout && now - p.last_tx < 1.0) {   // we talk, nobody answers: the NAT binding is gone
        p.path = Path::Relayed; p.retry_at = now + 1.0;
        by_real_.erase(p.real);
      }
    } else if (p.path == Path::Relayed && cfg_.allow_direct && now >= p.retry_at && now - p.last_tx < 2.0) {
      ask(id, p);
      p.retry_at = now + cfg_.retry_interval;
    }
  }
}

bool NatLink::send(const Address& to, const uint8_t* data, size_t size) {
  if (!is_virtual(to) || !id_ || size == 0 || size > kMaxRelayPayload) return false;
  const uint32_t id = virtual_id(to);
  Peer& p = peers_[id];
  p.last_tx = now_;
  if (p.path == Path::None) {
    p.path = Path::Relayed;
    p.retry_at = now_ + cfg_.retry_interval;
    if (cfg_.allow_direct) ask(id, p);
  }
  if (p.path == Path::Direct) { ++direct_out_; return inner_->send(p.real, data, size); }
  std::vector<uint8_t> v = packet(kRelay);
  W w{v};
  w.u64(token_); w.u32(id);
  v.insert(v.end(), data, data + size);
  ++relayed_out_;
  return inner_->send(cfg_.server, v.data(), v.size());
}

void NatLink::handle(const Datagram& d) {
  R r{d.data.data(), d.data.size()};
  if (r.u16() != kMagic || r.bad) return;
  const uint8_t type = r.u8();
  if (d.from == cfg_.server) {
    if (type == kRegistered) {
      const uint32_t id = r.u32(); const uint32_t ip = r.u32(); const uint16_t port = r.u16();
      if (!r.bad && id) { id_ = id; reflexive_ = Address{ip, port}; }
    } else if (type == kPeerInfo) {
      const uint32_t id = r.u32(); const uint32_t ip = r.u32(); const uint16_t port = r.u16(); const uint64_t nonce = r.u64();
      auto it = peers_.find(id);
      if (r.bad || !cfg_.allow_direct) return;
      Peer& p = it == peers_.end() ? peers_[id] : it->second;   // (the other side may have asked first)
      if (p.path == Path::Direct && p.nonce == nonce) return;
      p.nonce = nonce;
      p.real = Address{ip, port};
      p.path = Path::Punching;
      p.started = now_;
      p.last_punch = now_;
      p.retry_at = now_ + cfg_.retry_interval;
      by_real_[p.real] = id;
      punch(id, p, false, p.real);
    } else if (type == kRelayed) {
      const uint32_t from = r.u32();
      if (r.bad || r.i >= d.data.size()) return;
      inbox_.push_back(Datagram{virtual_address(from), std::vector<uint8_t>(d.data.begin() + long(r.i), d.data.end())});
    }
    return;
  }
  if (type != kPunch) return;
  const uint32_t from = r.u32(); const uint64_t nonce = r.u64(); const uint8_t ack = r.u8();
  auto it = peers_.find(from);
  if (r.bad || it == peers_.end() || it->second.nonce == 0 || it->second.nonce != nonce) return;   // only peers the server introduced to us
  Peer& p = it->second;
  p.last_rx = now_;
  if (!ack) {
    punch(from, p, true, d.from);   // their packets reach us: tell them so
    if (p.path != Path::Direct && d.from != p.real) {   // they come from another port than the server saw (a symmetric NAT): aim at that one
      by_real_.erase(p.real);
      p.real = d.from;
      by_real_[d.from] = from;
      punch(from, p, false, d.from);
    }
  }
  else {
    if (p.path != Path::Direct || p.real != d.from) { p.real = d.from; by_real_[d.from] = from; p.path = Path::Direct; }
  }
}

void NatLink::pump() {
  Datagram d;
  while (inner_->receive(&d)) {
    if (d.data.size() >= 2 && d.data[0] == (kMagic & 0xFF) && d.data[1] == (kMagic >> 8)) { handle(d); continue; }
    auto it = by_real_.find(d.from);
    if (it == by_real_.end()) continue;   // a stranger
    peers_[it->second].last_rx = now_;
    inbox_.push_back(Datagram{virtual_address(it->second), std::move(d.data)});
  }
}

bool NatLink::receive(Datagram* out) {
  pump();
  if (inbox_.empty()) return false;
  *out = std::move(inbox_.front());
  inbox_.erase(inbox_.begin());
  return true;
}

}  // namespace ignis::net
