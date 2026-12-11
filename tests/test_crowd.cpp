// Crowd: path following, arrival, avoidance between agents, re-planning on mesh changes, off-mesh links, bookkeeping.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "check.h"
#include "nav/crowd.h"
using namespace ignis::nav;

static void ground(Geometry& g, float x0, float z0, float x1, float z1, float y) {
  const float a[3] = {x0, y, z0}, b[3] = {x0, y, z1}, c[3] = {x1, y, z1}, d[3] = {x1, y, z0};
  g.add_triangle(a, b, c);
  g.add_triangle(a, c, d);
}
static void wall(Geometry& g, float cx, float cz, float hx, float hz) {
  const float c[3] = {cx, 1.5f, cz}, h[3] = {hx, 1.5f, hz}, q[4] = {0, 0, 0, 1};
  g.add_box(c, h, q);
}
static Settings settings() {
  Settings s;
  s.bmin[0] = s.bmin[2] = -30; s.bmax[0] = s.bmax[2] = 30; s.bmin[1] = -5; s.bmax[1] = 20;
  return s;
}
static bool build(NavMesh& m, const Geometry& g, Settings s = settings()) {
  return m.build(s, [g](const float*, const float*, Geometry* o) { *o = g; });
}
static float dxz(const float a[3], const float b[3]) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[2] - b[2]) * (a[2] - b[2])); }
static bool on_mesh(const NavMesh& m, const float p[3]) {
  PolyRef r; float out[3]; const float ext[3] = {0.05f, 1.f, 0.05f};
  return m.nearest_poly(p, ext, Filter(), &r, out);
}
static void run(Crowd& c, float seconds, float dt = 1.f / 30.f) { for (float t = 0; t < seconds; t += dt) c.update(dt); }

