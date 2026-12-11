// Entity replication: spawn / update / despawn, component add / remove, strings, entity references, quantisation, delta correctness under a lossy,
// reordering, duplicating network, relevancy and priority, bandwidth cap, interpolation, layout mismatch.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#include "check.h"
#include "net/replication.h"
#include "scene/transform.h"
using namespace ignis;
using namespace ignis::net;

struct Game {
  uint32_t hp = 100;
  char name[16] = {};
  Entity target;
  float v[3] = {0, 0, 0};
  int16_t small = 0;
  uint8_t flag = 0;
};

struct Side {
  World world;
  SceneSchema schema;
  ComponentId transform, game;
  Side() {
    transform = register_core_components(world, schema).transform;
    register_net_components(world, schema);
    game = schema.add<Game>(world, "Game",
                            {{"hp", FieldType::U32, offsetof(Game, hp), 1},
                             {"name", FieldType::String, offsetof(Game, name), 16},
                             {"target", FieldType::Entity, offsetof(Game, target), 1},
                             {"v", FieldType::F32, offsetof(Game, v), 3},
                             {"small", FieldType::I16, offsetof(Game, small), 1},
                             {"flag", FieldType::U8, offsetof(Game, flag), 1}});
  }
};

static Rules make_rules() {
  Rules r;
  r.replicate("Transform", {{"position", 0.01f, Interp::Linear}, {"rotation", 0.f, Interp::Slerp}});
  r.replicate("Game", {{"v", 0.5f, Interp::None}});
  r.tick_rate = 20;
  return r;
}

struct Rig {
  SimNetwork net;
  Side sw;
  Host shost;
  ReplicationServer server;
  struct Cli {
    Side side;
    Link* link;
    std::unique_ptr<Host> host;
    std::unique_ptr<ReplicationClient> rc;
  };
  std::vector<std::unique_ptr<Cli>> clients;
  double now = 0;
  Rules rules;

  static Link* mk(SimNetwork& n) { return n.create(7000); }
  explicit Rig(const Rules& r, uint32_t seed = 1, const Config& cfg = Config())
      : net(seed), shost(mk(net), cfg), server(shost, sw.world, sw.schema, r), rules(r) { shost.listen(); }

  Cli& add_client(const Rules* r = nullptr) {
    auto c = std::make_unique<Cli>();
    c->link = net.create(uint16_t(7001 + clients.size()));
    c->host = std::make_unique<Host>(c->link);
    c->rc = std::make_unique<ReplicationClient>(*c->host, c->side.world, c->side.schema, r ? *r : rules);
    Address srv;
    Address::parse("10.0.0.1:7000", 0, &srv);
    c->host->connect(srv, now);
    clients.push_back(std::move(c));
    return *clients.back();
  }
  void step(double dt = 1.0 / 60) {
    now += dt;
    net.advance(now);
    server.update(now);
    for (auto& c : clients) c->rc->update(now);
    net.advance(now);
  }
  void run(double s) { for (double t = 0; t < s; t += 1.0 / 60) step(); }
};

static Entity spawn(Side& s, float x, float y, float z, uint32_t owner = 0, float radius = 0) {
  Entity e = s.world.create();
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  s.world.add(e, t);
  NetIdentity id;
  id.owner = owner; id.radius = radius;
  s.world.add(e, id);
  return e;
}

static bool near3(const float* a, const float* b, float tol) {
  return std::fabs(a[0] - b[0]) <= tol && std::fabs(a[1] - b[1]) <= tol && std::fabs(a[2] - b[2]) <= tol;
}

// every server entity has a mirror whose replicated fields match (within quantisation), and nothing else exists
static bool mirrored(Rig& rig, Rig::Cli& c, float tol = 0.006f) {
  size_t n = 0;
  bool ok = true;
  rig.sw.world.each<NetIdentity>([&](Entity e, NetIdentity& id) {
    if (!id.net_id) { ok = false; return; }
    ++n;
    Entity m = c.rc->entity_of(id.net_id);
    if (!m.valid() || !c.side.world.alive(m)) { ok = false; return; }
    auto* ts = rig.sw.world.get<Transform>(e);
    auto* tc = c.side.world.get<Transform>(m);
    if ((ts != nullptr) != (tc != nullptr)) { ok = false; return; }
    if (ts && !(near3(ts->position, tc->position, tol) && std::fabs(ts->rotation[3] - tc->rotation[3]) < 1e-6f)) ok = false;
    auto* gs = rig.sw.world.get<Game>(e);
    auto* gc = c.side.world.get<Game>(m);
    if ((gs != nullptr) != (gc != nullptr)) { ok = false; return; }
    if (gs) {
      if (gs->hp != gc->hp || std::strcmp(gs->name, gc->name) || gs->small != gc->small || gs->flag != gc->flag) ok = false;
      if (!near3(gs->v, gc->v, 0.26f)) ok = false;
      const uint32_t tid = gs->target.valid() ? rig.server.net_id_of(gs->target) : 0;
      const uint32_t cid = gc->target.valid() ? c.rc->net_id_of(gc->target) : 0;
      if (tid != cid) ok = false;
    }
    auto* is = rig.sw.world.get<NetIdentity>(e);
    auto* ic = c.side.world.get<NetIdentity>(m);
    if (!ic || ic->owner != is->owner || ic->net_id != is->net_id) ok = false;
  });
  if (c.side.world.entity_count() != n) ok = false;
  return ok;
}

