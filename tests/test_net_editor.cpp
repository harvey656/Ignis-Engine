// Multiplayer testing in the editor: NetPlay (server on the document's world, virtual clients over a simulated network), the Simulation bridge, live network conditions,
// ghosts, a UDP host, and the scene coming back after Stop.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "editor/document.h"
#include "editor/net_play.h"
#include "editor/simulation.h"
using namespace ignis;
using namespace ignis::editor;

struct CountSink : LineSink {
  size_t lines = 0;
  void line(const float*, const float*, const float*, float) override { ++lines; }
};

int main() {
  Document d;
  d.new_project();
  Transform gt; gt.position[1] = -0.5f; gt.scale[0] = 20; gt.scale[1] = 1; gt.scale[2] = 20;
  const uint64_t ground = d.create_mesh_entity("Ground", Document::kBuiltinCube, 0, &gt);
  add_body_preset(d, ground, PhysicsPreset::StaticBox);
  Transform bt; bt.position[0] = 2; bt.position[1] = 4;
  const uint64_t crate = d.create_mesh_entity("Crate", Document::kBuiltinCube, 0, &bt);
  add_body_preset(d, crate, PhysicsPreset::DynamicBox);
  CHECK(d.add_component(crate, d.net_identity));
  Transform st; st.position[0] = -3; st.position[2] = 2;
  const uint64_t still = d.create_entity("Still", 0, &st);
  CHECK(d.add_component(still, d.net_identity));
  d.update();
  CHECK(d.world.get<net::NetIdentity>(d.find(crate))->priority == 1.f && d.world.get<net::NetIdentity>(d.find(crate))->net_id == 0);   // defaults; the server assigns ids

  {
    NetPlayConfig cfg;
    cfg.clients = 3; cfg.latency_ms = 30; cfg.jitter_ms = 4; cfg.loss_percent = 3;
    NetPlay np(d, cfg);
    Simulation sim(d);
    sim.set_net(&np.server());
    CHECK(np.client_count() == 3);
    for (int i = 0; i < 360; ++i) { np.update(1.0 / 60); sim.step(IgnisInput{}, nullptr); }
    const auto ci = np.clients();
    CHECK(ci.size() == 3);
    for (const auto& c : ci) {
      CHECK(c.connected && c.id != 0 && c.entities == 2 && c.snapshots > 50 && c.rtt > 0.05 && c.rtt < 0.35);
      CHECK(c.error < 0.02 && c.max_error < 0.02);   // the crate came to rest: every client has it where the server has it
      CHECK(c.bytes_in > 0);
    }
    const Entity ce = d.find(crate);
    CHECK(d.world.get<Transform>(ce)->position[1] < 1.0f);   // it fell
    CHECK(np.server_stats().clients == 3 && np.server_stats().entities == 2 && !np.bandwidth_history().empty());
    const auto g = np.ghosts(1);
    CHECK(g.size() == 2 && np.ghosts(9).empty());
    CountSink sink;
    const float col[4] = {1, 1, 1, 1};
    draw_net_ghosts(g, sink, col);
    CHECK(sink.lines == 24);
    // worse conditions show up in the statistics
    np.set_conditions(120, 40, 20);
    for (int i = 0; i < 300; ++i) { np.update(1.0 / 60); sim.step(IgnisInput{}, nullptr); }
    const auto bad = np.clients();
    CHECK(bad[0].rtt > 0.2 && bad[0].connected && bad[0].error < 0.02);
    // a moving entity lags behind the server by about interpolation delay + latency
    Entity se = d.find(still);
    for (int i = 0; i < 120; ++i) { d.world.get<Transform>(se)->position[0] += 0.05f; np.update(1.0 / 60); sim.step(IgnisInput{}, nullptr); }
    const auto moving = np.clients();
    CHECK(moving[0].max_error > 0.2 && moving[0].max_error < 4.0);
  }
  CHECK(d.world.get<Transform>(d.find(crate))->position[1] > 3.9f);   // Stop: the scene is back

  // a bad rules file is reported, not crashed on
  {
    NetPlayConfig cfg;
    cfg.rules_file = "/nonexistent/net.json";
    bool threw = false;
    try { NetPlay np(d, cfg); } catch (const std::exception& e) { threw = std::string(e.what()).find("net rules") != std::string::npos; }
    CHECK(threw);
  }
  // hosting on a real UDP port (an ephemeral one here): the server is up and has no virtual clients
  {
    NetPlayConfig cfg;
    cfg.host_udp = true; cfg.port = 0;
    NetPlay np(d, cfg);
    CHECK(np.client_count() == 0 && np.server().local_address().port != 0);
    np.update(0.016);
  }
  std::puts("test_net_editor: ok");
  return 0;
}