int main() {
  // ---- one agent: walks around a wall, slows down, arrives ----
  {
    Geometry g;
    ground(g, -25, -25, 25, 25, 0);
    wall(g, 0, -5, 0.5f, 10);
    NavMesh m;
    CHECK(build(m, g));
    Crowd c;
    c.set_mesh(&m);
    AgentParams p;
    const float st[3] = {-10, 0, -8}, goal[3] = {10, 0, -8};
    const uint32_t id = c.add_agent(st, p);
    CHECK(id && c.size() == 1);
    CHECK(c.info(id)->state == AgentState::Idle);
    CHECK(c.set_destination(id, goal));
    float t = 0;
    bool moving_seen = false;
    for (; t < 20 && c.info(id)->state != AgentState::Arrived; t += 1.f / 30) {
      c.update(1.f / 30);
      moving_seen = moving_seen || c.info(id)->state == AgentState::Moving;
      CHECK(on_mesh(m, c.info(id)->position));
      const float sp = std::sqrt(c.info(id)->velocity[0] * c.info(id)->velocity[0] + c.info(id)->velocity[2] * c.info(id)->velocity[2]);
      CHECK(sp <= p.max_speed + 0.2f);
    }
    CHECK(moving_seen);
    CHECK(c.info(id)->state == AgentState::Arrived);
    CHECK(t > 5.f && t < 14.f);                 // ~29 m at 3.5 m/s plus slowing
    CHECK(dxz(c.info(id)->position, goal) <= p.stopping_distance + 0.05f);
    CHECK(!c.info(id)->partial);
    // stop and ask again
    CHECK(c.set_destination(id, st));
    run(c, 0.5f);
    CHECK(c.info(id)->state == AgentState::Moving && c.info(id)->remaining > 10.f);
    CHECK(c.stop(id));
    CHECK(c.info(id)->state == AgentState::Idle);
    const float pos_stop[3] = {c.info(id)->position[0], c.info(id)->position[1], c.info(id)->position[2]};
    run(c, 1.f);
    CHECK(dxz(pos_stop, c.info(id)->position) < 0.5f);   // it only brakes
    // unknown handles
    CHECK(!c.set_destination(999, goal) && !c.stop(999) && !c.warp(999, goal) && !c.remove_agent(999) && !c.info(999) && !c.params(999));
    CHECK(c.remove_agent(id) && c.size() == 0);
  }

  // ---- two agents swap places in a corridor of open ground without touching ----
  {
    Geometry g;
    ground(g, -25, -25, 25, 25, 0);
    NavMesh m;
    CHECK(build(m, g));
    Crowd c;
    c.set_mesh(&m);
    AgentParams p;
    const float a0[3] = {-10, 0, 0.05f}, b0[3] = {10, 0, 0};
    const uint32_t a = c.add_agent(a0, p), b = c.add_agent(b0, p);
    c.set_destination(a, b0);
    c.set_destination(b, a0);
    float min_d = 1e9f;
    for (float t = 0; t < 15; t += 1.f / 30) {
      c.update(1.f / 30);
      min_d = std::min(min_d, dxz(c.info(a)->position, c.info(b)->position));
    }
    CHECK(c.info(a)->state == AgentState::Arrived && c.info(b)->state == AgentState::Arrived);
    CHECK(min_d > 2 * p.radius * 0.85f);        // they went around each other
    // the same without avoidance: they pass through
    Crowd c2;
    c2.set_mesh(&m);
    AgentParams ghost = p;
    ghost.avoid = false;
    const uint32_t g1 = c2.add_agent(a0, ghost), g2 = c2.add_agent(b0, ghost);
    c2.set_destination(g1, b0); c2.set_destination(g2, a0);
    float min_g = 1e9f;
    for (float t = 0; t < 15; t += 1.f / 30) { c2.update(1.f / 30); min_g = std::min(min_g, dxz(c2.info(g1)->position, c2.info(g2)->position)); }
    CHECK(min_g < p.radius);
  }

  // ---- a ring of agents all heading to the opposite side ----
  {
    Geometry g;
    ground(g, -25, -25, 25, 25, 0);
    NavMesh m;
    CHECK(build(m, g));
    Crowd c;
    c.set_mesh(&m);
    AgentParams p;
    std::vector<uint32_t> ids;
    const int N = 16;
    for (int i = 0; i < N; ++i) {
      const float ang = 6.2831853f * float(i) / N;
      const float pos[3] = {12 * std::cos(ang), 0, 12 * std::sin(ang)}, dest[3] = {-12 * std::cos(ang), 0, -12 * std::sin(ang)};
      ids.push_back(c.add_agent(pos, p));
      c.set_destination(ids.back(), dest);
    }
    float min_d = 1e9f;
    int arrived_at = -1;
    for (int step = 0; step < 30 * 25; ++step) {
      c.update(1.f / 30);
      for (int i = 0; i < N; ++i)
        for (int j = i + 1; j < N; ++j) min_d = std::min(min_d, dxz(c.info(ids[size_t(i)])->position, c.info(ids[size_t(j)])->position));
      bool all = true;
      for (uint32_t id : ids) all = all && c.info(id)->state == AgentState::Arrived;
      if (all) { arrived_at = step; break; }
    }
    CHECK(arrived_at >= 0);
    CHECK(min_d > 2 * p.radius * 0.7f);         // crowded centre, but nobody is squashed
  }

  // ---- the mesh changes under a walking agent ----
  {
    Geometry g;
    ground(g, -25, -25, 25, 25, 0);
    NavMesh m;
    CHECK(build(m, g));
    Crowd c;
    c.set_mesh(&m);
    AgentParams p;
    const float st[3] = {-15, 0, 0}, goal[3] = {15, 0, 0};
    const uint32_t id = c.add_agent(st, p);
    c.set_destination(id, goal);
    run(c, 2.f);
    CHECK(c.info(id)->state == AgentState::Moving);
    Volume ob; ob.centre[0] = 0; ob.centre[1] = 1; ob.half[0] = 1; ob.half[1] = 1; ob.half[2] = 12;   // a wall across its route
    m.add_obstacle(ob);
    m.update(0);
    float max_dev = 0;
    for (float t = 0; t < 25 && c.info(id)->state != AgentState::Arrived; t += 1.f / 30) {
      c.update(1.f / 30);
      max_dev = std::max(max_dev, std::fabs(c.info(id)->position[2]));
      CHECK(on_mesh(m, c.info(id)->position));
    }
    CHECK(c.info(id)->state == AgentState::Arrived);
    CHECK(max_dev > 10.f);                      // it detoured around the end of the new wall
    // an unreachable goal: the agent walks to the nearest point and reports partial
    Volume pocket; pocket.centre[0] = 15; pocket.centre[1] = 1; pocket.half[0] = 4; pocket.half[1] = 1; pocket.half[2] = 4;
    pocket.area = kAreaNone;
    Volume ring[4];
    for (auto& r : ring) r = pocket;
    ring[0].centre[2] = 5; ring[0].half[2] = 0.6f; ring[1].centre[2] = -5; ring[1].half[2] = 0.6f;
    ring[2].centre[0] = 10; ring[2].half[0] = 0.6f; ring[3].centre[0] = 20; ring[3].half[0] = 0.6f;
    for (auto& r : ring) m.add_obstacle(r);
    m.update(0);
    const float inside[3] = {15, 0, 0}, outside[3] = {-15, 0, 9};
    c.warp(id, outside);
    c.set_destination(id, inside);
    run(c, 25.f);
    CHECK(c.info(id)->state == AgentState::Arrived && c.info(id)->partial);
    CHECK(dxz(c.info(id)->position, inside) > 3.f);
  }

  // ---- off-mesh links: the agent jumps the gap ----
  {
    Geometry g;
    ground(g, -25, -25, -2, 25, 0);
    ground(g, 2, -25, 25, 25, 0);
    NavMesh m;
    CHECK(build(m, g));
    OffMeshLink l; l.a[0] = -3; l.b[0] = 3; l.radius = 1.5f;
    m.add_link(l);
    Crowd c;
    c.set_mesh(&m);
    AgentParams p;
    const float st[3] = {-10, 0, 0}, goal[3] = {10, 0, 0};
    const uint32_t id = c.add_agent(st, p);
    c.set_destination(id, goal);
    bool jumped = false;
    float t = 0;
    for (; t < 15 && c.info(id)->state != AgentState::Arrived; t += 1.f / 30) {
      c.update(1.f / 30);
      if (c.info(id)->state == AgentState::OffMesh) { jumped = true; CHECK(c.info(id)->position[0] > -3.5f && c.info(id)->position[0] < 3.5f); }
    }
    CHECK(jumped);
    CHECK(c.info(id)->state == AgentState::Arrived && dxz(c.info(id)->position, goal) < 0.3f);
  }

  // ---- lost agents, warping, filters ----
  {
    Geometry g;
    ground(g, -25, -25, 25, 25, 0);
    NavMesh m;
    CHECK(build(m, g));
    Crowd c;
    c.set_mesh(&m);
    AgentParams p;
    const float far[3] = {100, 0, 100}, near_p[3] = {0, 0, 0};
    const uint32_t id = c.add_agent(far, p);
    CHECK(c.info(id)->state == AgentState::Lost);
    c.set_destination(id, near_p);
    run(c, 0.2f);
    CHECK(c.info(id)->state == AgentState::Lost);          // still nowhere near the mesh
    CHECK(c.warp(id, near_p));
    run(c, 0.1f);
    CHECK(c.info(id)->state != AgentState::Lost);
    const float away[3] = {10, 0, 0};
    c.set_destination(id, away);
    run(c, 1.f);
    CHECK(c.info(id)->position[0] > 1.f);
    c.warp(id, near_p);                                     // teleport mid-walk: it carries on to the same goal
    run(c, 0.5f);
    CHECK(c.info(id)->state == AgentState::Moving);
    run(c, 6.f);
    CHECK(c.info(id)->state == AgentState::Arrived);
    // a mesh swap: no mesh at all leaves everybody where they are
    c.set_mesh(nullptr);
    const float pos0 = c.info(id)->position[0];
    run(c, 0.5f);
    CHECK(c.info(id)->position[0] == pos0);
  }

  std::printf("crowd ok\n");
  return 0;
}
