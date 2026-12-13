// Transport security: encrypted and authenticated datagrams, pinned server identity, password, tampering, replay, forged disconnects, garbage.
#include <cstdio>
#include <cstring>
#include <functional>

#include "check.h"
#include "net/host.h"

using namespace ignis::net;

// A link that sees everything a host sends and can alter it on the way (an attacker on the path).
class Tap : public Link {
 public:
  explicit Tap(Link* inner) : inner_(inner) {}
  std::vector<std::vector<uint8_t>> sent;
  std::function<void(std::vector<uint8_t>&)> mangle;   // may change a datagram before it leaves
  bool drop_next = false;
  bool send(const Address& to, const uint8_t* data, size_t size) override {
    sent.emplace_back(data, data + size);
    std::vector<uint8_t> v(data, data + size);
    if (mangle) mangle(v);
    return inner_->send(to, v.data(), v.size());
  }
  bool receive(Datagram* out) override { return inner_->receive(out); }
  Address local() const override { return inner_->local(); }
  Link* inner_;
};

struct Pair {
  SimNetwork net;
  Tap* st = nullptr;
  Tap* ct = nullptr;
  std::unique_ptr<Tap> stap, ctap;
  std::unique_ptr<Host> server, client;
  uint32_t cconn = 0;
  double now = 0;
  Pair(const Config& sc, const Config& cc, uint32_t seed = 1) : net(seed) {
    stap = std::make_unique<Tap>(net.create(7000));
    ctap = std::make_unique<Tap>(net.create(7001));
    st = stap.get(); ct = ctap.get();
    server = std::make_unique<Host>(st, sc);
    Config cc2 = cc; cc2.seed = cc.seed + 1000; client = std::make_unique<Host>(ct, cc2);
    server->listen();
    Address a;
    Address::parse("10.0.0.1:7000", 0, &a);
    cconn = client->connect(a, 0);
  }
  void step(double dt = 1.0 / 60) { now += dt; net.advance(now); server->update(now); client->update(now); net.advance(now); }
  void run(double s) { for (double t = 0; t < s; t += 1.0 / 60) step(); }
};

static Config secure_cfg(const std::string& pw = "") {
  Config c;
  c.security.enabled = true;
  c.security.auth_secret = pw;
  c.timeout = 3;
  c.seed = 5;
  return c;
}

static bool contains(const std::vector<std::vector<uint8_t>>& packets, const std::string& needle) {
  for (auto& p : packets)
    for (size_t i = 0; i + needle.size() <= p.size(); ++i)
      if (std::memcmp(p.data() + i, needle.data(), needle.size()) == 0) return true;
  return false;
}

static std::vector<Event> drain(Host& h) { std::vector<Event> v; Event e; while (h.poll(&e)) v.push_back(e); return v; }

