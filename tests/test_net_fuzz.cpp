// Fuzzing the message decoders above the transport (test_net covers the datagram layer): a rogue peer that speaks the transport correctly sends
// random and mutated application messages to a replication server (snapshot acks, RPCs, prediction inputs), to a replication client (welcome,
// snapshots, RPCs), to a P2P lobby host and match (lobby control, lockstep, late join), and to a P2P joiner. Genuine traffic is captured first so
// the mutations reach deep into each decoder. Nothing may crash (the sanitizer job runs this too), and genuine peers keep working.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#include "check.h"
#include "net/p2p.h"
#include "net/prediction.h"
#include "net/rpc.h"
#include "net_rig.h"

namespace {

struct Rng {
  uint32_t s;
  uint32_t operator()() { s = s * 1664525u + 1013904223u; return s >> 8; }
  uint32_t below(uint32_t n) { return n ? (*this)() % n : 0; }
};

std::vector<uint8_t> random_message(Rng& r, uint8_t type, size_t max_len = 200) {
  std::vector<uint8_t> m(1 + r.below(uint32_t(max_len)));
  for (auto& b : m) b = uint8_t(r());
  m[0] = type;
  return m;
}

// A few random edits; the message type (first byte) is kept most of the time so the edit reaches that type's decoder.
std::vector<uint8_t> mutate(const std::vector<uint8_t>& in, Rng& r) {
  std::vector<uint8_t> m = in;
  const int ops = 1 + int(r.below(3));
  for (int k = 0; k < ops; ++k) {
    const size_t n = m.size();
    switch (r.below(7)) {
      case 0: if (n) m[r.below(uint32_t(n))] ^= uint8_t(1u << r.below(8)); break;
      case 1: m.resize(r.below(uint32_t(n + 1))); break;
      case 2: for (uint32_t i = 1 + r.below(64); i; --i) m.push_back(uint8_t(r())); break;
      case 3: if (n >= 4) {
                const size_t at = r.below(uint32_t(n - 3));
                const uint32_t v = r.below(3) == 0 ? 0u : r.below(2) ? 0xFFFFFFFFu : r();
                for (int i = 0; i < 4; ++i) m[at + i] = uint8_t(v >> (8 * i));
              } break;
      case 4: if (n) m[r.below(uint32_t(n))] = uint8_t(r()); break;
      case 5: if (n > 1) m.erase(m.begin() + long(1 + r.below(uint32_t(n - 1)))); break;
      default: if (n) m.insert(m.begin() + long(r.below(uint32_t(n))), uint8_t(r())); break;
    }
  }
  if (!in.empty() && !m.empty() && r.below(10)) m[0] = in[0];
  if (m.empty() && !in.empty()) m.push_back(in[0]);
  return m;
}

Channel any_channel(Rng& r) { return Channel(r.below(3)); }

// A raw transport endpoint: connects or listens, records the messages it gets and can send anything.
struct Rogue {
  Link* link;
  Host host;
  uint32_t conn = 0;              // the first connection (to the server or lobby host)
  std::vector<uint32_t> peers;    // every established connection
  std::vector<Event> got;
  explicit Rogue(Link* l) : link(l), host(l) {}
  void pump(double now) {
    host.update(now);
    Event e;
    while (host.poll(&e)) {
      if (e.type == Event::Type::Connected) { if (!conn) conn = e.conn; peers.push_back(e.conn); }
      else if (e.type == Event::Type::Disconnected) {
        if (e.conn == conn) conn = 0;
        std::erase(peers, e.conn);
      }
      else if (e.type == Event::Type::Message) got.push_back(std::move(e));
    }
  }
  void send(Channel ch, const std::vector<uint8_t>& m) { if (conn && !m.empty()) host.send(conn, ch, m); }
  void send_to(uint32_t c, Channel ch, const std::vector<uint8_t>& m) { if (c && !m.empty()) host.send(c, ch, m); }
};

Address at(uint16_t port) { Address a; Address::parse("10.0.0.1:" + std::to_string(port), 0, &a); return a; }

void put_u32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i))); }

