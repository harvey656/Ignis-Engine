// Lockstep testing in the editor: LockstepPlay (the document's world as peer 0, hidden peers with worlds and script runtimes of their own over a simulated network),
// the Simulation bridge, live network conditions, desync injection, a dropped peer, rollback, and the scene coming back after Stop.
#include <cstdio>
#include <cstring>

#include "check.h"
#include "editor/document.h"
#include "editor/lockstep_play.h"
#include "editor/simulation.h"
using namespace ignis;
using namespace ignis::editor;

static void run(LockstepPlay& lp, Simulation& sim, int frames, bool keys = false) {
  for (int i = 0; i < frames; ++i) {
    lp.update(1.0 / 60);
    IgnisInput in{};
    if (keys) in.key_down[IGNIS_KEY_D] = 1;
    sim.step(in, nullptr);
  }
}

int main() {
  const std::string plugin = IGNIS_TEST_LOCKSTEP_PLUGIN;
  Document d;
  d.new_project();
  Transform bt; bt.position[0] = 2; bt.position[1] = 1;
  const uint64_t marker = d.create_mesh_entity("Marker", Document::kBuiltinCube, 0, &bt);
  d.update();

  // no script: a clear error, not a crash
  {
    bool threw = false;
    try { LockstepPlay lp(d, LockstepPlayConfig{}, ""); } catch (const std::exception& e) { threw = std::string(e.what()).find("script") != std::string::npos; }
    CHECK(threw);
  }

  // four peers over a lossy network stay in step and agree
  {
    LockstepPlayConfig cfg;
    cfg.peers = 4; cfg.latency_ms = 30; cfg.jitter_ms = 4; cfg.loss_percent = 3; cfg.checksum_interval = 10;
    LockstepPlay lp(d, cfg, plugin);
    Simulation sim(d);
    sim.set_p2p(&lp.local());
    std::string err;
    CHECK(sim.start_script(plugin, &err));
    run(lp, sim, 420, true);
    const auto ps = lp.peers();
    CHECK(ps.size() == 4 && ps[0].local && ps[0].slot == 0);
    for (const auto& p : ps) {
      CHECK(p.phase == net::P2PSession::Phase::Running);
      CHECK(p.frame > 250 && p.checks > 10 && !p.desynced);
      CHECK(p.rtt > 0.04 && p.rtt < 0.3);
    }
    // corrupt one peer's next checksum: everybody reports the desync
    lp.corrupt_checksum(2);
    run(lp, sim, 120);
    const auto bad = lp.peers();
    for (const auto& p : bad) CHECK(p.desynced);
    // worse conditions show up in the statistics
    lp.set_conditions(150, 30, 10);
    run(lp, sim, 240);
    CHECK(lp.peers()[0].rtt > 0.15);
  }
  CHECK(d.world.get<Transform>(d.find(marker))->position[0] == 2.f);   // Stop: the scene is back

  // a dropped peer is removed everywhere and the rest carry on
  {
    LockstepPlayConfig cfg;
    cfg.peers = 3; cfg.latency_ms = 20; cfg.jitter_ms = 2; cfg.loss_percent = 0; cfg.checksum_interval = 10;
    LockstepPlay lp(d, cfg, plugin);
    Simulation sim(d);
    sim.set_p2p(&lp.local());
    std::string err;
    CHECK(sim.start_script(plugin, &err));
    run(lp, sim, 240);
    const uint32_t before = lp.peers()[0].frame;
    lp.drop(2);
    run(lp, sim, 600);
    const auto ps = lp.peers();
    CHECK(ps[0].frame > before + 200 && ps[1].frame > before + 200);
    CHECK(!ps[0].desynced && !ps[1].desynced);
    CHECK(ps[2].cut && ps[0].phase == net::P2PSession::Phase::Running);
    CHECK(!lp.local().alive(2));
  }

  // rollback: a high-latency match keeps its frame rate and still agrees
  {
    LockstepPlayConfig cfg;
    cfg.peers = 3; cfg.latency_ms = 90; cfg.jitter_ms = 10; cfg.loss_percent = 2; cfg.rollback = true; cfg.input_delay = 2; cfg.checksum_interval = 10;
    LockstepPlay lp(d, cfg, plugin);
    Simulation sim(d);
    sim.set_p2p(&lp.local());
    std::string err;
    CHECK(sim.start_script(plugin, &err));
    run(lp, sim, 600, true);
    const auto ps = lp.peers();
    for (const auto& p : ps) { CHECK(p.frame > 400 && !p.desynced && p.checks > 20); }
    CHECK(ps[0].rollbacks > 0 && ps[0].resimulated >= ps[0].rollbacks);
  }
  // a late joiner enters the running match with a snapshot and the three agree
  for (int rollback = 0; rollback < 2; ++rollback) {
    LockstepPlayConfig cfg;
    cfg.peers = 2; cfg.latency_ms = 25; cfg.jitter_ms = 3; cfg.loss_percent = 2; cfg.checksum_interval = 10; cfg.late_join = true; cfg.rollback = rollback != 0; cfg.input_delay = rollback ? 2 : 3;
    LockstepPlay lp(d, cfg, plugin);
    Simulation sim(d);
    sim.set_p2p(&lp.local());
    std::string err;
    CHECK(sim.start_script(plugin, &err));
    CHECK(!lp.add_late_joiner());   // not running yet
    run(lp, sim, 240, true);
    CHECK(lp.peers().size() == 2);
    CHECK(lp.add_late_joiner());
    run(lp, sim, 600, true);
    const auto ps = lp.peers();
    CHECK(ps.size() == 3);
    for (const auto& p : ps) { CHECK(p.phase == net::P2PSession::Phase::Running && !p.desynced && p.checks > 10); }
    CHECK(ps[2].frame > 300 && ps[0].frame > 600);
    CHECK(lp.add_late_joiner() && !lp.add_late_joiner());   // two spare slots, no more
  }
  std::puts("test_lockstep_editor: ok");
  return 0;
}