int main() {
  // ---- connect, spawn, update, despawn ----
  {
    Rig rig(make_rules());
    Entity a = spawn(rig.sw, 1, 2, 3), b = spawn(rig.sw, -4, 5, 6, 0);
    Game g;
    g.hp = 7; std::strcpy(g.name, "hello"); g.v[0] = 1.25f; g.small = -300; g.flag = 9; g.target = b;
    rig.sw.world.add(a, g);
    auto& c = rig.add_client();
    bool spawned = false;
    int spawns = 0, despawns = 0;
    c.rc->on_spawn = [&](Entity) { ++spawns; spawned = true; };
    c.rc->on_despawn = [&](Entity) { ++despawns; };
    rig.run(1.0);
    CHECK(c.rc->welcomed() && !c.rc->layout_mismatch() && c.rc->client_id() != 0);
    CHECK(spawned && spawns == 2 && c.rc->entity_count() == 2);
    CHECK(mirrored(rig, c));
    Entity ma = c.rc->entity_of(rig.server.net_id_of(a));
    CHECK(ma.valid() && c.side.world.get<Game>(ma)->hp == 7 && std::strcmp(c.side.world.get<Game>(ma)->name, "hello") == 0);
    CHECK(c.side.world.get<Game>(ma)->target == c.rc->entity_of(rig.server.net_id_of(b)));

    // edits: field change, component add / remove, string change
    rig.sw.world.get<Transform>(a)->position[0] = 10.004f;
    rig.sw.world.get<Game>(a)->hp = 55;
    std::strcpy(rig.sw.world.get<Game>(a)->name, "bye");
    rig.sw.world.add(b, Game{});
    rig.run(0.5);
    CHECK(mirrored(rig, c));
    CHECK(std::fabs(c.side.world.get<Transform>(ma)->position[0] - 10.0f) < 0.0051f);   // quantised to 0.01
    rig.sw.world.remove<Game>(a);
    rig.run(0.5);
    CHECK(mirrored(rig, c) && !c.side.world.has<Game>(ma));
    rig.sw.world.destroy(b);
    rig.run(0.5);
    CHECK(despawns == 1 && c.rc->entity_count() == 1 && mirrored(rig, c));
    Rules bad = make_rules();
    CHECK(rig.server.stats().snapshots_sent > 5 && c.rc->stats().snapshots_received > 5);
  }

  // ---- delta correctness under 25% loss, duplication, reordering: random edits, then everything must match ----
  {
    Rig rig(make_rules(), 5);
    rig.net.conditions().loss = 0.25; rig.net.conditions().duplicate = 0.2; rig.net.conditions().reorder = 0.4; rig.net.conditions().latency = 0.05; rig.net.conditions().jitter = 0.04;
    std::vector<Entity> list;
    for (int i = 0; i < 40; ++i) { list.push_back(spawn(rig.sw, float(i), 0, 0)); rig.sw.world.add(list.back(), Game{}); }
    auto& c0 = rig.add_client();
    auto& c1 = rig.add_client();
    std::mt19937 rng(3);
    rig.run(1.0);
    for (int step = 0; step < 900; ++step) {
      for (int k = 0; k < 6; ++k) {
        Entity e = list[rng() % list.size()];
        if (!rig.sw.world.alive(e)) continue;
        switch (rng() % 8) {
          case 0: rig.sw.world.get<Transform>(e)->position[rng() % 3] = float(int(rng() % 2000) - 1000) / 10.f; break;
          case 1: rig.sw.world.get<Transform>(e)->position[0] = 0; break;   // revert to an old value
          case 2: if (auto* g = rig.sw.world.get<Game>(e)) g->hp = rng() % 4; break;
          case 3: if (auto* g = rig.sw.world.get<Game>(e)) std::snprintf(g->name, 16, "n%u", unsigned(rng() % 5)); break;
          case 4: if (rig.sw.world.has<Game>(e)) rig.sw.world.remove<Game>(e); else rig.sw.world.add(e, Game{}); break;
          case 5: if (auto* g = rig.sw.world.get<Game>(e)) g->target = list[rng() % list.size()].index == e.index ? Entity{} : list[rng() % list.size()]; break;
          case 6: if (rng() % 10 == 0) { rig.sw.world.destroy(e); list[rng() % list.size()] = spawn(rig.sw, 1, 1, 1); } break;
          case 7: if (auto* g = rig.sw.world.get<Game>(e)) g->flag ^= 1; break;
        }
      }
      for (auto it = list.begin(); it != list.end();) { if (!rig.sw.world.alive(*it)) it = list.erase(it); else ++it; }
      while (list.size() < 30) list.push_back(spawn(rig.sw, 0, 0, 0));
      // an entity reference must not outlive its target
      for (Entity e : list) if (auto* g = rig.sw.world.get<Game>(e)) if (g->target.valid() && !rig.sw.world.alive(g->target)) g->target = Entity{};
      rig.step();
    }
    rig.run(4.0);
    CHECK(mirrored(rig, c0));
    CHECK(mirrored(rig, c1));
    ReplicationStats st;
    CHECK(rig.server.client_stats(c0.rc->client_id(), &st) && st.snapshots_sent > 100);
  }

  // ---- relevancy: radius around the client's owned entity; leaving and entering ----
  {
    Rig rig(make_rules());
    auto& c = rig.add_client();
    rig.run(0.5);
    const uint32_t me = c.rc->client_id();
    CHECK(me != 0);
    Entity player = spawn(rig.sw, 0, 0, 0, me);
    Entity near_e = spawn(rig.sw, 5, 0, 0, 0, 10), far_e = spawn(rig.sw, 100, 0, 0, 0, 10), all_e = spawn(rig.sw, 500, 0, 0);
    rig.run(1.0);
    CHECK(c.rc->entity_of(rig.server.net_id_of(player)).valid());
    CHECK(c.rc->entity_of(rig.server.net_id_of(near_e)).valid() && c.rc->entity_of(rig.server.net_id_of(all_e)).valid());
    CHECK(!c.rc->entity_of(rig.server.net_id_of(far_e)).valid());
    CHECK(c.rc->entity_count() == 3);
    rig.sw.world.get<Transform>(player)->position[0] = 98;   // walk over there
    rig.run(1.0);
    CHECK(c.rc->entity_of(rig.server.net_id_of(far_e)).valid() && !c.rc->entity_of(rig.server.net_id_of(near_e)).valid());
    rig.sw.world.get<Transform>(player)->position[0] = 0;
    rig.run(1.0);
    CHECK(!c.rc->entity_of(rig.server.net_id_of(far_e)).valid() && c.rc->entity_of(rig.server.net_id_of(near_e)).valid());
    // groups
    rig.sw.world.get<NetIdentity>(all_e)->group = 3;
    rig.server.set_groups(me, 0);
    rig.run(0.5);
    CHECK(!c.rc->entity_of(rig.server.net_id_of(all_e)).valid());
    rig.server.set_groups(me, 1u << 3);
    rig.run(0.5);
    CHECK(c.rc->entity_of(rig.server.net_id_of(all_e)).valid());
    // custom relevancy
    rig.server.relevant = [&](uint32_t, Entity e) { return e == player; };
    rig.run(0.5);
    CHECK(c.rc->entity_count() == 1);
  }

  // ---- bandwidth cap: a 300 entity world that moves every tick still fits 8 kB/s, and converges once it stops ----
  {
    Rules r = make_rules();
    r.max_bytes_per_second = 8000;
    Rig rig(r);
    auto& c = rig.add_client();
    std::vector<Entity> list;
    for (int i = 0; i < 300; ++i) list.push_back(spawn(rig.sw, float(i), 0, 0));
    rig.run(0.5);
    const uint64_t start = rig.server.stats().snapshot_bytes;
    for (int s = 0; s < 600; ++s) {   // 10 s
      for (Entity e : list) rig.sw.world.get<Transform>(e)->position[1] += 0.5f;
      rig.step();
    }
    const double rate = double(rig.server.stats().snapshot_bytes - start) / 10.0;
    CHECK(rate < 8000 * 1.15 && rate > 8000 * 0.5);
    CHECK(!mirrored(rig, c));   // cannot keep up
    rig.run(20.0);
    CHECK(mirrored(rig, c));
  }

  // ---- priority: with a tight budget the high-priority entity updates more often ----
  {
    Rules r = make_rules();
    r.max_bytes_per_second = 2500;
    Rig rig(r);
    auto& c = rig.add_client();
    std::vector<Entity> list;
    for (int i = 0; i < 100; ++i) list.push_back(spawn(rig.sw, float(i), 0, 0));
    rig.sw.world.get<NetIdentity>(list[0])->priority = 20.f;
    rig.run(4.0);
    int hi = 0, lo = 0;
    Entity mh = c.rc->entity_of(rig.server.net_id_of(list[0])), ml = c.rc->entity_of(rig.server.net_id_of(list[1]));
    CHECK(mh.valid() && ml.valid());
    c.rc->set_predicted(mh, true);   // no interpolation: only snapshots move the mirrors
    c.rc->set_predicted(ml, true);
    float lh = -1, ll = -1;
    for (int s = 0; s < 600; ++s) {
      for (Entity e : list) rig.sw.world.get<Transform>(e)->position[1] += 0.5f;
      rig.step();
      float yh = c.side.world.get<Transform>(mh)->position[1], yl = c.side.world.get<Transform>(ml)->position[1];
      if (yh != lh) { ++hi; lh = yh; }
      if (yl != ll) { ++lo; ll = yl; }
    }
    CHECK(hi > lo * 2);
  }

  // ---- interpolation: smooth motion from 20 Hz snapshots, rendered `interp_delay` behind ----
  {
    Rules r = make_rules();
    Rig rig(r, 8);
    rig.net.conditions().latency = 0.04; rig.net.conditions().jitter = 0.01; rig.net.conditions().loss = 0.05;
    Entity e = spawn(rig.sw, 0, 0, 0);
    auto& c = rig.add_client();
    rig.run(1.0);
    Entity m = c.rc->entity_of(rig.server.net_id_of(e));
    CHECK(m.valid());
    double prev = 0, max_step = 0, min_step = 1e9;
    int samples = 0;
    double err_sum = 0;
    for (int i = 0; i < 600; ++i) {
      rig.sw.world.get<Transform>(e)->position[0] = float(10.0 * rig.now);   // 10 units / s
      rig.step();
      const double x = c.side.world.get<Transform>(m)->position[0];
      if (i > 120) {
        max_step = std::max(max_step, x - prev); min_step = std::min(min_step, x - prev);
        // the mirror shows where the server was ~ delay + latency ago
        err_sum += std::fabs((10.0 * (rig.now - 0.1 - 0.04)) - x);
        ++samples;
      }
      prev = x;
    }
    CHECK(min_step > 0.0 && max_step < 10.0 / 60 * 3.0);   // never stalls, never jumps by more than 3 frames' worth
    CHECK(err_sum / samples < 0.35);
    // predicted entities keep their own values
    c.rc->set_predicted(m, true);
    rig.run(0.5);   // settle: pending resends of the last position
    c.side.world.get<Transform>(m)->position[1] = 77;
    rig.run(0.3);
    CHECK(c.side.world.get<Transform>(m)->position[1] == 77);
  }

  // ---- slerp keeps unit quaternions ----
  {
    Rig rig(make_rules());
    Entity e = spawn(rig.sw, 0, 0, 0);
    auto& c = rig.add_client();
    rig.run(0.5);
    Entity m = c.rc->entity_of(rig.server.net_id_of(e));
    for (int i = 0; i < 120; ++i) {
      const float a = float(i) * 0.05f;
      auto* t = rig.sw.world.get<Transform>(e);
      t->rotation[0] = 0; t->rotation[1] = std::sin(a / 2); t->rotation[2] = 0; t->rotation[3] = std::cos(a / 2);
      rig.step();
      const float* q = c.side.world.get<Transform>(m)->rotation;
      CHECK(std::fabs(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] - 1.f) < 1e-4f);
    }
  }

  // ---- layout mismatch: the client refuses a server with different rules ----
  {
    Rig rig(make_rules());
    Rules other = make_rules();
    other.components[0].fields[0].quant = 0.1f;
    auto& c = rig.add_client(&other);
    bool dropped = false;
    c.rc->on_disconnect = [&](DisconnectReason) { dropped = true; };
    rig.run(1.0);
    CHECK(c.rc->layout_mismatch() && dropped && !c.rc->welcomed());
  }

  // ---- unknown component / field in the rules throws ----
  {
    Side s;
    SimNetwork net;
    Host h(net.create(7000));
    bool threw = false;
    Rules r;
    r.replicate("Nope");
    try { ReplicationServer srv(h, s.world, s.schema, r); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    Rules r2;
    r2.replicate("Transform", {{"nope", 0, Interp::None}});
    try { ReplicationServer srv(h, s.world, s.schema, r2); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
  }

  // ---- a client disconnecting is forgotten; a new one gets the whole world ----
  {
    Rig rig(make_rules());
    for (int i = 0; i < 5; ++i) spawn(rig.sw, float(i), 0, 0);
    auto& c0 = rig.add_client();
    rig.run(0.5);
    CHECK(c0.rc->entity_count() == 5);
    c0.host->disconnect(c0.rc->server_conn(), rig.now);
    rig.run(0.5);
    CHECK(rig.shost.client_count() == 0);
    auto& c1 = rig.add_client();
    rig.run(1.0);
    CHECK(c1.rc->entity_count() == 5 && mirrored(rig, c1));
  }

  std::puts("test_replication: ok");
  return 0;
}
