// Lockstep: determinism toolkit (DetRng, Hasher, world_checksum) and LockstepSession over a lossy simulated mesh.
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>

#include "check.h"
#include "net/determinism.h"
#include "net/lockstep.h"
#include "net_rig.h"

using namespace ignis;
using namespace ignis::net;

// ---- a tiny deterministic game: each player moves along a line, and a shared RNG sprinkles pickups ----
struct Peer {
  Side side;
  uint32_t slot = 0;
  Link* link = nullptr;
  std::unique_ptr<Host> host;
  std::map<uint32_t, uint32_t> slot_of_conn, conn_of_slot;
  std::unique_ptr<LockstepSession> ls;
  std::vector<Entity> players;
  DetRng rng{1234};
  std::map<uint32_t, uint64_t> sums;      // every simulated frame
  uint32_t bug_at = ~0u;                  // nondeterminism injected at this frame (test of desync detection)
  std::vector<std::tuple<uint32_t, uint32_t, uint64_t, uint64_t>> desyncs;

  std::vector<uint8_t> save() {   // canonical state: per player x and hp, then the generator
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) { out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    for (Entity e : players) { put(&side.world.get<Transform>(e)->position[0], 4); put(&side.world.get<Game>(e)->hp, 4); }
    const uint64_t st = rng.state();
    put(&st, 8);
    return out;
  }
  void load(const std::vector<uint8_t>& in) {
    const uint8_t* p = in.data();
    for (Entity e : players) { std::memcpy(&side.world.get<Transform>(e)->position[0], p, 4); p += 4; std::memcpy(&side.world.get<Game>(e)->hp, p, 4); p += 4; }
    uint64_t st;
    std::memcpy(&st, p, 8);
    rng.set_state(st);
  }
  uint64_t checksum() { return world_checksum(side.world, side.schema, {side.transform, side.game}); }
  void step(uint32_t frame, const std::vector<PlayerInput>& in) {
    for (size_t p = 0; p < in.size(); ++p) {
      Transform* t = side.world.get<Transform>(players[p]);
      if (in[p].active && !in[p].data.empty()) t->position[0] += float(int8_t(in[p].data[0])) * 0.25f;
      Game* g = side.world.get<Game>(players[p]);
      if (in[p].active) g->hp += rng.below(7);          // everyone draws from the same stream, in the same order
      else g->hp = 0;
    }
    if (frame == bug_at) { Game* g = side.world.get<Game>(players[0]); g->hp += 1; }   // only this peer
    sums[frame] = checksum();
  }
};

struct Mesh {
  SimNetwork net;
  std::vector<std::unique_ptr<Peer>> peers;
  double now = 0;
  Mesh(uint32_t n, const LockstepConfig& base, uint32_t seed = 7) : net(seed) {
    for (uint32_t i = 0; i < n; ++i) {
      auto p = std::make_unique<Peer>();
      p->slot = i;
      p->link = net.create(uint16_t(8000 + i));
      Config hc;
      hc.timeout = 30;
      p->host = std::make_unique<Host>(p->link, hc);
      p->host->listen();
      peers.push_back(std::move(p));
    }
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t j = i + 1; j < n; ++j) {
        Address a;
        Address::parse("10.0.0.1:" + std::to_string(8000 + j), 0, &a);
        peers[i]->host->connect(a, 0);
      }
    for (uint32_t i = 0; i < n; ++i) {
      Peer& p = *peers[i];
      for (uint32_t k = 0; k < n; ++k) {
        Entity e = p.side.world.create();
        p.side.world.add(e, Transform{});
        p.side.world.add(e, Game{});
        p.players.push_back(e);
      }
      LockstepConfig c = base;
      c.players = n;
      c.local = i;
      Peer* pp = &p;
      p.ls = std::make_unique<LockstepSession>(c, [pp](uint32_t slot, bool reliable, const uint8_t* d, size_t n2) {
        auto it = pp->conn_of_slot.find(slot);
        if (it != pp->conn_of_slot.end()) pp->host->send(it->second, reliable ? Channel::Reliable : Channel::Unreliable, d, n2);
      });
      p.ls->set_step([pp](uint32_t f, const std::vector<PlayerInput>& in) { pp->step(f, in); });
      p.ls->set_checksum([pp] { return pp->checksum(); });
      p.ls->set_state_io([pp] { return pp->save(); }, [pp](const std::vector<uint8_t>& b) { pp->load(b); });
      p.ls->on_desync([pp](uint32_t f, uint32_t who, uint64_t l, uint64_t r) { pp->desyncs.emplace_back(f, who, l, r); });
    }
  }
  // Slots are discovered from the address a connection came from / went to (port 8000 + slot).
  void learn(Peer& p, uint32_t conn) {
    const uint32_t slot = p.host->address_of(conn).port - 8000;
    p.slot_of_conn[conn] = slot;
    p.conn_of_slot[slot] = conn;
  }
  bool all_connected() {
    for (auto& p : peers) if (p->host->connections().size() != peers.size() - 1) return false;
    return true;
  }
  void tick(double dt = 1.0 / 60) {
    now += dt;
    net.advance(now);
    for (auto& pp : peers) {
      Peer& p = *pp;
      p.host->update(now);
      Event e;
      while (p.host->poll(&e)) {
        if (e.type == Event::Type::Connected) learn(p, e.conn);
        else if (e.type == Event::Type::Message) {
          auto it = p.slot_of_conn.find(e.conn);
          if (it != p.slot_of_conn.end()) p.ls->on_message(it->second, e.data.data(), e.data.size());
        }
      }
      if (all_connected()) {
        const uint8_t in = uint8_t(int8_t((p.ls->frame() / 20 + p.slot) % 3 - 1));   // wander left / still / right
        p.ls->set_local_input(&in, 1);
        p.ls->update(now);
      }
    }
    net.advance(now);
  }
  void run(double seconds) { for (double t = 0; t < seconds; t += 1.0 / 60) tick(); }
};

