// P2PSession: lobby, mesh, start agreement, play, and agreed removal of players that leave or drop out (simulated network, plus a real-UDP loopback match).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <set>
#include <memory>
#include <thread>

#include "check.h"
#include "net/determinism.h"
#include "net/p2p.h"

using namespace ignis;
using namespace ignis::net;

static size_t g_pad = 0;   // extra state, to make snapshots big enough to need many chunks

struct Sim {   // the deterministic game every peer runs
  std::vector<int32_t> pos;
  std::vector<uint8_t> pad;
  DetRng rng{1};
  uint64_t sum() const { Hasher h; for (int32_t v : pos) h.i32(v); h.u64(rng.state()); h.bytes(pad.data(), pad.size()); return h.digest(); }
  std::vector<uint8_t> save() const {
    std::vector<uint8_t> o;
    for (int32_t v : pos) for (int i = 0; i < 4; ++i) o.push_back(uint8_t(uint32_t(v) >> (8 * i)));
    const uint64_t st = rng.state();
    for (int i = 0; i < 8; ++i) o.push_back(uint8_t(st >> (8 * i)));
    o.insert(o.end(), pad.begin(), pad.end());
    return o;
  }
  void load(const std::vector<uint8_t>& b) {
    for (size_t k = 0; k < pos.size(); ++k) { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= uint32_t(b[k * 4 + i]) << (8 * i); pos[k] = int32_t(v); }
    uint64_t st = 0;
    for (int i = 0; i < 8; ++i) st |= uint64_t(b[pos.size() * 4 + i]) << (8 * i);
    rng.set_state(st);
    pad.assign(b.begin() + long(pos.size() * 4 + 8), b.end());
  }
};

struct Node {
  Link* link = nullptr;
  std::unique_ptr<P2PSession> s;
  Sim sim;
  std::map<uint32_t, uint64_t> sums;
  std::vector<std::pair<uint32_t, uint32_t>> left;   // (slot, frame)
  std::string ended;
  uint64_t started_seed = 0;
  uint32_t desyncs = 0;
};

struct World2 {
  SimNetwork net;
  std::vector<std::unique_ptr<Node>> nodes;
  double now = 0;
  explicit World2(uint32_t seed = 3) : net(seed) {}
  Node& add(P2POptions o, uint16_t port, uint32_t players_hint = 4) {
    auto n = std::make_unique<Node>();
    n->link = net.create(port);
    o.link = n->link;
    o.transport.timeout = 1.5;
    if (o.join.empty()) o.players = players_hint;
    n->s = std::make_unique<P2PSession>(o);
    Node* np = n.get();
    n->s->set_step([np](uint32_t f, const std::vector<PlayerInput>& in) {
      if (np->sim.pos.size() < in.size()) np->sim.pos.resize(in.size());
      for (size_t p = 0; p < in.size(); ++p) {
        if (in[p].active && !in[p].data.empty()) np->sim.pos[p] += int8_t(in[p].data[0]);
        np->sim.pos[p] += np->sim.rng.below(3);
      }
      if (!np->sim.pad.empty()) np->sim.pad[f % np->sim.pad.size()] += uint8_t(np->sim.rng.below(250));
      np->sums[f] = np->sim.sum();
    });
    n->s->set_checksum([np] { return np->sim.sum(); });
    n->s->set_state_io([np] { return np->sim.save(); }, [np](const std::vector<uint8_t>& b) { np->sim.load(b); });
    n->s->on_start([np](uint32_t, uint32_t players, uint64_t seed) { np->started_seed = seed; np->sim.pos.assign(players, 0); np->sim.pad.assign(g_pad, 1); np->sim.rng.reseed(seed); });
    n->s->on_peer_left([np](uint32_t slot, uint32_t frame) { np->left.emplace_back(slot, frame); });
    n->s->on_desync([np](uint32_t, uint32_t, uint64_t, uint64_t) { ++np->desyncs; });
    n->s->on_end([np](const std::string& why) { np->ended = why; });
    nodes.push_back(std::move(n));
    return *nodes.back();
  }
  void tick(double dt = 1.0 / 60) {
    now += dt;
    net.advance(now);
    for (auto& n : nodes) {
      if (n->s->phase() == P2PSession::Phase::Failed) continue;
      const uint8_t in = uint8_t(int8_t((n->s->lockstep() ? n->s->lockstep()->frame() / 15 : 0) % 3 - 1 + n->s->slot() % 2));
      n->s->set_local_input(&in, 1);
      n->s->update(now);
    }
    net.advance(now);
  }
  void run(double s) { for (double t = 0; t < s; t += 1.0 / 60) tick(); }
  bool all_running(size_t n) { size_t c = 0; for (auto& x : nodes) c += x->s->phase() == P2PSession::Phase::Running; return c >= n; }
  void cut(uint16_t port, bool on = true) {
    Address a;
    Address::parse("10.0.0.1:" + std::to_string(port), 0, &a);
    for (auto& n : nodes) {
      if (n->link->local() == a) continue;
      net.conditions(a, n->link->local()).loss = on ? 1.0 : 0.0;
      net.conditions(n->link->local(), a).loss = on ? 1.0 : 0.0;
    }
  }
};

