// Multiplayer through the script host ABI (IgnisHost::net_*): offline refusal, replicate / ids / owner, RPC, stats, clients, prediction hooks, kick.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "net/p2p.h"
#include "net/session.h"
#include "script/script_host.h"
#include "script/script_runtime.h"
using namespace ignis;

struct Peer {
  IgnisWorld* cworld;
  IgnisCore core{};
  SceneSchema schema;
  SceneAssets assets;
  HostState hs;
  IgnisHost host{};
  Peer() {
    cworld = ignis_world_create();
    ignis_world_register_core(cworld, &core);
    net::register_net_components(cpp_world(cworld), schema);
    schema.add<Transform>(cpp_world(cworld), "Transform", {{"position", FieldType::F32, offsetof(Transform, position), 3}, {"rotation", FieldType::F32, offsetof(Transform, rotation), 4}, {"scale", FieldType::F32, offsetof(Transform, scale), 3}});
    hs.assets = &assets;
    hs.cworld = cworld;
    fill_host(host, hs);
  }
  World& world() { return cpp_world(cworld); }
  ~Peer() { ignis_world_destroy(cworld); }
  Peer(const Peer&) = delete;
  Peer& operator=(const Peer&) = delete;
};

int main() {
  Peer sp, cp;
  CHECK(sp.host.size >= offsetof(IgnisHost, net_kick) + sizeof(void*));
  IgnisEntity none{~0u, 0};
  IgnisNetStats st{};
  // offline: everything refuses, nothing crashes
  CHECK(sp.host.net_mode(sp.host.user) == 0 && sp.host.net_stats(sp.host.user, &st) == 0 && sp.host.net_client_id(sp.host.user) == 0);
  CHECK(sp.host.net_replicate(sp.host.user, none, 0) != IGNIS_OK && sp.host.net_id_of(sp.host.user, none) == 0 && sp.host.net_entity(sp.host.user, 1).index == ~0u);
  CHECK(sp.host.net_rpc(sp.host.user, "x", nullptr, 0, 0, 1) != IGNIS_OK && sp.host.net_clients(sp.host.user, nullptr, 0) == 0);
  CHECK(sp.host.net_enable_prediction(sp.host.user) != IGNIS_OK && sp.host.net_input(sp.host.user, nullptr, 0, 0.f) == 0 && sp.host.net_kick(sp.host.user, 1) != IGNIS_OK);

  net::SimNetwork net(4);
  net.conditions().latency = 0.02;
  net::Rules rules = net::default_rules();
  rules.predict("Transform");
  net::SessionOptions so, co;
  so.mode = net::SessionOptions::Mode::Server;
  so.address = ":7000";
  so.link = net.create(7000);
  so.rules = rules;
  co.mode = net::SessionOptions::Mode::Client;
  co.address = "10.0.0.1:7000";
  co.link = net.create(7001);
  co.rules = rules;
  net::NetSession server(sp.world(), sp.schema, so), client(cp.world(), cp.schema, co);
  CHECK(server.ok() && client.ok());
  ScriptRuntime srt(sp.cworld, sp.host), crt(cp.cworld, cp.host);   // no plugin loaded: the callbacks into it are no-ops
  host_bridge_net(sp.hs, server, srt);
  host_bridge_net(cp.hs, client, crt);

  double now = 0;
  auto run = [&](double s) { for (double t = 0; t < s; t += 1.0 / 60) { now += 1.0 / 60; net.advance(now); server.update(now); client.update(now); net.advance(now); } };
  run(1.0);
  CHECK(sp.host.net_mode(sp.host.user) == 1 && cp.host.net_mode(cp.host.user) == 2);
  const uint32_t me = cp.host.net_client_id(cp.host.user);
  CHECK(me != 0 && sp.host.net_client_id(sp.host.user) == 0);
  uint32_t ids[4] = {};
  CHECK(sp.host.net_clients(sp.host.user, ids, 4) == 1 && ids[0] == me && cp.host.net_clients(cp.host.user, ids, 4) == 0);

  // replicate: the server marks an entity, the client sees it with the same id and owner
  Transform t;
  t.position[0] = 3;
  Entity ent = sp.world().create(t);
  const IgnisEntity se{ent.index, ent.generation};
  CHECK(sp.host.net_replicate(sp.host.user, se, me) == IGNIS_OK && sp.host.net_owner(sp.host.user, se) == me);
  CHECK(cp.host.net_replicate(cp.host.user, se, 0) != IGNIS_OK);   // clients cannot
  run(1.0);
  const uint32_t nid = sp.host.net_id_of(sp.host.user, se);
  CHECK(nid != 0);
  const IgnisEntity ce = cp.host.net_entity(cp.host.user, nid);
  CHECK(ce.index != ~0u && cp.host.net_id_of(cp.host.user, ce) == nid && cp.host.net_owner(cp.host.user, ce) == me);
  CHECK(std::fabs(cp.world().get<Transform>(Entity{ce.index, ce.generation})->position[0] - 3.f) < 0.01f);
  CHECK(sp.host.net_entity(sp.host.user, 9999).index == ~0u);

  // RPC: client -> server through the ABI, observed by a native handler on the server; the other direction needs a plugin to observe, so only the result is checked
  std::string got;
  uint32_t from = 0;
  server.on_rpc("report", [&](uint32_t f, const uint8_t* d, size_t n) { from = f; got.assign((const char*)d, n); });
  CHECK(cp.host.net_rpc(cp.host.user, "report", (const uint8_t*)"abc", 3, 0, 1) == IGNIS_OK);
  CHECK(sp.host.net_rpc_on(sp.host.user, "ping") == IGNIS_OK && cp.host.net_rpc_on(cp.host.user, "pong") == IGNIS_OK && cp.host.net_rpc_on(cp.host.user, "") != IGNIS_OK);
  CHECK(sp.host.net_rpc(sp.host.user, "pong", (const uint8_t*)"x", 1, me, 1) == IGNIS_OK && sp.host.net_rpc(sp.host.user, "pong", nullptr, 5, 0, 1) != IGNIS_OK);
  run(0.5);
  CHECK(got == "abc" && from == me);

  // stats
  CHECK(cp.host.net_stats(cp.host.user, &st) == 1 && st.mode == 2 && st.connected == 1 && st.client_id == me && st.entities == 1 && st.rtt > 0.02f);
  CHECK(sp.host.net_stats(sp.host.user, &st) == 1 && st.mode == 1 && st.clients == 1 && st.entities == 1);

  // prediction hooks: accepted on both sides once; the client's input is applied through the (here: absent) plugin and sent
  CHECK(sp.host.net_enable_prediction(sp.host.user) == IGNIS_OK && cp.host.net_enable_prediction(cp.host.user) == IGNIS_OK);
  const uint8_t in[8] = {};
  CHECK(cp.host.net_input(cp.host.user, in, 8, 0.016f) == 1 && cp.host.net_input(cp.host.user, in, 8, 0.016f) == 2);
  CHECK(cp.host.net_input(cp.host.user, in, 300, 0.016f) == 0);
  CHECK(sp.host.net_input(sp.host.user, in, 8, 0.016f) == 0);   // the server has no client prediction

  // kick
  CHECK(sp.host.net_kick(sp.host.user, 9999) != IGNIS_OK && sp.host.net_kick(sp.host.user, me) == IGNIS_OK);
  run(0.5);
  CHECK(sp.host.net_clients(sp.host.user, ids, 4) == 0);

  // ---- peer-to-peer lockstep through the ABI (no plugin: the step / checksum callbacks are no-ops, the session itself runs) ----
  {
    Peer ph, pj;
    IgnisP2PStats ps{};
    IgnisP2PPeer pp{};
    CHECK(ph.host.size >= offsetof(IgnisHost, p2p_start) + sizeof(void*));
    CHECK(ph.host.p2p_stats(ph.host.user, &ps) == 0 && ph.host.p2p_input(ph.host.user, (const uint8_t*)"a", 1) != IGNIS_OK && ph.host.p2p_leave(ph.host.user) != IGNIS_OK);
    CHECK(ph.host.p2p_start(ph.host.user) != IGNIS_OK && ph.host.p2p_peer(ph.host.user, 0, &pp) == 0);
    net::SimNetwork n2(5);
    n2.conditions().latency = 0.02;
    net::P2POptions ho, jo;
    ho.listen = ":8000"; ho.players = 2; ho.auto_start = false; ho.link = n2.create(8000);
    ho.lockstep.checksum_interval = 10;
    jo.join = "10.0.0.1:8000"; jo.link = n2.create(8001);
    net::P2PSession hs2(ho), js2(jo);
    ScriptRuntime r1(ph.cworld, ph.host), r2(pj.cworld, pj.host);
    host_bridge_p2p(ph.hs, hs2, r1);
    host_bridge_p2p(pj.hs, js2, r2);
    double now = 0;
    auto run = [&](double sec) { for (double t = 0; t < sec; t += 1.0 / 60) { now += 1.0 / 60; n2.advance(now); hs2.update(now); js2.update(now); n2.advance(now); } };
    run(1.5);
    CHECK(ph.host.p2p_stats(ph.host.user, &ps) == 1 && ps.phase == 2 && ps.joined == 2 && ps.players == 2 && ps.slot == 0);
    CHECK(pj.host.p2p_stats(pj.host.user, &ps) == 1 && ps.phase == 2 && ps.slot == 1);
    CHECK(ph.host.p2p_start(ph.host.user) == IGNIS_OK);
    const uint8_t in[2] = {1, 2};
    CHECK(ph.host.p2p_input(ph.host.user, in, 2) == IGNIS_OK && pj.host.p2p_input(pj.host.user, in, 1) == IGNIS_OK);
    uint8_t big[65] = {};
    CHECK(ph.host.p2p_input(ph.host.user, big, 65) != IGNIS_OK);
    run(2);
    IgnisP2PStats hst{}, jst{};
    CHECK(ph.host.p2p_stats(ph.host.user, &hst) == 1 && pj.host.p2p_stats(pj.host.user, &jst) == 1);
    CHECK(hst.phase == 3 && jst.phase == 3 && hst.frame > 40 && jst.frame > 40 && hst.seed == jst.seed && hst.seed != 0 && !hst.desynced && !jst.desynced);
    CHECK(ph.host.p2p_peer(ph.host.user, 1, &pp) == 1 && pp.alive == 1 && pp.connected == 1 && pp.rtt > 0.02f);
    CHECK(ph.host.p2p_peer(ph.host.user, 0, &pp) == 1 && pp.alive == 1 && pp.connected == 0 && ph.host.p2p_peer(ph.host.user, 7, &pp) == 0);
    // the world checksum covers the named components and ignores unknown names
    const char* names[] = {"Transform", "NoSuchComponent"};
    const uint64_t c1 = ph.host.p2p_world_checksum(ph.host.user, names, 2), c2 = pj.host.p2p_world_checksum(pj.host.user, names, 2);
    CHECK(c1 == c2 && c1 != 0 && ph.host.p2p_world_checksum(ph.host.user, nullptr, 0) == 0);
    {
      ph.world().each<Transform>([&](Entity, Transform& t) { t.position[0] += 1.f; });
      CHECK(ph.host.p2p_world_checksum(ph.host.user, names, 2) != c2);
    }
    // leaving: our own phase ends, the other side removes us
    CHECK(pj.host.p2p_leave(pj.host.user) == IGNIS_OK);
    run(3);
    CHECK(pj.host.p2p_stats(pj.host.user, &jst) == 1 && jst.phase == 4);
    CHECK(ph.host.p2p_stats(ph.host.user, &hst) == 1 && hst.phase == 3 && ph.host.p2p_peer(ph.host.user, 1, &pp) == 1 && pp.alive == 0);
  }
  std::puts("test_net_host: ok");
  return 0;
}
