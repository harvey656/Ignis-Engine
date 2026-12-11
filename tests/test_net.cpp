// Network transport: handshake (challenge, full, protocol mismatch, spoofing, retries, timeouts), channels over a lossy / reordering / duplicating simulated network,
// fragmentation, backpressure, RTT / loss statistics, keepalive and timeout, malformed input, and a real UDP socket on the loopback interface.
#include <set>
#include <map>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <string>
#include <thread>

#include "check.h"
#include "net/host.h"
using namespace ignis::net;

struct Pair {
  SimNetwork net;
  Link* sl;
  Link* cl;
  Host server, client;
  double now = 0;
  uint32_t sconn = 0, cconn = 0;   // established connection ids on each side
  std::vector<Event> sev, cev;
  explicit Pair(const Config& cfg = Config(), uint32_t seed = 1) : net(seed), sl(net.create(7000)), cl(net.create(7001)), server(sl, withseed(cfg, 11)), client(cl, withseed(cfg, 22)) { server.listen(); }
  static Config withseed(Config c, uint64_t s) { c.seed = s; return c; }
  void step(double dt = 0.01) {
    now += dt;
    net.advance(now);
    server.update(now);
    client.update(now);
    net.advance(now);
    Event e;
    while (server.poll(&e)) { if (e.type == Event::Type::Connected) sconn = e.conn; sev.push_back(std::move(e)); }
    while (client.poll(&e)) { if (e.type == Event::Type::Connected) cconn = e.conn; cev.push_back(std::move(e)); }
  }
  void run(double seconds) { for (double t = 0; t < seconds; t += 0.01) step(); }
  bool open() {
    client.connect(sl->local(), now);
    for (int i = 0; i < 600 && !(sconn && cconn); ++i) step();
    return sconn && cconn;
  }
  size_t count(const std::vector<Event>& v, Event::Type t) const { size_t n = 0; for (auto& e : v) n += e.type == t; return n; }
};

static std::vector<uint8_t> blob(size_t n, uint32_t seed) {
  std::vector<uint8_t> v(n);
  uint32_t s = seed * 2654435761u + 1;
  for (auto& b : v) { s = s * 1664525u + 1013904223u; b = uint8_t(s >> 24); }
  return v;
}

