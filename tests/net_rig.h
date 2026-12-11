// Shared by the network tests: a server world and any number of client worlds joined by a simulated network.
#pragma once
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>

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

inline Rules make_rules() {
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
  std::function<void(double)> before_server;                 // runs just before the server's update (prediction server)
  std::function<void(double, double)> before_clients;        // (now, dt) just before the clients' update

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
    if (before_server) before_server(now);
    server.update(now);
    if (before_clients) before_clients(now, dt);
    for (auto& c : clients) c->rc->update(now);
    net.advance(now);
  }
  void run(double s) { for (double t = 0; t < s; t += 1.0 / 60) step(); }
};

inline Entity spawn(Side& s, float x, float y, float z, uint32_t owner = 0, float radius = 0) {
  Entity e = s.world.create();
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  s.world.add(e, t);
  NetIdentity id;
  id.owner = owner; id.radius = radius;
  s.world.add(e, id);
  return e;
}