int main() {
  // ---- identity helpers ----
  {
    std::array<uint8_t, 32> sk, pk, back;
    make_identity(&sk, &pk);
    CHECK(sk != pk);
    CHECK(key_from_hex(key_to_hex(pk), &back) && back == pk);
    CHECK(!key_from_hex("zz", &back) && !key_from_hex(std::string(64, 'g'), &back));
  }

  // ---- a secure connection: data both ways, nothing readable on the wire ----
  {
    Config sc = secure_cfg("hunter2"), cc = secure_cfg("hunter2");
    make_identity(&sc.security.identity_secret, &cc.security.server_public);   // the client pins the server's public key
    Pair p(sc, cc);
    std::array<uint8_t, 32> derived;
    {  // the server derives the same public key from its secret
      Host probe(nullptr, sc);
      derived = probe.public_key();
    }
    CHECK(derived == cc.security.server_public);
    p.run(1);
    CHECK(p.client->connected(p.cconn) && p.server->client_count() == 1);
    const std::string secret = "the-quick-brown-fox-jumps-over-the-lazy-dog";
    p.client->send(p.cconn, Channel::Reliable, reinterpret_cast<const uint8_t*>(secret.data()), secret.size());
    std::vector<uint8_t> big(5000);
    for (size_t i = 0; i < big.size(); ++i) big[i] = uint8_t(i * 7);
    const uint32_t sconn = p.server->connections()[0];
    p.server->send(sconn, Channel::Reliable, big);
    const std::string quick = "unreliable-secret-payload";
    p.client->send(p.cconn, Channel::Unreliable, reinterpret_cast<const uint8_t*>(quick.data()), quick.size());
    p.run(1);
    bool got_secret = false, got_quick = false, got_big = false;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Message) { if (std::string(e.data.begin(), e.data.end()) == secret) got_secret = true; if (std::string(e.data.begin(), e.data.end()) == quick) got_quick = true; }
    for (auto& e : drain(*p.client)) if (e.type == Event::Type::Message && e.data == big) got_big = true;
    CHECK(got_secret && got_quick && got_big);
    CHECK(!contains(p.ct->sent, secret) && !contains(p.ct->sent, quick) && !contains(p.st->sent, std::string(reinterpret_cast<const char*>(big.data() + 100), 32)));
    CHECK(p.server->rejected_packets() == 0 && p.client->rejected_packets() == 0);
    // the connection survives a long quiet period (keepalives are encrypted too) and rtt is measured
    p.run(8);
    CHECK(p.client->connected(p.cconn));
    Stats st;
    CHECK(p.client->stats(p.cconn, &st) && st.rtt > 0.0);
  }

  // ---- unencrypted data is rejected by a secure host (and vice versa): mismatched settings do not connect ----
  {
    Pair p(secure_cfg(), Config{});
    p.run(2);
    CHECK(!p.client->connected(p.cconn) && p.server->client_count() == 0);
    bool bad = false;
    for (auto& e : drain(*p.client)) if (e.type == Event::Type::Disconnected && e.reason == DisconnectReason::BadProtocol) bad = true;
    CHECK(bad);
    Config plain;
    Pair q(plain, secure_cfg());
    q.run(2);
    CHECK(!q.client->connected(q.cconn) && q.server->client_count() == 0);
  }

  // ---- wrong password: refused after the address check, no connection slot used ----
  {
    Pair p(secure_cfg("right"), secure_cfg("wrong"));
    p.run(2);
    CHECK(!p.client->connected(p.cconn) && p.server->client_count() == 0 && p.server->connections().empty());
    bool rejected = false;
    for (auto& e : drain(*p.client)) if (e.type == Event::Type::Disconnected && e.reason == DisconnectReason::Rejected) rejected = true;
    CHECK(rejected);
  }

  // ---- wrong server key: the client refuses to talk to an impostor ----
  {
    Config sc = secure_cfg(), cc = secure_cfg();
    std::array<uint8_t, 32> other_sk, other_pk;
    make_identity(&other_sk, &other_pk);
    cc.security.server_public = other_pk;     // pinned to somebody else
    make_identity(&sc.security.identity_secret, &other_pk);
    Pair p(sc, cc);
    p.run(2);
    CHECK(!p.client->connected(p.cconn));
    bool rejected = false;
    for (auto& e : drain(*p.client)) if (e.type == Event::Type::Disconnected && e.reason == DisconnectReason::Rejected) rejected = true;
    CHECK(rejected);
    // without pinning the same pair connects (encrypted, but trusting whatever key shows up)
    Config cc2 = secure_cfg();
    Pair q(sc, cc2);
    q.run(1);
    CHECK(q.client->connected(q.cconn));
  }

  // ---- tampering: a flipped bit makes the datagram vanish, retransmission delivers the data anyway ----
  {
    Pair p(secure_cfg(), secure_cfg());
    p.run(1);
    CHECK(p.client->connected(p.cconn));
    int count = 0;
    p.ct->mangle = [&](std::vector<uint8_t>& v) { if (v.size() > 40 && (++count % 2) == 0) v[v.size() / 2] ^= 0x10; };
    const std::string msg = "must-arrive";
    for (int i = 0; i < 20; ++i) p.client->send(p.cconn, Channel::Reliable, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    p.run(4);
    int got = 0;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Message) ++got;
    CHECK(got == 20);                              // exactly once each, in spite of every second datagram being corrupted
    CHECK(p.server->rejected_packets() > 0);
    CHECK(p.client->connected(p.cconn) && p.server->client_count() == 1);
    p.ct->mangle = nullptr;
    // a header edit (the token, which is authenticated though readable) is caught too
    p.ct->mangle = [&](std::vector<uint8_t>& v) { if (v.size() > 12) v[5] ^= 1; };
    const uint64_t before = p.server->rejected_packets();
    p.run(1);
    CHECK(p.server->rejected_packets() > before);
    p.ct->mangle = nullptr;
    p.run(1);
  }

  // ---- replay: a recorded datagram sent again is not delivered twice ----
  {
    Pair p(secure_cfg(), secure_cfg());
    p.run(1);
    const std::string msg = "once";
    const size_t before_sent = p.ct->sent.size();
    p.client->send(p.cconn, Channel::Unreliable, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    p.run(0.2);
    int got = 0;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Message) ++got;
    CHECK(got == 1);
    std::vector<uint8_t> carrying;
    for (size_t i = before_sent; i < p.ct->sent.size(); ++i) if (p.ct->sent[i].size() > 11 + 8 + 16 + 6) carrying = p.ct->sent[i];   // the datagram that carried it
    CHECK(!carrying.empty());
    const uint64_t rej = p.server->rejected_packets();
    Address srv;
    Address::parse("10.0.0.1:7000", 0, &srv);
    for (int i = 0; i < 5; ++i) p.ct->send(srv, carrying.data(), carrying.size());
    p.run(0.3);
    got = 0;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Message) ++got;
    CHECK(got == 0 && p.server->rejected_packets() >= rej + 5);
  }

  // ---- a forged disconnect (the token is visible on the wire) does nothing; a real one works ----
  {
    Pair p(secure_cfg(), secure_cfg());
    p.run(1);
    uint64_t token = 0;
    for (auto& pk : p.ct->sent) if (pk.size() > 11 && pk[2] == 3) { for (int i = 0; i < 8; ++i) token |= uint64_t(pk[3 + i]) << (8 * i); }   // the handshake response carries it in the clear
    CHECK(token != 0);
    std::vector<uint8_t> forged = {0x49, 0x47, 6};
    for (int i = 0; i < 8; ++i) forged.push_back(uint8_t(token >> (8 * i)));
    Address srv;
    Address::parse("10.0.0.1:7000", 0, &srv);
    p.ct->send(srv, forged.data(), forged.size());
    forged.resize(forged.size() + 24, 0x55);   // with a made-up counter and tag
    p.ct->send(srv, forged.data(), forged.size());
    p.run(0.5);
    CHECK(p.server->client_count() == 1 && p.client->connected(p.cconn));
    p.client->disconnect(p.cconn, p.now);
    p.run(0.5);
    CHECK(p.server->client_count() == 0);
    bool remote = false;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Disconnected && e.reason == DisconnectReason::Remote) remote = true;
    CHECK(remote);
  }

  // ---- a hostile network: loss, duplication, reordering: still exactly-once, in order ----
  {
    Pair p(secure_cfg(), secure_cfg(), 9);
    p.net.conditions().loss = 0.15;
    p.net.conditions().duplicate = 0.1;
    p.net.conditions().reorder = 0.2;
    p.net.conditions().jitter = 0.03;
    p.run(2);
    CHECK(p.client->connected(p.cconn));
    for (uint32_t i = 0; i < 300; ++i) { uint8_t b[4] = {uint8_t(i), uint8_t(i >> 8), 0, 0}; while (!p.client->send(p.cconn, Channel::Reliable, b, 4)) p.step(); if (i % 5 == 0) p.step(); }
    p.run(8);
    uint32_t next = 0;
    bool ordered = true;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Message) { const uint32_t v = e.data[0] | (e.data[1] << 8); ordered &= v == next; ++next; }
    CHECK(ordered && next == 300);
  }

  // ---- garbage: random datagrams and mutilated copies of real ones never crash or connect ----
  {
    Pair p(secure_cfg(), secure_cfg(), 4);
    p.run(1);
    uint32_t seed = 77;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    Address srv;
    Address::parse("10.0.0.1:7000", 0, &srv);
    auto real = p.ct->sent;
    for (int i = 0; i < 4000; ++i) {
      std::vector<uint8_t> v;
      if (i % 2 == 0 && !real.empty()) { v = real[rnd() % real.size()]; if (!v.empty()) v[rnd() % v.size()] ^= uint8_t(1 + rnd() % 255); if (rnd() % 4 == 0 && v.size() > 1) v.resize(rnd() % v.size()); }
      else { v.resize(rnd() % 120); for (auto& b : v) b = uint8_t(rnd()); if (v.size() > 3 && i % 3 == 0) { v[0] = 0x49; v[1] = 0x47; v[2] = uint8_t(1 + rnd() % 12); } }
      p.ct->send(srv, v.data(), v.size());
      if (i % 50 == 0) p.step();
    }
    p.run(1);
    CHECK(p.server->client_count() == 1 && p.client->connected(p.cconn));
    const std::string ok = "still fine";
    p.client->send(p.cconn, Channel::Reliable, reinterpret_cast<const uint8_t*>(ok.data()), ok.size());
    p.run(0.5);
    bool got = false;
    for (auto& e : drain(*p.server)) if (e.type == Event::Type::Message && std::string(e.data.begin(), e.data.end()) == ok) got = true;
    CHECK(got);
  }
  std::puts("test_net_secure: ok");
  return 0;
}