// A replicated world with churn: spawns, despawns, changing fields, entity references (so snapshots carry every record kind).
struct Churn {
  std::vector<Entity> live;
  Rng r{77};
  void step(Side& s) {
    if (live.size() < 30 || r.below(4) == 0) {
      Entity e = spawn(s, float(r.below(100)), 0, float(r.below(100)));
      Game g;
      g.hp = r();
      std::snprintf(g.name, sizeof g.name, "e%u", r.below(1000));
      if (!live.empty()) g.target = live[r.below(uint32_t(live.size()))];
      s.world.add(e, g);
      live.push_back(e);
    }
    if (live.size() > 40 || r.below(5) == 0) {
      const size_t i = r.below(uint32_t(live.size()));
      s.world.destroy(live[i]);
      live.erase(live.begin() + long(i));
    }
    for (int k = 0; k < 5 && !live.empty(); ++k) {
      Entity e = live[r.below(uint32_t(live.size()))];
      if (auto* t = s.world.get<Transform>(e)) t->position[1] += 0.5f;
      if (auto* g = s.world.get<Game>(e)) { g->hp += 1; g->v[0] = float(r.below(10)); g->flag ^= 1; }
    }
  }
};

constexpr uint8_t kWelcome = 0, kSnapshot = 1, kReady = 2;

}  // namespace

