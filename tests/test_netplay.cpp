// Gameplay networking on top of replication: RPCs, client-side prediction with reconciliation, server-side input handling (speed limit), lag compensation.
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <cstring>

#include "check.h"
#include "net/lagcomp.h"
#include "net/prediction.h"
#include "net/rpc.h"
#include "net_rig.h"

static Rules play_rules() {
  Rules r;
  r.replicate("Transform", {{"position", 0.01f, Interp::Linear}, {"rotation", 0.f, Interp::Slerp}}).predict("Transform");
  r.tick_rate = 20;
  return r;
}

// Walk: input = (dx, dz) in -1..1, 5 units / s, and a wall at |x| = 20.
static void walk(World& w, Entity e, const uint8_t* in, size_t n, float dt) {
  if (n < 8) return;
  float d[2];
  std::memcpy(d, in, 8);
  Transform* t = w.get<Transform>(e);
  if (!t) return;
  t->position[0] = std::clamp(t->position[0] + d[0] * 5.f * dt, -20.f, 20.f);
  t->position[2] += d[1] * 5.f * dt;
}
static std::vector<uint8_t> input(float dx, float dz) {
  std::vector<uint8_t> b(8);
  const float d[2] = {dx, dz};
  std::memcpy(b.data(), d, 8);
  return b;
}

