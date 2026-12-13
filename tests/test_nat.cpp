// NAT traversal: the relay server, hole punching through every NAT behaviour, relay fallback, a path that dies, limits, and hostile input.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "nat_sim.h"
#include "net/host.h"
#include "net/nat.h"
#include "net/determinism.h"
#include "net/p2p.h"
#include "net/session.h"
#include "net_rig.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <thread>
#include <memory>

using namespace ignis::net;

static const Address kServer{0x0A000001u, 6000};

struct Arena {
  SimNetwork net;
  double now = 0;
  Link* server_link;
  RelayServer server;
  explicit Arena(uint32_t seed = 1, const RelayConfig& rc = {}) : net(seed), server_link(net.create(6000)), server(server_link, rc) {}
  std::vector<NatLink*> links;
  void add(NatLink* l) { links.push_back(l); }
  void step(double dt = 1.0 / 60) {
    now += dt;
    net.advance(now);
    server.update(now);
    for (NatLink* l : links) l->update(now);
    net.advance(now);
  }
  void run(double s) { for (double t = 0; t < s; t += 1.0 / 60) step(); }
};

static NatConfig ncfg(uint64_t seed, bool direct = true) {
  NatConfig c;
  c.server = kServer;
  c.seed = seed;
  c.allow_direct = direct;
  return c;
}