int main() {
  const auto walk = [](World& w, Entity e, const uint8_t* in, size_t n, float dt) {
    if (auto* t = w.get<Transform>(e)) for (size_t i = 0; i < n && i < 3; ++i) t->position[i] += float(int8_t(in[i])) * dt;
  };
  std::vector<std::vector<uint8_t>> snapshots;   // genuine server -> client traffic, for the client fuzz
  std::vector<uint8_t> welcome;

  // ---- replication server, RPC and prediction decoders under a rogue client; a genuine client keeps mirroring ----
  {
    Rig rig(make_rules(), 11);
    ServerRpc srpc(rig.server);
    uint64_t hellos = 0;
    srpc.on("hello", [&](uint32_t, const uint8_t*, size_t) { ++hellos; });
    PredictionServer ps(rig.server, walk);
    rig.before_server = [&](double now) { ps.update(now); };
    Churn churn;
    auto& good = rig.add_client();
    Rogue rogue(rig.net.create(7100));
    rogue.host.connect(at(7000), rig.now);
    for (int i = 0; i < 600 && (!good.rc->welcomed() || rogue.got.empty()); ++i) { rig.step(); rogue.pump(rig.now); }
    CHECK(good.rc->welcomed() && !rogue.got.empty() && rogue.got[0].data.size() >= 13 && rogue.got[0].data[0] == kWelcome);
    welcome = rogue.got[0].data;
    uint32_t rogue_id = 0;
    for (int i = 0; i < 4; ++i) rogue_id |= uint32_t(welcome[1 + i]) << (8 * i);
    rogue.send(Channel::Reliable, {kReady});
    Entity mine = spawn(rig.sw, 0, 0, 0, rogue_id);
    (void)mine;
    // capture three seconds of genuine snapshots under churn
    for (int i = 0; i < 180; ++i) {
      churn.step(rig.sw);
      rig.step();
      rogue.pump(rig.now);
    }
    for (auto& e : rogue.got) if (!e.data.empty() && e.data[0] == kSnapshot) snapshots.push_back(e.data);
    CHECK(snapshots.size() > 30);

    Rng r{1234};
    const uint32_t hello = rpc_hash("hello");
    uint64_t sent = 0;
    for (int i = 0; i < 900; ++i) {
      churn.step(rig.sw);
      for (int k = 0; k < 8; ++k, ++sent) {
        std::vector<uint8_t> m;
        switch (r.below(6)) {
          case 0: m = random_message(r, uint8_t(r())); break;                       // any type
          case 1: m = random_message(r, uint8_t(r.below(20))); break;                // the replication range and just above
          case 2: m = {16}; put_u32(m, r.below(2) ? hello : r()); for (uint32_t n = r.below(40); n; --n) m.push_back(uint8_t(r())); break;
          case 3: {                                                                  // a well-formed input batch with wild values
            m = {17, uint8_t(r.below(4) ? r.below(8) : r())};
            for (uint32_t c = r.below(8); c; --c) {
              put_u32(m, r.below(3) ? r.below(5000) : r());
              const float dts[] = {1.f / 60, 0.f, -1.f, 1e30f, std::numeric_limits<float>::quiet_NaN(), 5.f};
              uint32_t bits;
              std::memcpy(&bits, &dts[r.below(6)], 4);
              put_u32(m, bits);
              const uint8_t len = uint8_t(r.below(4) ? r.below(8) : r());
              m.push_back(len);
              for (uint32_t n = r.below(4) ? len : r.below(300); n; --n) m.push_back(uint8_t(r()));
            }
            break;
          }
          case 4: m = mutate({kReady}, r); break;
          default: m = mutate(snapshots[r.below(uint32_t(snapshots.size()))], r); break;   // a client has no business sending these
        }
        rogue.send(any_channel(r), m);
      }
      rig.step();
      rogue.pump(rig.now);
      if (!rogue.conn) rogue.host.connect(at(7000), rig.now);
      rogue.got.clear();
    }
    rig.run(1.0);
    // the genuine client still mirrors the server's entities
    size_t server_side = 0;
    rig.sw.world.each<NetIdentity>([&](Entity, NetIdentity&) { ++server_side; });
    CHECK(good.host->connected(good.rc->server_conn()));
    if (good.rc->entity_count() != server_side) std::printf("client %zu server %zu\n", good.rc->entity_count(), server_side);
    CHECK(good.rc->entity_count() == server_side);
    std::printf("replication server: %llu rogue messages, %llu rpc hellos, prediction dropped %llu; client mirrors %zu entities\n",
                (unsigned long long)sent, (unsigned long long)hellos, (unsigned long long)ps.dropped_old, server_side);
  }

  // ---- replication client and its RPC/prediction decoders under a rogue server replaying mutated genuine traffic ----
  {
    SimNetwork net(21);
    Rogue server(net.create(7000));
    server.host.listen();
    Side side;
    Link* cl = net.create(7001);
    Host chost(cl);
    ReplicationClient rc(chost, side.world, side.schema, make_rules());
    ClientRpc crpc(rc);
    uint64_t pings = 0;
    crpc.on("ping", [&](const uint8_t*, size_t) { ++pings; });
    PredictionClient pc(rc, walk);
    chost.connect(at(7000), 0);
    double now = 0;
    auto step = [&] { now += 1.0 / 60; net.advance(now); server.pump(now); rc.update(now); pc.update(1.0 / 60); net.advance(now); };
    for (int i = 0; i < 300 && !server.conn; ++i) step();
    CHECK(server.conn);
    server.send(Channel::Reliable, welcome);
    for (int i = 0; i < 30; ++i) step();
    CHECK(rc.welcomed());
    // the genuine stream first: the client mirrors it
    for (auto& s : snapshots) { server.send(Channel::Unreliable, s); step(); }
    const size_t mirrored = rc.entity_count();
    CHECK(mirrored > 10);

    Rng r{99};
    const uint32_t ping = rpc_hash("ping");
    uint64_t sent = 0;
    for (int i = 0; i < 1500; ++i) {
      for (int k = 0; k < 8; ++k, ++sent) {
        std::vector<uint8_t> m;
        switch (r.below(6)) {
          case 0: m = random_message(r, uint8_t(1 + r.below(255))); break;
          case 1: m = mutate(welcome, r); m.resize(std::min<size_t>(m.size(), 12)); break;   // a short welcome (a full wrong one ends the session, by design)
          case 2: m = {16}; put_u32(m, r.below(2) ? ping : r()); for (uint32_t n = r.below(40); n; --n) m.push_back(uint8_t(r())); break;
          case 3: m = snapshots[r.below(uint32_t(snapshots.size()))]; break;           // replayed out of order
          default: m = mutate(snapshots[r.below(uint32_t(snapshots.size()))], r); break;
        }
        if (!m.empty() && m[0] == kWelcome && m.size() > 12) m.resize(12);
        server.send(any_channel(r), m);
      }
      if (i % 10 == 0) pc.submit(std::vector<uint8_t>{1, 2, 3}, 1.0f / 60);
      step();
    }
    for (int i = 0; i < 60; ++i) step();
    CHECK(chost.connected(rc.server_conn()) && !rc.layout_mismatch());
    CHECK(rc.entity_count() < 100000);
    const auto& st = rc.stats();
    std::printf("replication client: %llu rogue messages, %llu snapshots in, %llu records applied, %llu stale, %u tombstones, %llu pings\n",
                (unsigned long long)sent, (unsigned long long)st.snapshots_received, (unsigned long long)st.records_applied,
                (unsigned long long)st.records_stale, st.tombstones, (unsigned long long)pings);
  }

  // ---- P2P: a rogue peer in the lobby and the running match, then a rogue lobby host feeding a joiner ----
  struct Peer {
    std::unique_ptr<P2PSession> s;
    std::vector<int32_t> pos;
    uint64_t sum() const { uint64_t h = 1469598103934665603ull; for (int32_t v : pos) h = (h ^ uint32_t(v)) * 1099511628211ull; return h; }
  };
  auto make_peer = [](Link* link, const std::string& join, uint32_t players) {
    auto p = std::make_unique<Peer>();
    P2POptions o;
    o.link = link;
    o.join = join;
    o.players = players;
    o.late_join = true;
    o.transport.timeout = 1.5;
    p->s = std::make_unique<P2PSession>(o);
    Peer* pp = p.get();
    p->s->set_step([pp](uint32_t, const std::vector<PlayerInput>& in) {
      if (pp->pos.size() < in.size()) pp->pos.resize(in.size());
      for (size_t i = 0; i < in.size(); ++i) if (in[i].active && !in[i].data.empty()) pp->pos[i] += int8_t(in[i].data[0]);
    });
    p->s->set_checksum([pp] { return pp->sum(); });
    p->s->set_state_io([pp] {
      std::vector<uint8_t> b;
      for (int32_t v : pp->pos) put_u32(b, uint32_t(v));
      return b;
    }, [pp](const std::vector<uint8_t>& b) {   // a game's loader must cope with whatever arrives; the session checks the snapshot's hash first
      pp->pos.assign(b.size() / 4, 0);
      for (size_t i = 0; i < pp->pos.size(); ++i) pp->pos[i] = int32_t(b[i * 4] | b[i * 4 + 1] << 8 | b[i * 4 + 2] << 16 | uint32_t(b[i * 4 + 3]) << 24);
    });
    p->s->on_start([pp](uint32_t, uint32_t players, uint64_t) { pp->pos.assign(players, 0); });
    return p;
  };

  std::vector<std::vector<uint8_t>> lobby;   // genuine lobby host -> peer traffic
  {
    SimNetwork net(31);
    auto host = make_peer(net.create(7300), "", 3);
    auto joiner = make_peer(net.create(7301), "10.0.0.1:7300", 0);
    Rogue rogue(net.create(7302));
    double now = 0;
    auto step = [&] {
      now += 1.0 / 60;
      net.advance(now);
      for (Peer* p : {host.get(), joiner.get()}) {
        const uint8_t in = uint8_t(p->s->slot() + 1);
        p->s->set_local_input(&in, 1);
        p->s->update(now);
      }
      rogue.pump(now);
      net.advance(now);
    };
    // the rogue takes the third slot like a genuine peer would (join, mesh connection to the joiner, ready), so the match starts with it in
    rogue.host.listen();
    rogue.host.connect(at(7300), now);
    for (int i = 0; i < 120 && !rogue.conn; ++i) step();
    CHECK(rogue.conn);
    rogue.send(Channel::Reliable, {1, 0, 0});   // hello: join
    uint8_t my_slot = 0;
    for (int i = 0; i < 120 && !my_slot; ++i) {
      step();
      for (auto& e : rogue.got) if (e.data.size() >= 3 && e.data[0] == 2) my_slot = e.data[1];
    }
    CHECK(my_slot == 2);
    const uint32_t to_joiner = rogue.host.connect(at(7301), now);
    for (int i = 0; i < 120 && std::find(rogue.peers.begin(), rogue.peers.end(), to_joiner) == rogue.peers.end(); ++i) step();
    rogue.send_to(to_joiner, Channel::Reliable, {1, 1, my_slot});   // hello: mesh
    for (int i = 0; i < 30; ++i) step();
    rogue.send(Channel::Reliable, {5});   // ready
    for (int i = 0; i < 240; ++i) step();
    for (auto& e : rogue.got) lobby.push_back(e.data);
    CHECK(lobby.size() > 5);
    const bool started = host->s->phase() == P2PSession::Phase::Running;

    Rng r{555};
    uint64_t sent = 0;
    for (int i = 0; i < 900; ++i) {
      for (int k = 0; k < 6; ++k, ++sent) {
        std::vector<uint8_t> m;
        switch (r.below(4)) {
          case 0: m = random_message(r, uint8_t(r.below(24))); break;
          case 1: m = random_message(r, 0, 40); break;                               // lockstep payloads
          default: m = mutate(lobby[r.below(uint32_t(lobby.size()))], r); break;
        }
        if (!rogue.peers.empty()) rogue.send_to(rogue.peers[r.below(uint32_t(rogue.peers.size()))], any_channel(r), m);
      }
      step();
      if (!rogue.conn) { rogue.host.connect(at(7300), now); rogue.send(Channel::Reliable, {1, 0, 0}); }
    }
    for (int i = 0; i < 120; ++i) step();
    CHECK(started && host->s->phase() == P2PSession::Phase::Running);   // a mere peer cannot end the host's match
    std::printf("p2p lobby host: %llu rogue messages (match %s), host %d joiner %d, frames %u/%u\n", (unsigned long long)sent,
                started ? "started" : "not started", int(host->s->phase()), int(joiner->s->phase()),
                host->s->lockstep() ? host->s->lockstep()->frame() : 0u, joiner->s->lockstep() ? joiner->s->lockstep()->frame() : 0u);
  }
  {
    SimNetwork net(41);
    Rogue lobby_host(net.create(7400));
    lobby_host.host.listen();
    std::unique_ptr<Peer> joiner;
    uint16_t port = 7401;
    double now = 0;
    Rng r{777};
    uint64_t sent = 0;
    uint32_t joiners = 0, failed = 0, lobbies = 0, running = 0, conn = 0;
    size_t replay = 0;
    int born = 0;
    for (int i = 0; i < 6000; ++i) {
      now += 1.0 / 60;
      net.advance(now);
      if (!joiner || joiner->s->phase() == P2PSession::Phase::Failed || joiner->s->phase() == P2PSession::Phase::Ended || i - born > 300) {
        if (joiner) failed += joiner->s->phase() == P2PSession::Phase::Failed;
        joiner = make_peer(net.create(port++), "10.0.0.1:7400", 0);   // a fresh joiner (garbage may rightly make one give up)
        ++joiners;
        born = i;
      }
      const uint8_t in = 1;
      joiner->s->set_local_input(&in, 1);
      joiner->s->update(now);
      lobbies += joiner->s->phase() == P2PSession::Phase::Lobby;
      running += joiner->s->phase() == P2PSession::Phase::Running;
      lobby_host.pump(now);
      if (lobby_host.conn != conn) { conn = lobby_host.conn; replay = 0; }
      if (conn) {
        // mostly the genuine conversation in order (to get each joiner into the lobby and the match), with mutated and random messages in between
        if (replay < lobby.size() && r.below(3)) { lobby_host.send(Channel::Reliable, lobby[replay++]); ++sent; }
        // every fourth joiner gets garbage from the start; the others first get far enough to be in the lobby or the match
        const bool early = joiners % 4 == 0;
        for (int k = 0; k < 2 && (early || replay >= std::min<size_t>(lobby.size(), 6)); ++k, ++sent) {
          std::vector<uint8_t> m = r.below(4) == 0 ? random_message(r, uint8_t(r.below(24))) : mutate(lobby[r.below(uint32_t(lobby.size()))], r);
          lobby_host.send(any_channel(r), m);
        }
      }
      net.advance(now);
    }
    CHECK(joiners > 1 && lobbies > 0 && running > 0);
    std::printf("p2p joiner: %llu rogue messages to %u joiners (%u gave up on bad data), %u steps in a lobby, %u in a match\n", (unsigned long long)sent, joiners, failed, lobbies, running);
  }

  std::puts("test_net_fuzz: ok");
  return 0;
}