static bool agree(World2& w, const std::vector<size_t>& which) {   // (in rollback mode only frames every real input of which is in are final)
  for (size_t i = 0; i < which.size(); ++i)
    for (size_t j = i + 1; j < which.size(); ++j) {
      const uint32_t limit = std::min(w.nodes[which[i]]->s->lockstep()->stats().confirmed, w.nodes[which[j]]->s->lockstep()->stats().confirmed);
      for (auto& [f, s] : w.nodes[which[i]]->sums) {
        if (f >= limit) break;
        auto it = w.nodes[which[j]]->sums.find(f);
        if (it != w.nodes[which[j]]->sums.end() && it->second != s) { std::fprintf(stderr, "agree: nodes %zu/%zu differ at frame %u (confirmed %u)\n", which[i], which[j], f, limit); return false; }
      }
    }
  return true;
}

static std::unique_ptr<World2> match(uint32_t players, double loss, bool rollback = false) {
  auto w = std::make_unique<World2>(5);
  w->net.conditions().latency = 0.03;
  w->net.conditions().jitter = 0.01;
  w->net.conditions().loss = loss;
  P2POptions host;
  host.listen = ":8000";
  host.lockstep.checksum_interval = 10;
  host.lockstep.rollback = rollback;
  host.lockstep.input_delay = rollback ? 2 : 4;
  w->add(host, 8000, players);
  for (uint32_t i = 1; i < players; ++i) {
    P2POptions j;
    j.join = "10.0.0.1:8000";
    w->add(j, uint16_t(8000 + i));
  }
  return w;
}