static std::vector<std::string> take(Link& l) {
  std::vector<std::string> v;
  Datagram d;
  while (l.receive(&d)) v.emplace_back(d.data.begin(), d.data.end());
  return v;
}
static bool send_text(NatLink& l, const Address& to, const std::string& s) { return l.send(to, reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

static const char* name(NatKind k) {
  switch (k) { case NatKind::Open: return "open"; case NatKind::FullCone: return "full-cone"; case NatKind::PortRestricted: return "port-restricted"; default: return "symmetric"; }
}

int main() {
  // ---- registration and plain relaying ----
  {
    Arena w;
    Link* la = w.net.create(7001);
    Link* lb = w.net.create(7002);
    NatLink a(la, ncfg(11, false)), b(lb, ncfg(12, false));
    w.add(&a); w.add(&b);
    CHECK(!a.registered() && a.local() == Address{});
    w.run(1);
    CHECK(a.registered() && b.registered() && a.id() != b.id() && a.id() != 0);
    CHECK(a.reflexive() == la->local() && b.reflexive() == lb->local());
    CHECK(is_virtual(a.local()) && virtual_id(a.local()) == a.id());
    CHECK(w.server.clients() == 2);
    CHECK(send_text(a, b.local(), "hello") && !a.send(Address::loopback(9), reinterpret_cast<const uint8_t*>("x"), 1));   // only virtual addresses
    w.run(0.3);
    Datagram d;
    CHECK(b.receive(&d) && std::string(d.data.begin(), d.data.end()) == "hello" && d.from == a.local());
    CHECK(a.path(b.local()) == NatLink::Path::Relayed && a.direct_out() == 0 && w.server.relayed_packets() == 1);
    Address p;
    CHECK(parse_peer(std::to_string(a.id()), &p) && p == a.local());
    CHECK(parse_peer(a.local().to_string(), &p) && p == a.local());
    CHECK(!parse_peer("", &p) && !parse_peer("0", &p) && !parse_peer("10.0.0.1:5", &p) && !parse_peer("abc", &p));
  }

  // ---- every pair of NAT behaviours: data flows at once, and goes direct wherever a NAT allows it ----
  const NatKind kinds[] = {NatKind::Open, NatKind::FullCone, NatKind::PortRestricted, NatKind::Symmetric};
  for (NatKind ka : kinds) {
    for (NatKind kb : kinds) {
      Arena w(3);
      NatBox boxa(w.net, ka, 20000), boxb(w.net, kb, 30000);
      Link* la = boxa.attach(7001);
      Link* lb = boxb.attach(7002);
      NatLink a(la, ncfg(21)), b(lb, ncfg(22));
      w.add(&a); w.add(&b);
      w.run(1);
      CHECK(a.registered() && b.registered());
      // traffic from the first datagram on (through the relay), then both directions for a while
      send_text(a, b.local(), "first");
      w.run(0.2);
      auto got = take(b);
      CHECK(got.size() >= 1 && got[0] == "first");
      int a_got = 0, b_got = 0;
      for (int i = 0; i < 400; ++i) {
        send_text(a, b.local(), "a" + std::to_string(i));
        send_text(b, a.local(), "b" + std::to_string(i));
        w.step();
        a_got += int(take(a).size());
        b_got += int(take(b).size());
      }
      w.run(0.3);
      a_got += int(take(a).size());
      b_got += int(take(b).size());
      const bool hard = (ka == NatKind::Symmetric && (kb == NatKind::Symmetric || kb == NatKind::PortRestricted)) || (kb == NatKind::Symmetric && ka == NatKind::PortRestricted);
      if (hard) {
        CHECK(a.path(b.local()) == NatLink::Path::Relayed && b.path(a.local()) == NatLink::Path::Relayed);
      } else {
        if (a.path(b.local()) != NatLink::Path::Direct || b.path(a.local()) != NatLink::Path::Direct) std::fprintf(stderr, "%s <-> %s: not direct (%d / %d)\n", name(ka), name(kb), int(a.path(b.local())), int(b.path(a.local())));
        CHECK(a.path(b.local()) == NatLink::Path::Direct && b.path(a.local()) == NatLink::Path::Direct);
        CHECK(a.direct_out() > 300 && b.direct_out() > 300);
      }
      CHECK(a_got >= 399 && b_got >= 399);   // nothing lost to the switch (the simulated network itself is clean)
    }
  }

  // ---- a direct path that dies falls back to the relay and traffic continues ----
  {
    Arena w(5);
    NatBox boxa(w.net, NatKind::PortRestricted, 20000), boxb(w.net, NatKind::FullCone, 30000);
    NatLink a(boxa.attach(7001), ncfg(31)), b(boxb.attach(7002), ncfg(32));
    w.add(&a); w.add(&b);
    w.run(1);
    for (int i = 0; i < 240; ++i) { send_text(a, b.local(), "x"); send_text(b, a.local(), "y"); w.step(); take(a); take(b); }
    CHECK(a.path(b.local()) == NatLink::Path::Direct);
    boxa.keep = boxb.keep = kServer;
    boxa.block_inbound = true; boxb.block_inbound = true;   // both NAT bindings die
    int a_got = 0;
    for (int i = 0; i < 600; ++i) { send_text(b, a.local(), "z" + std::to_string(i)); send_text(a, b.local(), "w"); w.step(); a_got += int(take(a).size()); take(b); }
    CHECK(a.path(b.local()) == NatLink::Path::Relayed && b.path(a.local()) == NatLink::Path::Relayed);
    CHECK(a_got > 300);   // after a short gap the relay carries it
  }

  // ---- limits and hostile input ----
  {
    RelayConfig rc;
    rc.max_bytes_per_second = 20000;
    Arena w(7, rc);
    Link* la = w.net.create(7001);
    Link* lb = w.net.create(7002);
    NatLink a(la, ncfg(41, false)), b(lb, ncfg(42, false));
    w.add(&a); w.add(&b);
    w.run(1);
    const std::string big(1000, 'q');
    int sent = 0;
    for (int i = 0; i < 120; ++i) { if (send_text(a, b.local(), big)) ++sent; w.step(1.0 / 600); }   // 120 KB in 0.2 s against a 20 KB/s limit
    w.run(0.3);
    const size_t got = take(b).size();
    CHECK(sent == 120 && got < 40 && got >= 15 && w.server.dropped_packets() >= 80);

    // forged: a relay request with a valid token but from another address, an unknown token, unpadded registers, junk
    Link* evil = w.net.create(7666);
    const uint64_t before = w.server.dropped_packets(), relayed = w.server.relayed_packets();
    std::vector<uint8_t> junk = {0x4E, 0x54, 7, 1, 2, 3, 4, 5, 6, 7, 8};
    for (int i = 0; i < 50; ++i) { junk[3] = uint8_t(i); evil->send(kServer, junk.data(), junk.size()); }
    std::vector<uint8_t> reg = {0x4E, 0x54, 1, 9, 9, 9, 9, 9, 9, 9, 9};   // a register that is not padded to the minimum: no reply
    evil->send(kServer, reg.data(), reg.size());
    for (size_t n : {size_t(0), size_t(1), size_t(2), size_t(3), size_t(5)}) { std::vector<uint8_t> z(n, 0x4E); evil->send(kServer, z.data(), z.size()); }
    w.run(0.2);
    Datagram d;
    CHECK(!evil->receive(&d));
    CHECK(w.server.dropped_packets() >= before + 55 && w.server.relayed_packets() == relayed && w.server.clients() == 2);

    // a stranger's datagram (not the server, not an introduced peer) never reaches the application; a forged punch with the wrong nonce does nothing
    std::vector<uint8_t> hello = {'h', 'i'};
    evil->send(la->local(), hello.data(), hello.size());
    std::vector<uint8_t> punch = {0x4E, 0x54, 6, uint8_t(b.id()), uint8_t(b.id() >> 8), uint8_t(b.id() >> 16), 0, 1, 2, 3, 4, 5, 6, 7, 8, 0};
    evil->send(la->local(), punch.data(), punch.size());
    w.run(0.2);
    CHECK(!a.receive(&d) && a.path(b.local()) != NatLink::Path::Direct);
    // garbage from the "server" address does not crash a link either
    for (int i = 0; i < 200; ++i) {
      std::vector<uint8_t> g(size_t(i % 40), uint8_t(i * 7));
      if (g.size() >= 3) { g[0] = 0x4E; g[1] = 0x54; g[2] = uint8_t(i % 10); }
      evil->send(la->local(), g.data(), g.size());
    }
    w.run(0.2);
    while (a.receive(&d)) {}
  }

  // ---- the transport on top: a secure client-server connection between two symmetric NATs, through the relay ----
  {
    Arena w(9);
    NatBox boxa(w.net, NatKind::Symmetric, 20000), boxb(w.net, NatKind::Symmetric, 30000);
    NatLink sl(boxa.attach(7001), ncfg(51)), cl(boxb.attach(7002), ncfg(52));
    w.add(&sl); w.add(&cl);
    Config sc, cc;
    sc.security.enabled = cc.security.enabled = true;
    sc.security.auth_secret = cc.security.auth_secret = "pw";
    sc.timeout = cc.timeout = 5;
    sc.seed = 3; cc.seed = 4;
    Host server(&sl, sc), client(&cl, cc);
    server.listen();
    w.run(1);
    const uint32_t conn = client.connect(sl.local(), w.now);
    CHECK(conn != 0);
    const int total = 300;
    int next_send = 0, received = 0;
    bool ordered = true;
    for (int i = 0; i < 60 * 12 && received < total; ++i) {
      if (next_send < total && client.connected(conn)) {
        const std::string m = "msg" + std::to_string(next_send);
        if (client.send(conn, Channel::Reliable, reinterpret_cast<const uint8_t*>(m.data()), m.size())) ++next_send;
      }
      w.step();
      server.update(w.now); client.update(w.now);
      Event e;
      while (server.poll(&e)) if (e.type == Event::Type::Message) { if (std::string(e.data.begin(), e.data.end()) != "msg" + std::to_string(received)) ordered = false; ++received; }
      while (client.poll(&e)) {}
    }
    CHECK(received == total && ordered);
    CHECK(server.secure() && sl.path(cl.local()) == NatLink::Path::Relayed);
  }

  // ---- a four-player lockstep match, every player behind a different kind of NAT, encrypted, through the relay ----
  {
    Arena w(13);
    NatBox box1(w.net, NatKind::Open, 20000), box2(w.net, NatKind::FullCone, 21000), box3(w.net, NatKind::PortRestricted, 22000), box4(w.net, NatKind::Symmetric, 23000);
    NatBox* boxes[4] = {&box1, &box2, &box3, &box4};
    struct Peer { Link* link; std::unique_ptr<P2PSession> s; uint64_t state = 1; std::map<uint32_t, uint64_t> sums; uint32_t desyncs = 0; };
    std::vector<std::unique_ptr<Peer>> peers;
    std::string code;
    for (int i = 0; i < 4; ++i) {
      auto p = std::make_unique<Peer>();
      p->link = boxes[i]->attach(uint16_t(7100 + i));
      P2POptions o;
      o.link = p->link;
      o.relay = kServer.to_string();
      o.players = 4;
      o.transport.timeout = 6;
      o.transport.security.enabled = true;
      o.transport.security.auth_secret = "match";
      o.transport.seed = 100 + uint64_t(i);
      o.join = i == 0 ? "" : code;
      if (i == 0) {   // the host first: it needs a moment to learn its room code
        p->s = std::make_unique<P2PSession>(o);
        CHECK(p->s->ok());
        for (int k = 0; k < 120 && p->s->room_code().empty(); ++k) { w.step(); p->s->update(w.now); }
        code = p->s->room_code();
        CHECK(!code.empty());
      } else {
        p->s = std::make_unique<P2PSession>(o);
        CHECK(p->s->ok());
      }
      Peer* pp = p.get();
      p->s->set_step([pp](uint32_t f, const std::vector<PlayerInput>& in) {
        for (size_t k = 0; k < in.size(); ++k) pp->state = pp->state * 6364136223846793005ull + (in[k].data.empty() ? uint64_t(k) : uint64_t(in[k].data[0])) + k;
        pp->sums[f] = pp->state;
      });
      p->s->set_checksum([pp] { return pp->state; });
      p->s->on_desync([pp](uint32_t, uint32_t, uint64_t, uint64_t) { ++pp->desyncs; });
      peers.push_back(std::move(p));
    }
    for (auto& p : peers) w.add(p->s->nat());
    for (int i = 0; i < 60 * 25; ++i) {
      w.step();
      for (auto& p : peers) {
        const uint8_t in = uint8_t(p->s->slot() * 3 + (i / 20) % 5);
        p->s->set_local_input(&in, 1);
        p->s->update(w.now);
      }
    }
    uint32_t common = ~0u;
    for (auto& p : peers) {
      CHECK(p->s->phase() == P2PSession::Phase::Running && p->desyncs == 0);
      CHECK(!p->sums.empty());
      common = std::min(common, p->sums.rbegin()->first);
    }
    CHECK(common > 200);
    for (auto& p : peers) CHECK(p->sums.at(common) == peers[0]->sums.at(common));
    // the symmetric player reaches the port-restricted one only through the relay, the open one directly
    NatLink* n4 = peers[3]->s->nat();
    CHECK(n4->path(peers[2]->s->nat()->local()) != NatLink::Path::Direct);   // (Relayed, or a retry in progress)
    CHECK(n4->path(peers[0]->s->nat()->local()) == NatLink::Path::Direct);
    CHECK(peers[0]->s->nat()->path(peers[1]->s->nat()->local()) == NatLink::Path::Direct);
  }

  // ---- a replicated client-server session through the relay ----
  {
    Arena w(15);
    NatBox boxa(w.net, NatKind::PortRestricted, 20000), boxb(w.net, NatKind::Symmetric, 30000);
    Side sw, cw;
    SessionOptions so;
    so.mode = so.Mode::Server;
    so.link = boxa.attach(7201);
    so.relay = kServer.to_string();
    NetSession server(sw.world, sw.schema, so);
    CHECK(server.ok());
    for (int k = 0; k < 120 && server.room_code().empty(); ++k) { w.step(); server.update(w.now); }
    CHECK(!server.room_code().empty());
    SessionOptions co;
    co.mode = co.Mode::Client;
    co.link = boxb.attach(7202);
    co.relay = kServer.to_string();
    co.address = server.room_code();
    NetSession client(cw.world, cw.schema, co);
    CHECK(client.ok());
    w.add(server.nat()); w.add(client.nat());
    for (int i = 0; i < 60 * 6; ++i) { w.step(); server.update(w.now); client.update(w.now); }
    CHECK(client.connected() && server.stats().clients == 1);
  }

  // ---- real sockets on the loopback interface: a relay server and two peers ----
  {
    UdpLink sl(0, true), la(0, true), lb(0, true);
    CHECK(sl.valid() && la.valid() && lb.valid());
    RelayServer server(&sl);
    NatConfig c;
    c.server = Address::loopback(sl.local().port);
    NatLink a(&la, c), b(&lb, c);
    const auto t0 = std::chrono::steady_clock::now();
    int got = 0;
    for (int i = 0; i < 300 && got < 50; ++i) {
      const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      server.update(now); a.update(now); b.update(now);
      if (a.registered() && b.registered()) { const uint8_t m = 1; a.send(b.local(), &m, 1); }
      Datagram d;
      while (b.receive(&d)) ++got;
      while (a.receive(&d)) {}
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(got >= 50 && a.relayed_out() > 0 && a.path(b.local()) == NatLink::Path::Direct);   // on loopback the punch works at once
  }

  std::puts("test_nat: ok");
  return 0;
}
