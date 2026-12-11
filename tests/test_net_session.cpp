// NetSession: rules from JSON, a server and a client session over the simulated network and over real UDP sockets on the loopback interface.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "check.h"
#include "net/session.h"
#include "net_rig.h"

static const char* kRules = R"({
  "format": "ignis-net", "tick_rate": 30, "interp_delay": 0.08, "max_bytes_per_second": 0,
  "components": [
    { "name": "Transform", "predicted": true, "fields": { "position": { "quant": 0.01, "interp": "linear" }, "rotation": { "interp": "slerp" } } },
    { "name": "Game", "all_fields": false, "fields": { "hp": {} } }
  ]
})";

static bool bad(const char* text) {
  try { rules_from_json(json::Value::parse(text)); } catch (const std::exception&) { return true; }
  return false;
}

int main() {
  // ---- rules ----
  {
    Rules r = rules_from_json(json::Value::parse(kRules));
    CHECK(r.tick_rate == 30 && std::fabs(r.interp_delay - 0.08) < 1e-9 && r.components.size() == 2);
    CHECK(r.components[0].predicted && r.components[0].fields.size() == 2 && r.components[0].fields[0].quant == 0.01f && r.components[0].fields[1].interp == Interp::Slerp);
    CHECK(!r.components[1].all_fields && r.components[1].fields[0].field == "hp");
    CHECK(bad("[]") && bad(R"({"format":"other","components":[]})") && bad(R"({"tick_rate":0,"components":[]})") && bad(R"({})") &&
          bad(R"({"components":[{"fields":{}}]})") && bad(R"({"components":[{"name":"T","fields":{"p":{"interp":"cubic"}}}]})") &&
          bad(R"({"components":[{"name":"T","fields":{"p":{"quant":-1}}}]})"));
    CHECK(default_rules().components.size() == 1);
  }

  // ---- sessions over the simulated network ----
  {
    Side sw, cw;
    SimNetwork net(2);
    net.conditions().latency = 0.03; net.conditions().loss = 0.05;
    SessionOptions so;
    so.mode = SessionOptions::Mode::Server;
    so.address = ":7000";
    so.link = net.create(7000);
    so.rules = rules_from_json(json::Value::parse(kRules));
    NetSession server(sw.world, sw.schema, so);
    SessionOptions co;
    co.mode = SessionOptions::Mode::Client;
    co.address = "10.0.0.1:7000";
    co.link = net.create(7001);
    co.rules = so.rules;
    NetSession client(cw.world, cw.schema, co);
    CHECK(server.ok() && client.ok() && server.is_server() && !client.is_server());
    std::string got;
    server.on_rpc("chat", [&](uint32_t, const uint8_t* d, size_t n) { got.assign((const char*)d, n); });
    std::string back;
    client.on_rpc("hello", [&](uint32_t, const uint8_t* d, size_t n) { back.assign((const char*)d, n); });
    Entity e = spawn(sw, 1, 2, 3);
    Game g;
    g.hp = 42; g.small = 9;
    sw.world.add(e, g);
    double now = 0;
    for (int i = 0; i < 180; ++i) { now += 1.0 / 60; net.advance(now); server.update(now); client.update(now); net.advance(now); }
    CHECK(client.connected() && client.client_id() != 0);
    CHECK(cw.world.entity_count() == 1);
    CHECK(client.call("chat", (const uint8_t*)"hi", 2));
    CHECK(server.call("hello", (const uint8_t*)"yo", 2, client.client_id()));
    for (int i = 0; i < 60; ++i) { now += 1.0 / 60; net.advance(now); server.update(now); client.update(now); net.advance(now); }
    CHECK(got == "hi" && back == "yo");
    Entity m = client.client()->entity_of(server.server()->net_id_of(e));
    CHECK(m.valid() && cw.world.get<Game>(m)->hp == 42 && cw.world.get<Game>(m)->small == 0);   // 'small' is not replicated in these rules
    const SessionStats ss = server.stats(), cs = client.stats();
    CHECK(ss.clients == 1 && ss.entities == 1 && cs.connected && cs.rtt > 0.03 && cs.entities == 1);
    // a session whose rules name something the schema does not have reports it instead of crashing
    Side other;
    SessionOptions bad_opt = so;
    bad_opt.rules.replicate("Nope");
    bad_opt.link = net.create(7002);
    NetSession broken(other.world, other.schema, bad_opt);
    CHECK(!broken.ok() && broken.error().find("Nope") != std::string::npos);
    broken.update(1.0);   // harmless
    SessionOptions bad_addr = co;
    bad_addr.address = "not an address";
    bad_addr.link = net.create(7003);
    NetSession broken2(other.world, other.schema, bad_addr);
    CHECK(!broken2.ok());
  }

  // ---- the same over real sockets on the loopback interface ----
  {
    Side sw, cw;
    SessionOptions so;
    so.mode = SessionOptions::Mode::Server;
    so.address = ":0";
    so.rules = rules_from_json(json::Value::parse(kRules));
    NetSession server(sw.world, sw.schema, so);
    if (!server.ok()) {
      std::printf("test_net_session: sockets unavailable (%s), skipping the UDP part\n", server.error().c_str());
    } else {
      SessionOptions co;
      co.mode = SessionOptions::Mode::Client;
      co.address = "127.0.0.1:" + std::to_string(server.local_address().port);
      co.rules = so.rules;
      NetSession client(cw.world, cw.schema, co);
      CHECK(client.ok());
      spawn(sw, 5, 0, 0);
      const auto t0 = std::chrono::steady_clock::now();
      bool done = false;
      while (!done && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)) {
        const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        server.update(now);
        client.update(now);
        done = client.connected() && cw.world.entity_count() == 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      CHECK(done);
    }
  }

  std::puts("test_net_session: ok");
  return 0;
}