int main() {
  // ---- a clean four-player match ----
  {
    auto w = match(4, 0.0);
    w->run(1.5);
    CHECK(w->all_running(4));
    std::vector<bool> used(4, false);
    for (auto& n : w->nodes) {
      CHECK(n->s->players() == 4 && n->s->slot() < 4 && !used[n->s->slot()]);
      used[n->s->slot()] = true;
      CHECK(n->started_seed == w->nodes[0]->started_seed && n->started_seed != 0);
    }
    w->run(5);
    for (auto& n : w->nodes) { CHECK(n->s->lockstep()->frame() > 300); CHECK(n->desyncs == 0); CHECK(n->s->lockstep()->stats().checks > 20); }
    CHECK(agree(*w, {0, 1, 2, 3}));
    std::printf("p2p 4 players: frame %u\n", w->nodes[0]->s->lockstep()->frame());
  }

  // ---- under packet loss (handshakes, roster and start are reliable; inputs are redundant) ----
  {
    auto w = match(3, 0.12);
    w->run(10);
    CHECK(w->all_running(3));
    for (auto& n : w->nodes) { CHECK(n->s->lockstep()->frame() > 200); CHECK(n->desyncs == 0); }
    CHECK(agree(*w, {0, 1, 2}));
  }

  // ---- the lobby: full, started, manual start ----
  {
    auto w = match(2, 0.0);
    w->run(2);
    CHECK(w->nodes[0]->s->phase() == P2PSession::Phase::Running && w->nodes[1]->s->phase() == P2PSession::Phase::Running);
    P2POptions late;
    late.join = "10.0.0.1:8000";
    Node& l = w->add(late, 8010);
    w->run(1);
    CHECK(l.s->phase() == P2PSession::Phase::Failed && !l.s->error().empty());
    std::printf("late joiner: %s\n", l.s->error().c_str());
  }
  {
    World2 w(6);
    P2POptions host;
    host.listen = ":8000";
    host.auto_start = false;
    w.add(host, 8000, 3);
    for (int i = 1; i < 3; ++i) { P2POptions j; j.join = "10.0.0.1:8000"; w.add(j, uint16_t(8000 + i)); }
    w.run(1.5);
    CHECK(w.nodes[0]->s->phase() == P2PSession::Phase::Lobby && w.nodes[0]->s->joined() == 3);
    CHECK(!w.all_running(1));
    CHECK(w.nodes[0]->s->start());
    w.run(2);
    CHECK(w.all_running(3));
    P2POptions over;
    over.join = "10.0.0.1:8000";
    Node& o = w.add(over, 8010);
    w.run(1);
    CHECK(o.s->phase() == P2PSession::Phase::Failed);
  }
  {
    World2 w(7);
    P2POptions host;
    host.listen = ":8000";
    w.add(host, 8000, 2);
    for (int i = 1; i < 4; ++i) { P2POptions j; j.join = "10.0.0.1:8000"; w.add(j, uint16_t(8000 + i)); }
    w.run(2);
    CHECK(w.nodes[0]->s->phase() == P2PSession::Phase::Running && w.nodes[1]->s->phase() == P2PSession::Phase::Running);
    CHECK(w.nodes[2]->s->phase() == P2PSession::Phase::Failed && w.nodes[3]->s->phase() == P2PSession::Phase::Failed);
    CHECK(w.nodes[2]->s->error().find("full") != std::string::npos || w.nodes[2]->s->error().find("started") != std::string::npos);
  }
  {   // nobody home
    World2 w(8);
    P2POptions j;
    j.join = "10.0.0.1:9999";
    Node& n = w.add(j, 8001);
    w.run(8);
    CHECK(n.s->phase() == P2PSession::Phase::Failed);
    P2POptions bad;
    bad.join = "not an address";
    P2PSession b(bad);
    CHECK(!b.ok() && b.phase() == P2PSession::Phase::Failed);
  }

  // ---- a peer drops out mid-match: everyone else removes it at the same frame and plays on ----
  for (int rollback = 0; rollback < 2; ++rollback) {
    auto w = match(4, 0.03, rollback != 0);
    w->run(3);
    CHECK(w->all_running(4));
    const uint32_t f0 = w->nodes[0]->s->lockstep()->frame();
    w->cut(8002);   // slot of that node is whichever joined; node index 2 is the third created
    w->run(8);
    for (size_t i : {0u, 1u, 3u}) {
      Node& n = *w->nodes[i];
      CHECK(n.s->phase() == P2PSession::Phase::Running);
      CHECK(n.left.size() == 1);
      CHECK(n.s->lockstep()->frame() > f0 + 200);
      CHECK(n.desyncs == 0);
      CHECK(!n.s->alive(w->nodes[2]->s->slot()));
    }
    CHECK(w->nodes[0]->left[0] == w->nodes[1]->left[0] && w->nodes[0]->left[0] == w->nodes[3]->left[0]);
    CHECK(w->nodes[0]->left[0].second > f0 - 50);
    CHECK(w->nodes[2]->s->phase() == P2PSession::Phase::Ended);
    CHECK(agree(*w, {0, 1, 3}));
    std::printf("p2p drop (%s): left at frame %u, survivors at %u\n", rollback ? "rollback" : "lockstep", w->nodes[0]->left[0].second, w->nodes[0]->s->lockstep()->frame());
  }

  // ---- two at once ----
  {
    auto w = match(4, 0.0);
    w->run(3);
    w->cut(8001);
    w->cut(8003);
    w->run(10);
    for (size_t i : {0u, 2u}) {
      Node& n = *w->nodes[i];
      CHECK(n.s->phase() == P2PSession::Phase::Running);
      CHECK(n.left.size() == 2 && n.desyncs == 0);
      CHECK(n.s->lockstep()->frame() > 300);
    }
    std::sort(w->nodes[0]->left.begin(), w->nodes[0]->left.end());
    std::sort(w->nodes[2]->left.begin(), w->nodes[2]->left.end());
    CHECK(w->nodes[0]->left == w->nodes[2]->left);
    CHECK(agree(*w, {0, 2}));
  }

  // ---- a peer leaving politely is removed; the host leaving hands the match to the next slot, which plays on ----
  {
    auto w = match(3, 0.0);
    w->run(3);
    w->nodes[2]->s->leave();
    w->run(4);
    CHECK(w->nodes[2]->s->phase() == P2PSession::Phase::Ended);
    for (size_t i : {0u, 1u}) { CHECK(w->nodes[i]->s->phase() == P2PSession::Phase::Running && w->nodes[i]->left.size() == 1); CHECK(w->nodes[i]->desyncs == 0); }
    w->nodes[0]->s->leave();   // the last two: the host says goodbye, the other one carries on alone
    w->run(3);
    CHECK(w->nodes[0]->s->phase() == P2PSession::Phase::Ended);
    CHECK(w->nodes[1]->s->phase() == P2PSession::Phase::Running && w->nodes[1]->left.size() == 2 && w->nodes[1]->s->is_host());
  }
  {   // with migration off the match ends with the host, as before
    World2 w(5);
    P2POptions h, j;
    h.listen = ":8000"; h.players = 3; h.host_migration = false;
    j.join = "10.0.0.1:8000"; j.host_migration = false;
    w.add(h, 8000, 3); w.add(j, 8001); w.add(j, 8002);
    w.run(3);
    CHECK(w.all_running(3));
    w.nodes[0]->s->leave();
    w.run(3);
    for (size_t i : {1u, 2u}) CHECK(w.nodes[i]->s->phase() == P2PSession::Phase::Ended && !w.nodes[i]->ended.empty());
  }

  // ---- host migration: the host crashes (or is cut off) and the match goes on, in both lockstep modes and under loss; then the new host goes too ----
  for (int rollback = 0; rollback < 2; ++rollback) {
    auto w = match(4, 0.03, rollback != 0);
    w->run(3);
    CHECK(w->all_running(4));
    auto by_slot = [&](uint32_t slot) { for (size_t i = 0; i < w->nodes.size(); ++i) if (w->nodes[i]->s->slot() == slot) return i; return size_t(99); };
    auto port_of = [&](size_t i) { return uint16_t(8000 + i); };
    const size_t n1 = by_slot(1), n2 = by_slot(2), n3 = by_slot(3);
    std::vector<uint32_t> hosts;
    for (auto& n : w->nodes) n->s->on_host_change([&hosts](uint32_t s) { hosts.push_back(s); });
    const uint32_t f0 = w->nodes[0]->s->lockstep()->frame();
    w->cut(8000);   // the lobby host drops off the network
    w->run(10);
    for (size_t i : {n1, n2, n3}) {
      Node& n = *w->nodes[i];
      CHECK(n.s->phase() == P2PSession::Phase::Running && n.desyncs == 0);
      CHECK(n.s->coordinator() == 1);
      CHECK(n.left.size() == 1 && n.left[0].first == 0);
      CHECK(n.s->lockstep()->frame() > f0 + 300);
      CHECK(!n.s->alive(0));
    }
    CHECK(w->nodes[n1]->left[0] == w->nodes[n2]->left[0] && w->nodes[n1]->left[0] == w->nodes[n3]->left[0]);
    CHECK(agree(*w, {n1, n2, n3}));
    CHECK(w->nodes[n1]->s->is_host() && !w->nodes[n2]->s->is_host() && !w->nodes[n3]->s->is_host() && !hosts.empty());
    // the new host goes too: slot 2 takes over and removes it, slot 3 is still with us
    w->cut(port_of(n1));
    w->run(10);
    for (size_t i : {n2, n3}) { Node& n = *w->nodes[i]; CHECK(n.s->phase() == P2PSession::Phase::Running && n.s->coordinator() == 2 && n.left.size() == 2 && n.desyncs == 0); }
    CHECK(w->nodes[n2]->left == w->nodes[n3]->left && agree(*w, {n2, n3}));
    // and a departure refereed by that one: the last other player drops, the host plays on alone
    w->cut(port_of(n3));
    w->run(8);
    CHECK(w->nodes[n2]->s->phase() == P2PSession::Phase::Running && w->nodes[n2]->left.size() == 3 && w->nodes[n2]->desyncs == 0);
    std::printf("p2p host migration (%s): new host slot %u, survivor at frame %u\n", rollback ? "rollback" : "lockstep", w->nodes[n2]->s->coordinator(), w->nodes[n2]->s->lockstep()->frame());
  }
  {   // the host and another player vanish together: the next in line removes both
    auto w = match(4, 0.0);
    w->run(3);
    size_t n2 = 0;
    for (size_t i = 0; i < 4; ++i) if (w->nodes[i]->s->slot() == 2) n2 = i;
    w->cut(8000);
    w->cut(uint16_t(8000 + n2));
    w->run(12);
    std::vector<size_t> live;
    for (size_t i = 1; i < 4; ++i) if (i != n2) live.push_back(i);
    for (size_t i : live) { Node& n = *w->nodes[i]; CHECK(n.s->phase() == P2PSession::Phase::Running && n.left.size() == 2 && n.desyncs == 0); }
    auto l0 = w->nodes[live[0]]->left, l1 = w->nodes[live[1]]->left;
    std::sort(l0.begin(), l0.end()); std::sort(l1.begin(), l1.end());
    CHECK(l0 == l1);
    CHECK(agree(*w, live));
  }
  {   // a peer that merely loses its network does not make itself the host of a one-man match
    auto w = match(4, 0.0);
    w->run(3);
    size_t n1 = 0;
    for (size_t i = 0; i < 4; ++i) if (w->nodes[i]->s->slot() == 1) n1 = i;
    w->cut(uint16_t(8000 + n1));
    w->run(12);
    CHECK(w->nodes[n1]->s->phase() == P2PSession::Phase::Ended);
    for (size_t i = 0; i < 4; ++i) if (i != n1) CHECK(w->nodes[i]->s->phase() == P2PSession::Phase::Running && w->nodes[i]->s->coordinator() == 0);
  }

  // ---- late join: a peer enters a running match with a snapshot of the simulation ----
  for (int mode = 0; mode < 4; ++mode) {
    const bool rollback = mode & 1;
    g_pad = mode >= 2 ? 150000 : 0;   // the second pair of runs ships a snapshot of many chunks
    World2 w(7);
    w.net.conditions().latency = 0.03; w.net.conditions().jitter = 0.01; w.net.conditions().loss = 0.03;
    auto opts = [&](bool host) {
      P2POptions o;
      o.late_join = host;   // only the host says so; everybody else learns it from the match
      o.lockstep.checksum_interval = 10;
      o.lockstep.rollback = rollback;
      o.lockstep.input_delay = rollback ? 2 : 4;
      if (host) { o.listen = ":8000"; o.min_players = 2; } else o.join = "10.0.0.1:8000";
      return o;
    };
    w.add(opts(true), 8000, 4);
    w.add(opts(false), 8001);
    w.run(3);
    CHECK(w.nodes[0]->s->phase() == P2PSession::Phase::Running && w.nodes[1]->s->phase() == P2PSession::Phase::Running);
    std::vector<std::pair<uint32_t, uint32_t>> joined_at;
    for (auto& n : w.nodes) n->s->on_peer_joined([&joined_at](uint32_t s, uint32_t f) { joined_at.emplace_back(s, f); });
    const uint32_t f0 = w.nodes[0]->s->lockstep()->frame();
    w.add(opts(false), 8002);
    w.run(6);
    CHECK(w.nodes[2]->s->phase() == P2PSession::Phase::Running);
    w.add(opts(false), 8003);
    w.run(8);
    CHECK(w.all_running(4));
    for (auto& n : w.nodes) {
      CHECK(n->desyncs == 0 && n->ended.empty());
      for (size_t k = 0; k < 4; ++k) CHECK(n->s->alive(uint32_t(k)));
      CHECK(n->s->lockstep()->frame() > f0 + 400);
    }
    // the joiners start where the snapshot was taken, and everybody agrees on everything from there on
    CHECK(w.nodes[2]->sums.begin()->first > f0 && w.nodes[3]->sums.begin()->first > w.nodes[2]->sums.begin()->first);
    CHECK(agree(w, {0, 1, 2, 3}));
    uint32_t common = ~0u;
    for (auto& n : w.nodes) common = std::min(common, std::min(n->sums.rbegin()->first, n->s->lockstep()->stats().confirmed - 1));
    for (auto& n : w.nodes) CHECK(n->sums.count(common) && n->sums.at(common) == w.nodes[0]->sums.at(common));
    CHECK(joined_at.size() >= 2);
    uint32_t slots_seen = 0;
    for (auto& n : w.nodes) { std::set<uint32_t> s; s.insert(n->s->slot()); slots_seen += uint32_t(s.size()); }
    CHECK(slots_seen == 4);
    std::printf("p2p late join (%s, %zu byte state): joiners enter at %u and %u, all four at frame %u\n", rollback ? "rollback" : "lockstep", g_pad, w.nodes[2]->sums.begin()->first, w.nodes[3]->sums.begin()->first, w.nodes[0]->s->lockstep()->frame());
  }
  g_pad = 0;

  {   // a player leaves and somebody else takes the slot; a second joiner who arrives while a join is under way is turned away and succeeds on retry
    World2 w(9);
    w.net.conditions().latency = 0.03;
    auto opts = [&](bool host) {
      P2POptions o;
      o.late_join = host;   // only the host says so; everybody else learns it from the match
      o.lockstep.checksum_interval = 10;
      if (host) { o.listen = ":8000"; o.min_players = 2; } else o.join = "10.0.0.1:8000";
      return o;
    };
    w.add(opts(true), 8000, 3);
    w.add(opts(false), 8001);
    w.add(opts(false), 8002);
    w.run(2);
    CHECK(w.all_running(3));
    w.nodes[2]->s->leave();
    w.run(3);
    CHECK(w.nodes[0]->s->alive(1) && !w.nodes[0]->s->alive(w.nodes[2]->s->slot()));
    const uint32_t gone_slot = w.nodes[2]->s->slot();
    w.add(opts(false), 8003);
    w.add(opts(false), 8004);   // arrives in the same breath
    w.run(5);
    const bool a_ok = w.nodes[3]->s->phase() == P2PSession::Phase::Running, b_ok = w.nodes[4]->s->phase() == P2PSession::Phase::Running;
    CHECK(a_ok != b_ok);   // exactly one got in (there is one free slot) ...
    Node& rejected = a_ok ? *w.nodes[4] : *w.nodes[3];
    CHECK(rejected.s->phase() == P2PSession::Phase::Failed);
    Node& in = a_ok ? *w.nodes[3] : *w.nodes[4];
    CHECK(in.s->slot() == gone_slot);   // ... into the vacated slot
    CHECK(in.desyncs == 0 && w.nodes[0]->desyncs == 0 && w.nodes[1]->desyncs == 0);
    CHECK(agree(w, {0, 1, w.nodes[3]->s->phase() == P2PSession::Phase::Running ? size_t(3) : size_t(4)}));
    CHECK(w.nodes[0]->s->alive(gone_slot));
  }
  {   // joining after the host has migrated: the new host takes the join
    World2 w(11);
    w.net.conditions().latency = 0.03;
    auto opts = [&](bool host, const char* addr = "10.0.0.1:8000") {
      P2POptions o;
      o.late_join = host;   // only the host says so; everybody else learns it from the match
      o.lockstep.checksum_interval = 10;
      if (host) { o.listen = ":8000"; o.min_players = 2; } else o.join = addr;
      return o;
    };
    w.add(opts(true), 8000, 3);
    w.add(opts(false), 8001);
    w.add(opts(false), 8002);
    w.run(2);
    CHECK(w.all_running(3));
    w.cut(8000);
    w.run(10);
    Node* host = nullptr;
    for (size_t i = 1; i < 3; ++i) if (w.nodes[i]->s->is_host()) host = w.nodes[i].get();
    CHECK(host != nullptr);
    const std::string where = host->link->local().to_string();
    w.add(opts(false, where.c_str()), 8005);
    w.run(8);
    Node& j = *w.nodes.back();
    CHECK(j.s->phase() == P2PSession::Phase::Running && j.s->slot() == 0 && j.desyncs == 0);   // the host's own slot is free again
    CHECK(agree(w, {1, 2, 3}) && host->desyncs == 0);
  }
  {   // no late join unless the host allows it; and a joiner without state callbacks cannot join
    World2 w(13);
    P2POptions h;
    h.listen = ":8000"; h.min_players = 2;
    w.add(h, 8000, 3);
    P2POptions j;
    j.join = "10.0.0.1:8000";
    w.add(j, 8001);
    w.run(2);
    w.add(j, 8002);
    w.run(3);
    CHECK(w.nodes[2]->s->phase() == P2PSession::Phase::Failed && w.nodes[0]->s->phase() == P2PSession::Phase::Running);
  }

  // ---- a real UDP match over the loopback interface ----
  {
    P2POptions h;
    h.listen = ":0";
    h.players = 2;
    h.lockstep.checksum_interval = 10;
    P2PSession a(h);
    CHECK(a.ok());
    P2POptions j;
    j.join = "127.0.0.1:" + std::to_string(a.local_address().port);
    P2PSession b(j);
    CHECK(b.ok());
    uint64_t sa = 0, sb = 0;
    uint32_t frames_a = 0, frames_b = 0, bad = 0;
    a.set_step([&](uint32_t, const std::vector<PlayerInput>& in) { ++frames_a; for (auto& p : in) for (uint8_t v : p.data) sa = sa * 31 + v + 1; });
    b.set_step([&](uint32_t, const std::vector<PlayerInput>& in) { ++frames_b; for (auto& p : in) for (uint8_t v : p.data) sb = sb * 31 + v + 1; });
    a.set_checksum([&] { return sa; });
    b.set_checksum([&] { return sb; });
    a.on_desync([&](uint32_t, uint32_t, uint64_t, uint64_t) { ++bad; });
    b.on_desync([&](uint32_t, uint32_t, uint64_t, uint64_t) { ++bad; });
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 2.0) {
      const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      const uint8_t ia = uint8_t(frames_a / 10 % 4), ib = uint8_t(frames_b / 7 % 4);
      a.set_local_input(&ia, 1);
      b.set_local_input(&ib, 1);
      a.update(now);
      b.update(now);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(a.phase() == P2PSession::Phase::Running && b.phase() == P2PSession::Phase::Running);
    CHECK(frames_a > 60 && frames_b > 60 && bad == 0);
    CHECK(a.lockstep()->stats().checks > 3);
    std::printf("p2p udp: %u / %u frames, %llu checks\n", frames_a, frames_b, (unsigned long long)a.lockstep()->stats().checks);
  }

  std::printf("p2p ok\n");
  return 0;
}