int main() {
  // ---- RPC ----
  {
    Rig rig(play_rules());
    ServerRpc srpc(rig.server);
    auto& c = rig.add_client();
    ClientRpc crpc(*c.rc);
    std::vector<std::string> got_s, got_c;
    uint32_t from = 0;
    srpc.on("hello", [&](uint32_t conn, const uint8_t* d, size_t n) { from = conn; got_s.emplace_back((const char*)d, n); });
    crpc.on("pong", [&](const uint8_t* d, size_t n) { got_c.emplace_back((const char*)d, n); });
    rig.run(0.5);
    CHECK(crpc.call("hello", (const uint8_t*)"abc", 3));
    CHECK(crpc.call("nobody-listens", (const uint8_t*)"x", 1));
    rig.run(0.3);
    CHECK(got_s.size() == 1 && got_s[0] == "abc" && from == c.rc->client_id() && srpc.dropped_unknown == 1);
    CHECK(srpc.call(from, "pong", (const uint8_t*)"zz", 2) && srpc.call(from, "unregistered", (const uint8_t*)"q", 1));
    srpc.call_all("pong", (const uint8_t*)"all", 3, Channel::Unreliable);
    rig.run(0.3);
    std::sort(got_c.begin(), got_c.end());
    CHECK(got_c.size() == 2 && got_c[0] == "all" && got_c[1] == "zz" && crpc.dropped_unknown == 1);
    // flood: a client cannot make the server run more than its budget
    srpc.max_calls_per_second = 50;
    got_s.clear();
    for (int i = 0; i < 400; ++i) crpc.call("hello", (const uint8_t*)"f", 1);
    rig.run(0.5);
    CHECK(got_s.size() < 120 && got_s.size() > 20 && srpc.dropped_rate > 200);
    // big payloads fragment on the reliable channel
    std::vector<uint8_t> big(20000, 7);
    got_s.clear();
    CHECK(crpc.call("hello", big));
    rig.run(1.0);
    CHECK(got_s.size() >= 1 && got_s.back().size() == 20000);
  }

  // ---- prediction: responsive, converges, survives loss and a server-side push ----
  {
    Rig rig(play_rules(), 3);
    rig.net.conditions().latency = 0.06; rig.net.conditions().jitter = 0.01; rig.net.conditions().loss = 0.1;
    auto& c = rig.add_client();
    for (int i = 0; i < 600 && !c.rc->welcomed(); ++i) rig.step();
    const uint32_t me = c.rc->client_id();
    CHECK(me != 0);
    Entity player = spawn(rig.sw, 0, 0, 0, me);
    PredictionServer ps(rig.server, walk);
    PredictionClient pc(*c.rc, walk);
    rig.before_server = [&](double now) { ps.update(now); };
    rig.before_clients = [&](double, double dt) { pc.update(dt); };
    rig.run(1.0);
    Entity mine = c.rc->owned_entity();
    CHECK(mine.valid());
    // the very first frame of input already moves the local entity
    const float x0 = c.side.world.get<Transform>(mine)->position[0];
    CHECK(pc.submit(input(1, 0), 1.f / 60) != 0);
    CHECK(c.side.world.get<Transform>(mine)->position[0] > x0 + 0.05f);
    float max_gap = 0;
    for (int i = 0; i < 180; ++i) {   // 3 s walking right
      pc.submit(input(1, 0), 1.f / 60);
      rig.step();
      max_gap = std::max(max_gap, std::fabs(c.side.world.get<Transform>(mine)->position[0] - rig.sw.world.get<Transform>(player)->position[0]));
    }
    CHECK(max_gap > 0.3f);   // the server is behind by about the round trip (that is the point of prediction)
    CHECK(pc.stats().reconciled > 20 && pc.stats().replayed > 20);
    CHECK(pc.stats().corrections <= 3);   // nothing mispredicted: no visible corrections
    rig.run(2.0);
    const float sx = rig.sw.world.get<Transform>(player)->position[0], cx = c.side.world.get<Transform>(mine)->position[0];
    CHECK(sx > 14.f && std::fabs(sx - cx) < 0.02f);
    CHECK(ps.last_processed(me) == pc.stats().submitted);
    // hit the wall: both sides clamp the same way
    for (int i = 0; i < 180; ++i) { pc.submit(input(1, 0), 1.f / 60); rig.step(); }
    rig.run(1.0);
    CHECK(std::fabs(rig.sw.world.get<Transform>(player)->position[0] - 20.f) < 0.02f && std::fabs(c.side.world.get<Transform>(mine)->position[0] - 20.f) < 0.02f);
    // the server moves the player (knock-back): the client is corrected, the correction is smoothed
    const uint64_t corr = pc.stats().corrections;
    rig.sw.world.get<Transform>(player)->position[0] -= 1.5f;
    float max_off = 0;
    for (int i = 0; i < 90; ++i) {
      pc.submit(input(0, 0), 1.f / 60);
      rig.step();
      max_off = std::max(max_off, std::fabs(pc.offset()[0]));
    }
    CHECK(pc.stats().corrections > corr && max_off > 0.5f && max_off <= 1.6f);
    CHECK(std::fabs(c.side.world.get<Transform>(mine)->position[0] - 18.5f) < 0.02f && std::fabs(pc.offset()[0]) < 0.01f);
  }

  // ---- anti speed-hack: input faster than real time is throttled; the client converges to the server's view ----
  {
    Rig rig(play_rules(), 4);
    rig.net.conditions().latency = 0.03;
    auto& c = rig.add_client();
    for (int i = 0; i < 600 && !c.rc->welcomed(); ++i) rig.step();
    const uint32_t me = c.rc->client_id();
    Entity player = spawn(rig.sw, 0, 0, 0, me);
    PredictionServer ps(rig.server, walk);
    PredictionClient pc(*c.rc, walk);
    rig.before_server = [&](double now) { ps.update(now); };
    rig.before_clients = [&](double, double dt) { pc.update(dt); };
    rig.run(1.0);
    Entity mine = c.rc->owned_entity();
    const double t0 = rig.now;
    for (int i = 0; i < 120; ++i) { pc.submit(input(0, 1), 0.1f); rig.step(); }   // 6x real time for 2 s
    const double elapsed = rig.now - t0;
    const float z = rig.sw.world.get<Transform>(player)->position[2];
    CHECK(z <= 5.0 * (elapsed * 1.1 + 0.25) + 0.1);
    CHECK(z > 5.0 * elapsed * 0.8);
    for (int i = 0; i < 60 * 25; ++i) rig.step();   // the queued input drains at the allowed speed; whatever was dropped is forgotten
    CHECK(std::fabs(c.side.world.get<Transform>(mine)->position[2] - rig.sw.world.get<Transform>(player)->position[2]) < 0.03f);
    CHECK(ps.clamped == 0);
  }

  // ---- lag compensation ----
  {
    Rules r = play_rules();
    Rig rig(r, 6);
    rig.net.conditions().latency = 0.05;
    LagCompensator lc(rig.server);
    rig.before_clients = [&](double, double) { lc.update(); };
    Entity target = spawn(rig.sw, 0, 0, 0), shooter = spawn(rig.sw, -50, 0, 0);
    auto& c = rig.add_client();
    for (int i = 0; i < 180; ++i) {
      rig.sw.world.get<Transform>(target)->position[0] = float(10.0 * rig.now);   // 10 units / s along x
      rig.step();
    }
    CHECK(lc.frames() > 10 && lc.frames() <= 21);
    const uint32_t tid = rig.server.net_id_of(target);
    const double cur = rig.server.tick();
    // where the target was 4 ticks (0.2 s) ago: 2 units back
    const double past = cur - 4;
    float cx = rig.sw.world.get<Transform>(target)->position[0];
    float o[3] = {cx - 2.f, 0, -10}, dir[3] = {0, 0, 1};
    auto hit_now = lc.raycast(cur, o, dir, 100, shooter);
    auto hit_past = lc.raycast(past, o, dir, 100, shooter);
    CHECK(!hit_now.hit);
    CHECK(hit_past.hit && hit_past.net_id == tid && std::fabs(hit_past.distance - 9.5f) < 0.3f);
    // a tick between two frames is interpolated
    float o2[3] = {cx - 2.5f, 0, -10};
    CHECK(lc.raycast(cur - 4.5, o2, dir, 100, shooter).hit);
    // rewinding is limited: asking for the distant past gives max_rewind (0.3 s = 6 ticks), not more
    CHECK(std::fabs(lc.clamp_tick(cur - 100) - (cur - 6)) < 1e-9 && lc.clamp_tick(cur + 5) == cur);
    // the shooter's own hitbox is ignored; max distance and misses
    float o3[3] = {cx - 2.f, 0, -10};
    CHECK(!lc.raycast(past, o3, dir, 5, shooter).hit);
    float o4[3] = {cx - 2.f, 5, -10};
    CHECK(!lc.raycast(past, o4, dir, 100, shooter).hit);
    // with_rewound moves Transforms for the duration of the call only
    float seen = 0;
    lc.with_rewound(past, [&] { seen = rig.sw.world.get<Transform>(target)->position[0]; });
    CHECK(std::fabs(seen - (cx - 2.f)) < 0.3f && rig.sw.world.get<Transform>(target)->position[0] == cx);

    // end to end: the client shoots where it SEES the target (its interpolated mirror); view_tick tells the server which world that is
    ServerRpc srpc(rig.server);
    ClientRpc crpc(*c.rc);
    int hits_comp = 0, hits_plain = 0, shots = 0;
    srpc.on("shoot", [&](uint32_t, const uint8_t* d, size_t n) {
      if (n != 8 + 12) return;
      double vt;
      float org[3];
      std::memcpy(&vt, d, 8);
      std::memcpy(org, d + 8, 12);
      const float down[3] = {0, 0, 1};
      ++shots;
      if (lc.raycast(lc.clamp_tick(vt), org, down, 100, shooter).hit) ++hits_comp;
      if (lc.raycast(rig.server.tick(), org, down, 100, shooter).hit) ++hits_plain;
    });
    rig.run(0.3);
    Entity mirror = c.rc->entity_of(tid);
    CHECK(mirror.valid());
    for (int i = 0; i < 20; ++i) {
      for (int k = 0; k < 10; ++k) { rig.sw.world.get<Transform>(target)->position[0] = float(10.0 * rig.now); rig.step(); }
      const float seen_x = c.side.world.get<Transform>(mirror)->position[0];
      std::vector<uint8_t> msg(20);
      const double vt = c.rc->view_tick();
      std::memcpy(msg.data(), &vt, 8);
      const float org[3] = {seen_x, 0, -10};
      std::memcpy(msg.data() + 8, org, 12);
      crpc.call("shoot", msg);
    }
    rig.run(0.5);
    CHECK(shots == 20 && hits_comp >= 17 && hits_plain <= 3);
  }

  std::puts("test_netplay: ok");
  return 0;
}