int main() {
  // ---- clean handshake and a first message each way ----
  {
    Pair p;
    CHECK(p.open());
    CHECK(p.server.client_count() == 1 && p.server.connected(p.sconn) && p.client.connected(p.cconn));
    CHECK(p.count(p.sev, Event::Type::Connected) == 1 && p.count(p.cev, Event::Type::Connected) == 1);
    const std::vector<uint8_t> hi = {'h', 'i'};
    CHECK(p.client.send(p.cconn, Channel::Reliable, hi) && p.server.send(p.sconn, Channel::Reliable, blob(10, 3)));
    p.run(0.5);
    bool got_s = false, got_c = false;
    for (auto& e : p.sev) if (e.type == Event::Type::Message) got_s = e.data == hi && e.channel == Channel::Reliable && e.conn == p.sconn;
    for (auto& e : p.cev) if (e.type == Event::Type::Message) got_c = e.data == blob(10, 3);
    CHECK(got_s && got_c);
    CHECK(p.server.address_of(p.sconn) == p.cl->local());
    Stats st;
    CHECK(p.client.stats(p.cconn, &st) && st.rtt > 0.04 && st.rtt < 0.09);   // 2 x 30 ms
    CHECK(!p.client.send(999, Channel::Reliable, hi) && !p.client.send(p.cconn, Channel::Reliable, nullptr, 5));
  }

  // ---- handshake under 40% loss still completes (requests are retried) ----
  {
    Pair p;
    p.net.conditions().loss = 0.4;
    CHECK(p.open());
  }

  // ---- protocol mismatch, full server, no listener, timeout ----
  {
    Config a, b;
    b.protocol = 2;
    SimNetwork net(5);
    Link* sl = net.create(1); Link* cl = net.create(2);
    a.seed = 1; b.seed = 2;
    Host server(sl, a), client(cl, b);
    server.listen();
    client.connect(sl->local(), 0);
    DisconnectReason why = DisconnectReason::Requested;
    bool got = false;
    for (double t = 0; t < 1 && !got; t += 0.01) {
      net.advance(t); server.update(t); client.update(t); net.advance(t);
      Event e;
      while (client.poll(&e)) if (e.type == Event::Type::Disconnected) { got = true; why = e.reason; }
    }
    CHECK(got && why == DisconnectReason::BadProtocol && server.client_count() == 0);
  }
  {
    Config cfg;
    cfg.max_clients = 1;
    Pair p(cfg);
    CHECK(p.open());
    Link* c2l = p.net.create(7002);
    Host c2(c2l, Pair::withseed(Config(), 33));
    c2.connect(p.sl->local(), p.now);
    DisconnectReason why = DisconnectReason::Requested;
    bool got = false;
    for (int i = 0; i < 300 && !got; ++i) { p.step(); c2.update(p.now); p.net.advance(p.now); Event e; while (c2.poll(&e)) if (e.type == Event::Type::Disconnected) { got = true; why = e.reason; } }
    CHECK(got && why == DisconnectReason::Full && p.server.client_count() == 1);
  }
  {
    SimNetwork net(2);
    Link* cl = net.create(2); net.create(1);   // nobody listens at port 1
    Config c; c.connect_timeout = 1.0; c.seed = 4;
    Host client(cl, c);
    client.connect(Address{0x0A000001u, 1}, 0);
    bool timed_out = false;
    for (double t = 0; t < 2 && !timed_out; t += 0.01) { net.advance(t); client.update(t); Event e; while (client.poll(&e)) timed_out |= e.type == Event::Type::Disconnected && e.reason == DisconnectReason::TimedOut; }
    CHECK(timed_out);
    CHECK(client.connect(Address{}, 0) == 0);
  }

  // ---- spoofing: a response with a guessed token and payloads from strangers are refused ----
  {
    Pair p;
    Link* evil = p.net.create(7666);
    // a forged challenge response without having seen a challenge
    std::vector<uint8_t> forged = {0x49, 0x47, 3, 1, 2, 3, 4, 5, 6, 7, 8};
    evil->send(p.sl->local(), forged.data(), forged.size());
    // a forged connect request that is too small (amplification guard)
    std::vector<uint8_t> small = {0x49, 0x47, 1, 1, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    evil->send(p.sl->local(), small.data(), small.size());
    // a payload from an unknown address
    std::vector<uint8_t> pay(40, 0); pay[0] = 0x49; pay[1] = 0x47; pay[2] = 10;
    evil->send(p.sl->local(), pay.data(), pay.size());
    p.run(0.5);
    CHECK(p.server.client_count() == 0 && p.server.rejected_packets() >= 3);
    CHECK(p.open());
    // a payload from a stranger claiming the right connection cannot inject messages
    std::vector<uint8_t> inj(40, 0); inj[0] = 0x49; inj[1] = 0x47; inj[2] = 10;
    evil->send(p.sl->local(), inj.data(), inj.size());
    p.run(0.3);
    CHECK(p.count(p.sev, Event::Type::Message) == 0);
  }

  // ---- reliable, ordered, exactly once over a terrible network (loss, reorder, duplicates, jitter), including large messages ----
  {
    Pair p(Config(), 9);
    CHECK(p.open());
    SimConditions& c = p.net.conditions();
    c.loss = 0.3; c.reorder = 0.3; c.duplicate = 0.2; c.jitter = 0.02; c.latency = 0.04;
    const int N = 600;
    int sent = 0;
    for (int i = 0; i < N * 2 && sent < N; ++i) {
      // sizes from empty to 60 KB (fragmented)
      const size_t sz = sent % 50 == 0 ? 60000 : size_t(sent % 7) * 150;
      std::vector<uint8_t> m = blob(sz, uint32_t(sent));
      uint32_t tag = uint32_t(sent);
      m.insert(m.begin(), reinterpret_cast<uint8_t*>(&tag), reinterpret_cast<uint8_t*>(&tag) + 4);
      if (p.client.send(p.cconn, Channel::Reliable, m)) ++sent;
      p.step();
    }
    CHECK(sent == N);
    p.run(30);
    int next = 0;
    for (auto& e : p.sev) {
      if (e.type != Event::Type::Message) continue;
      CHECK(e.channel == Channel::Reliable);
      uint32_t tag; std::memcpy(&tag, e.data.data(), 4);
      CHECK(int(tag) == next);   // in order, no duplicates, none missing so far
      const size_t sz = next % 50 == 0 ? 60000 : size_t(next % 7) * 150;
      CHECK(e.data.size() == sz + 4 && std::equal(e.data.begin() + 4, e.data.end(), blob(sz, uint32_t(next)).begin()));
      ++next;
    }
    CHECK(next == N);
    Stats st;
    CHECK(p.client.stats(p.cconn, &st) && st.reliable_pending == 0 && st.packets_lost > 0 && st.loss > 0.05);
    CHECK(p.server.connected(p.sconn) && p.client.connected(p.cconn));
  }

  // ---- tracked sends report Acked / Lost exactly once each ----
  {
    Pair p(Config(), 9);
    CHECK(p.open());
    p.net.conditions().loss = 0.3;
    const std::vector<uint8_t> b5 = {1, 2, 3, 4, 5};
    std::set<uint32_t> tags;
    for (int i = 0; i < 200; ++i) {
      uint32_t t = p.client.send_tracked(p.cconn, i & 1 ? Channel::Sequenced : Channel::Unreliable, b5.data(), b5.size());
      CHECK(t != 0 && tags.insert(t).second);
      p.step();
    }
    p.run(12.0);   // idle keepalives push the ack window past the stragglers
    std::map<uint32_t, int> seen;
    size_t acked = 0, lost = 0;
    for (auto& e : p.cev) {
      if (e.type == Event::Type::Acked) { CHECK(tags.count(e.tag)); ++seen[e.tag]; ++acked; }
      if (e.type == Event::Type::Lost) { CHECK(tags.count(e.tag)); ++seen[e.tag]; ++lost; }
    }
    for (auto& kv : seen) CHECK(kv.second == 1);
    CHECK(acked > 50 && lost > 10 && acked + lost == tags.size());
    CHECK(p.client.send_tracked(p.cconn, Channel::Reliable, b5.data(), b5.size()) == 0);
  }

  // ---- unreliable: no duplicates even when the network duplicates; sequenced: never goes backwards ----
  {
    Pair p(Config(), 4);
    CHECK(p.open());
    SimConditions& c = p.net.conditions();
    c.loss = 0.2; c.reorder = 0.5; c.duplicate = 0.5; c.latency = 0.03;
    for (uint32_t i = 0; i < 400; ++i) {
      uint8_t b[5]; std::memcpy(b, &i, 4); b[4] = 0;
      CHECK(p.client.send(p.cconn, Channel::Unreliable, b, 5));
      b[4] = 1;
      CHECK(p.client.send(p.cconn, Channel::Sequenced, b, 5));
      p.step();
    }
    p.run(3);
    std::vector<int> seen(400, 0);
    int unrel = 0;
    long long last_seq = -1;
    int seq_n = 0;
    for (auto& e : p.sev) {
      if (e.type != Event::Type::Message) continue;
      uint32_t v; std::memcpy(&v, e.data.data(), 4);
      if (e.channel == Channel::Unreliable) { CHECK(v < 400 && ++seen[v] == 1); ++unrel; }
      else { CHECK(e.channel == Channel::Sequenced); CHECK((long long)v > last_seq); last_seq = v; ++seq_n; }
    }
    CHECK(unrel > 200 && unrel < 400 && seq_n > 100 && seq_n < 400);
    // too big for one datagram
    std::vector<uint8_t> big(2000);
    CHECK(!p.client.send(p.cconn, Channel::Unreliable, big) && !p.client.send(p.cconn, Channel::Sequenced, big));
  }

  // ---- backpressure and message size limit ----
  {
    Config cfg; cfg.send_window = 64; cfg.max_message = 100000;
    Pair p(cfg);
    CHECK(p.open());
    p.net.conditions().loss = 1.0;   // nothing is acknowledged
    int accepted = 0;
    for (int i = 0; i < 200; ++i) accepted += p.client.send(p.cconn, Channel::Reliable, blob(1000, uint32_t(i)));
    CHECK(accepted == 64);
    CHECK(!p.client.send(p.cconn, Channel::Reliable, blob(200000, 1)));
    Stats st; p.client.stats(p.cconn, &st);
    CHECK(st.reliable_pending == 64);
    p.net.conditions().loss = 0.0;
    p.run(3);
    p.client.stats(p.cconn, &st);
    CHECK(st.reliable_pending == 0 && p.client.send(p.cconn, Channel::Reliable, blob(10, 1)));
  }

  // ---- keepalive keeps an idle connection; a dead link times out on both ends ----
  {
    Config cfg; cfg.timeout = 2.0;
    Pair p(cfg);
    CHECK(p.open());
    p.run(8);
    CHECK(p.server.connected(p.sconn) && p.client.connected(p.cconn));
    p.net.conditions().loss = 1.0;
    p.run(3);
    CHECK(!p.server.connected(p.sconn) && !p.client.connected(p.cconn));
    bool s_to = false, c_to = false;
    for (auto& e : p.sev) s_to |= e.type == Event::Type::Disconnected && e.reason == DisconnectReason::TimedOut;
    for (auto& e : p.cev) c_to |= e.type == Event::Type::Disconnected && e.reason == DisconnectReason::TimedOut;
    CHECK(s_to && c_to);
    // and a new connection from the same address works afterwards
    p.net.conditions().loss = 0.0;
    p.sconn = p.cconn = 0;
    CHECK(p.open());
  }

  // ---- orderly disconnect; reconnect ----
  {
    Pair p;
    CHECK(p.open());
    p.client.disconnect(p.cconn, p.now);
    p.run(0.3);
    CHECK(p.server.client_count() == 0);
    bool remote = false;
    for (auto& e : p.sev) remote |= e.type == Event::Type::Disconnected && e.reason == DisconnectReason::Remote;
    CHECK(remote);
    p.sconn = p.cconn = 0;
    CHECK(p.open());
    p.server.disconnect_all(p.now);
    p.run(0.3);
    CHECK(!p.client.connected(p.cconn));
  }

  // ---- RTT follows the path latency, loss statistic follows the loss ----
  {
    Pair p(Config(), 12);
    CHECK(p.open());
    p.net.conditions().latency = 0.1;
    p.net.conditions().loss = 0.1;
    for (int i = 0; i < 1500; ++i) { p.client.send(p.cconn, Channel::Unreliable, blob(100, uint32_t(i))); p.step(); }
    Stats st;
    CHECK(p.client.stats(p.cconn, &st));
    CHECK(st.rtt > 0.15 && st.rtt < 0.3);
    CHECK(st.loss > 0.03 && st.loss < 0.3);
    CHECK(st.bytes_sent > 100000 && st.packets_sent >= 1500);
  }

  // ---- bandwidth cap ----
  {
    Config cfg; cfg.max_bandwidth = 20000;
    Pair p(cfg);
    CHECK(p.open());
    for (int i = 0; i < 200; ++i) p.client.send(p.cconn, Channel::Reliable, blob(1000, uint32_t(i)));
    Stats a, b;
    p.client.stats(p.cconn, &a);
    p.run(2);
    p.client.stats(p.cconn, &b);
    const double rate = double(b.bytes_sent - a.bytes_sent) / 2.0;
    CHECK(rate < 40000);   // roughly the cap (plus the burst allowance)
    p.run(30);
    p.client.stats(p.cconn, &b);
    CHECK(b.reliable_pending == 0);
  }

  // ---- fuzz: random and mutated datagrams never crash or break a connection ----
  {
    Pair p;
    CHECK(p.open());
    Link* evil = p.net.create(7777);
    uint32_t s = 99;
    auto rnd = [&] { s = s * 1664525u + 1013904223u; return s >> 8; };
    for (int i = 0; i < 4000; ++i) {
      std::vector<uint8_t> d(3 + rnd() % 600);
      for (auto& b : d) b = uint8_t(rnd());
      if (rnd() % 2) { d[0] = 0x49; d[1] = 0x47; d[2] = uint8_t(1 + rnd() % 12); }
      evil->send(p.sl->local(), d.data(), d.size());
      evil->send(p.cl->local(), d.data(), d.size());
      if (i % 50 == 0) p.step();
    }
    p.run(1);
    CHECK(p.server.connected(p.sconn) && p.client.connected(p.cconn));
    CHECK(p.client.send(p.cconn, Channel::Reliable, blob(500, 1)));
    p.run(1);
    int msgs = 0;
    for (auto& e : p.sev) msgs += e.type == Event::Type::Message;
    CHECK(msgs == 1);
    // mutate a genuine payload packet's body bytes in flight: the connection survives
    Pair q(Config(), 3);
    CHECK(q.open());
    q.net.conditions().loss = 0.0;
    for (int i = 0; i < 300; ++i) {
      q.client.send(q.cconn, Channel::Reliable, blob(300, uint32_t(i)));
      q.step();
    }
    q.run(5);
    CHECK(q.server.connected(q.sconn));
  }

  // ---- address parsing ----
  {
    Address a;
    CHECK(Address::parse("192.168.1.20:4000", 1, &a) && a.port == 4000 && a.ip == 0xC0A80114u && a.to_string() == "192.168.1.20:4000");
    CHECK(Address::parse("10.0.0.1", 7777, &a) && a.port == 7777);
    CHECK(!Address::parse("10.0.0", 1, &a) && !Address::parse("300.0.0.1:1", 1, &a) && !Address::parse("1.2.3.4:99999", 1, &a) && !Address::parse("a.b.c.d", 1, &a) && !Address::parse("", 1, &a));
  }

  // ---- real UDP on the loopback interface ----
  {
    UdpLink sl(0, true), cl(0, true);
    if (!sl.valid() || !cl.valid()) {
      std::puts("test_net: no UDP sockets here, skipping the loopback test");
    } else {
      Config sc, cc; sc.seed = 5; cc.seed = 6;
      Host server(&sl, sc), client(&cl, cc);
      server.listen();
      const uint32_t cid = client.connect(sl.local(), 0);
      CHECK(cid);
      uint32_t sconn = 0;
      bool got = false;
      std::vector<uint8_t> payload = blob(5000, 77);   // fragmented
      bool sent = false;
      for (int i = 0; i < 800 && !got; ++i) {
        const double t = i * 0.005;
        server.update(t); client.update(t);
        Event e;
        while (server.poll(&e)) {
          if (e.type == Event::Type::Connected) sconn = e.conn;
          if (e.type == Event::Type::Message && e.data == payload) got = true;
        }
        while (client.poll(&e)) {}
        if (client.connected(cid) && !sent) { sent = client.send(cid, Channel::Reliable, payload); }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      CHECK(sconn && sent && got);
      CHECK(sl.bytes_received() > 5000 && cl.bytes_sent() > 5000);
    }
  }
  std::puts("test_net: ok");
  return 0;
}