static bool agree(Mesh& m, uint32_t below = ~0u) {   // every frame two peers both simulated (below `below`) has the same checksum
  for (size_t a = 0; a < m.peers.size(); ++a)
    for (size_t b = a + 1; b < m.peers.size(); ++b)
      for (auto& [f, s] : m.peers[a]->sums) {
        if (f >= below) break;
        auto it = m.peers[b]->sums.find(f);
        if (it != m.peers[b]->sums.end() && it->second != s) return false;
      }
  return true;
}

int main() {
  // ---- DetRng: the PCG32 reference sequence (seed 42, stream 54) ----
  {
    DetRng r(42, 54);
    const uint32_t want[] = {0xa15c02b7u, 0x7b47f409u, 0xba1d3330u, 0x83d2f293u, 0xbfa4784bu, 0xcbed606eu};
    for (uint32_t w : want) CHECK(r.next() == w);
    DetRng a(9), b(9);
    for (int i = 0; i < 1000; ++i) CHECK(a.next() == b.next());
    DetRng c(5);
    int hist[6] = {};
    for (int i = 0; i < 6000; ++i) { uint32_t v = c.below(6); CHECK(v < 6); ++hist[v]; float f = c.next01(); CHECK(f >= 0 && f < 1); int32_t q = c.range(-3, 3); CHECK(q >= -3 && q <= 3); }
    for (int h : hist) CHECK(h > 800 && h < 1200);
    DetRng d(77);
    d.next(); d.next();
    const uint64_t st = d.state();
    const uint32_t n1 = d.next();
    d.set_state(st);
    CHECK(d.next() == n1);
  }

  // ---- Hasher: canonical floats ----
  {
    Hasher a, b, c;
    a.f32(0.0f); b.f32(-0.0f); c.f32(1.0f);
    CHECK(a.digest() == b.digest() && a.digest() != c.digest());
    Hasher n1, n2;
    n1.f32(std::nanf("1")); n2.f32(-std::nanf("2"));
    CHECK(n1.digest() == n2.digest());
    Hasher x, y;
    x.u32(1); x.u32(2); y.u32(2); y.u32(1);
    CHECK(x.digest() != y.digest());
  }

  // ---- world_checksum: independent of creation order and padding, sensitive to values ----
  {
    Side a, b;
    Entity ea = a.world.create(), ea2 = a.world.create();
    a.world.add(ea, Transform{}); a.world.add(ea, Game{});
    a.world.add(ea2, Game{});
    Entity eb = b.world.create(), eb2 = b.world.create();
    b.world.add(eb2, Game{});
    b.world.add(eb, Game{}); b.world.add(eb, Transform{});   // different archetype order
    const std::vector<ComponentId> comps = {a.transform, a.game};
    CHECK(world_checksum(a.world, a.schema, comps) == world_checksum(b.world, b.schema, comps));
    a.world.get<Game>(ea)->hp = 5;
    CHECK(world_checksum(a.world, a.schema, comps) != world_checksum(b.world, b.schema, comps));
    a.world.get<Game>(ea)->hp = 100;
    CHECK(world_checksum(a.world, a.schema, comps) == world_checksum(b.world, b.schema, comps));
    std::memset(a.world.get<Game>(ea)->name + 3, 'z', 4);   // bytes after the terminator are not state
    CHECK(world_checksum(a.world, a.schema, comps) == world_checksum(b.world, b.schema, comps));
    a.world.get<Transform>(ea)->position[1] = -0.0f;         // -0 == +0
    CHECK(world_checksum(a.world, a.schema, comps) == world_checksum(b.world, b.schema, comps));
    a.world.get<Transform>(ea)->position[1] = 0.5f;
    CHECK(world_checksum(a.world, a.schema, comps) != world_checksum(b.world, b.schema, comps));
    int n = 0;
    std::string why;
    CHECK(check_repeatable([&] { return uint64_t(7); }, &why));
    CHECK(!check_repeatable([&] { return uint64_t(n++); }, &why) && !why.empty());
  }

  // ---- two peers, clean network: stay in step, same checksums every frame ----
  {
    LockstepConfig c;
    c.checksum_interval = 10;
    Mesh m(2, c);
    m.net.conditions().latency = 0.03;
    m.run(6);
    CHECK(m.all_connected());
    for (auto& p : m.peers) { CHECK(p->ls->frame() > 250); CHECK(!p->ls->stats().desynced); CHECK(p->ls->stats().checks > 20); CHECK(p->desyncs.empty()); }
    CHECK(agree(m));
    const uint32_t d = m.peers[0]->ls->frame() > m.peers[1]->ls->frame() ? m.peers[0]->ls->frame() - m.peers[1]->ls->frame() : m.peers[1]->ls->frame() - m.peers[0]->ls->frame();
    CHECK(d <= 8);
    std::printf("lockstep 2 peers: frames %u / %u\n", m.peers[0]->ls->frame(), m.peers[1]->ls->frame());
  }

  // ---- four peers over a nasty network: loss, jitter, duplicates, reordering ----
  {
    LockstepConfig c;
    c.checksum_interval = 5;
    c.input_delay = 6;
    Mesh m(4, c, 11);
    m.net.conditions().latency = 0.04;
    m.net.conditions().jitter = 0.02;
    m.net.conditions().loss = 0.15;
    m.net.conditions().duplicate = 0.05;
    m.net.conditions().reorder = 0.1;
    m.run(20);
    uint32_t lo = ~0u, hi = 0;
    for (auto& p : m.peers) {
      const uint32_t f = p->ls->frame();
      lo = std::min(lo, f); hi = std::max(hi, f);
      CHECK(!p->ls->stats().desynced);
      CHECK(p->desyncs.empty());
      CHECK(p->ls->stats().checks > 40);
    }
    CHECK(lo > 400);
    CHECK(hi - lo < 40);
    CHECK(agree(m));
    std::printf("lockstep 4 peers, 15%% loss: frames %u..%u, stalls %u\n", lo, hi, m.peers[0]->ls->stats().frames_stalled);
  }

  // ---- a peer that drifts is caught ----
  {
    LockstepConfig c;
    c.checksum_interval = 10;
    Mesh m(3, c, 3);
    m.peers[1]->bug_at = 100;
    m.run(8);
    for (auto& p : m.peers) CHECK(p->ls->stats().desynced);
    CHECK(!m.peers[1]->desyncs.empty());
    for (auto& p : m.peers) {
      const auto& [f, who, l, r] = p->desyncs.front();
      CHECK(f >= 100 && f <= 110);
      CHECK(l != r);
      if (p->slot == 1) CHECK(who != 1); else CHECK(who == 1);
      CHECK(p->ls->stats().desync_frame == f);
    }
    // The two healthy peers still agree with each other.
    int ok = 0;
    for (auto& [f, s] : m.peers[0]->sums) { auto it = m.peers[2]->sums.find(f); if (it != m.peers[2]->sums.end()) { CHECK(it->second == s); ++ok; } }
    CHECK(ok > 100);
  }

  // ---- a peer goes quiet for a while: the others stall, then everyone catches up ----
  {
    LockstepConfig c;
    c.checksum_interval = 10;
    Mesh m(3, c, 5);
    m.run(3);
    const uint32_t before = m.peers[0]->ls->frame();
    // Cut peer 2 off in both directions for 2 s.
    for (uint32_t other = 0; other < 2; ++other) {
      Address a2, ao;
      Address::parse("10.0.0.1:8002", 0, &a2);
      Address::parse("10.0.0.1:" + std::to_string(8000 + other), 0, &ao);
      m.net.conditions(a2, ao).loss = 1.0;
      m.net.conditions(ao, a2).loss = 1.0;
    }
    m.run(2);
    CHECK(m.peers[0]->ls->frame() - before < 20);   // stalled almost at once
    CHECK(m.peers[0]->ls->stats().frames_stalled > 30);
    CHECK(m.peers[0]->ls->stats().slowest == 2);
    for (uint32_t other = 0; other < 2; ++other) {
      Address a2, ao;
      Address::parse("10.0.0.1:8002", 0, &a2);
      Address::parse("10.0.0.1:" + std::to_string(8000 + other), 0, &ao);
      m.net.conditions(a2, ao).loss = 0.0;
      m.net.conditions(ao, a2).loss = 0.0;
    }
    m.run(4);
    for (auto& p : m.peers) { CHECK(!p->ls->stats().desynced); CHECK(p->ls->frame() > before + 100); CHECK(p->ls->stats().stall_seconds < 0.5); }
    CHECK(agree(m));
  }

  // ---- a player leaves: from the agreed frame on, they are inactive everywhere and the rest carry on ----
  {
    LockstepConfig c;
    c.checksum_interval = 10;
    Mesh m(3, c, 9);
    m.run(2);
    // Survivors agree on the first frame of the leaver's input that any of them lacks.
    const uint32_t leave = std::min(m.peers[0]->ls->received_until(2), m.peers[1]->ls->received_until(2));
    CHECK(leave >= m.peers[0]->ls->frame() && leave >= m.peers[1]->ls->frame());
    for (uint32_t i = 0; i < 2; ++i) CHECK(m.peers[i]->ls->remove_player(2, leave));
    CHECK(!m.peers[0]->ls->remove_player(0, leave));         // not yourself
    for (uint32_t i = 0; i < 2; ++i) CHECK(m.peers[i]->ls->active(2, leave - 1) && !m.peers[i]->ls->active(2, leave));
    // Peer 2 stops talking entirely (hard cut).
    for (uint32_t other = 0; other < 2; ++other) {
      Address a2, ao;
      Address::parse("10.0.0.1:8002", 0, &a2);
      Address::parse("10.0.0.1:" + std::to_string(8000 + other), 0, &ao);
      m.net.conditions(a2, ao).loss = 1.0;
      m.net.conditions(ao, a2).loss = 1.0;
    }
    m.run(4);
    for (uint32_t i = 0; i < 2; ++i) { CHECK(m.peers[i]->ls->frame() > leave + 100); CHECK(!m.peers[i]->ls->stats().desynced); }
    CHECK(!m.peers[0]->ls->remove_player(1, 0));   // already simulated
    for (auto& [f, s] : m.peers[0]->sums) { auto it = m.peers[1]->sums.find(f); if (it != m.peers[1]->sums.end()) CHECK(it->second == s); }
    // Dead player's state froze at hp 0 on both survivors.
    CHECK(m.peers[0]->side.world.get<Game>(m.peers[0]->players[2])->hp == 0);
  }

  // ---- rollback: slow links do not stall the simulation, mispredictions are replayed, peers still agree on every confirmed frame ----
  {
    LockstepConfig c;
    c.rollback = true;
    c.max_rollback = 12;
    c.input_delay = 1;
    c.checksum_interval = 10;
    Mesh m(3, c, 21);
    m.net.conditions().latency = 0.1;      // 6 frames each way, far more than the input delay
    m.net.conditions().jitter = 0.02;
    m.net.conditions().loss = 0.05;
    m.run(15);
    uint32_t confirmed_min = ~0u;
    for (auto& p : m.peers) {
      const LockstepStats st = p->ls->stats();
      CHECK(!st.desynced);
      CHECK(p->desyncs.empty());
      CHECK(st.rollbacks > 5 && st.resimulated >= st.rollbacks);
      CHECK(st.checks > 30);
      CHECK(p->ls->frame() > 800);                 // 15 s at 60 Hz minus start-up: no 6-frame stall per frame
      CHECK(st.confirmed + 40 > p->ls->frame());
      confirmed_min = std::min(confirmed_min, st.confirmed);
    }
    CHECK(agree(m, confirmed_min));
    std::printf("rollback 3 peers, 100 ms: frame %u, rollbacks %llu, resimulated %llu\n", m.peers[0]->ls->frame(), (unsigned long long)m.peers[0]->ls->stats().rollbacks, (unsigned long long)m.peers[0]->ls->stats().resimulated);
  }
  {   // the same game without rollback is slowed by the delay it cannot hide
    LockstepConfig c;
    c.input_delay = 1;
    Mesh m(3, c, 21);
    m.net.conditions().latency = 0.1;
    m.run(15);
    CHECK(m.peers[0]->ls->frame() < 700);
  }
  {   // a nondeterministic step is still caught under rollback, and a leaver can be removed in the past
    LockstepConfig c;
    c.rollback = true;
    c.checksum_interval = 10;
    Mesh m(2, c, 4);
    m.peers[1]->bug_at = 150;
    m.net.conditions().latency = 0.05;
    m.run(8);
    for (auto& p : m.peers) CHECK(p->ls->stats().desynced);
    CHECK(m.peers[0]->ls->stats().desync_frame >= 150 && m.peers[0]->ls->stats().desync_frame <= 160);
  }
  {
    LockstepConfig c;
    c.rollback = true;
    c.max_rollback = 10;
    c.checksum_interval = 10;
    Mesh m(3, c, 8);
    m.net.conditions().latency = 0.06;
    m.run(3);
    // The agreement protocol: freeze the leaver, take the highest position anyone reached, relay what the others lack, remove at that frame.
    const uint32_t n0 = m.peers[0]->ls->freeze_player(2), n1 = m.peers[1]->ls->freeze_player(2);
    const uint32_t at = std::max(n0, n1);
    CHECK(at > 0);
    LockstepSession& rich = n0 >= n1 ? *m.peers[0]->ls : *m.peers[1]->ls;
    LockstepSession& poor = n0 >= n1 ? *m.peers[1]->ls : *m.peers[0]->ls;
    CHECK(poor.provide_inputs(2, std::min(n0, n1), rich.inputs_range(2, std::min(n0, n1), at)));
    CHECK(poor.received_until(2) >= at);
    CHECK(m.peers[0]->ls->remove_player(2, at) && m.peers[1]->ls->remove_player(2, at));
    for (uint32_t other = 0; other < 2; ++other) {
      Address a2, ao;
      Address::parse("10.0.0.1:8002", 0, &a2);
      Address::parse("10.0.0.1:" + std::to_string(8000 + other), 0, &ao);
      m.net.conditions(a2, ao).loss = 1.0;
      m.net.conditions(ao, a2).loss = 1.0;
    }
    m.run(4);
    for (uint32_t i = 0; i < 2; ++i) CHECK(!m.peers[i]->ls->stats().desynced && m.peers[i]->ls->frame() > 250);
  }

  // ---- garbage in: never crashes, never advances state ----
  {
    LockstepConfig c;
    LockstepSession ls(c, [](uint32_t, bool, const uint8_t*, size_t) {});
    uint32_t seed = 99;
    auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    for (int i = 0; i < 20000; ++i) {
      uint8_t buf[80];
      const size_t n = rnd() % 80;
      for (size_t k = 0; k < n; ++k) buf[k] = uint8_t(rnd());
      if (n && (i & 1)) buf[0] = uint8_t(1 + (rnd() & 1));
      ls.on_message(rnd() % 4, buf, n);
    }
    CHECK(ls.stats().rejected > 1000);
    CHECK(!ls.on_message(0, nullptr, 0));   // own slot / empty
  }

  // ---- a start message that marks every slot absent, ours included (forged, or corrupt): we stay in our own match and nothing spins ----
  {
    for (const uint32_t start : {0u, 4000000000u})
    for (const bool rollback : {false, true}) {
      LockstepConfig c;
      c.players = 3; c.local = 1; c.absent = ~0u; c.start_frame = start; c.rollback = rollback;
      uint32_t steps = 0;
      LockstepSession ls(c, [](uint32_t, bool, const uint8_t*, size_t) {});
      ls.set_step([&](uint32_t, const std::vector<PlayerInput>&) { ++steps; });
      for (int i = 1; i <= 60; ++i) ls.update(i / 60.0);
      CHECK(steps > 40);   // alone in the match: it runs on our input
    }
  }

  std::printf("lockstep ok\n");
  return 0;
}
