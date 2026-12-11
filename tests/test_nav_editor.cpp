// Navigation in the editor: bake from a Document, viewport gizmos (through a line sink), path drawing, agents walking in a Simulation and the scene coming back after Stop.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "editor/document.h"
#include "editor/nav_gizmos.h"
#include "editor/physics_gizmos.h"
#include "editor/simulation.h"
using namespace ignis;
using namespace ignis::editor;

static bool near(float a, float b, float e = 0.1f) { return std::fabs(a - b) < e; }

struct CountSink : LineSink {
  size_t lines = 0;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  void line(const float a[3], const float b[3], const float c[4], float w) override {
    (void)c; (void)w;
    ++lines;
    for (const float* p : {a, b}) for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], p[k]); hi[k] = std::max(hi[k], p[k]); }
  }
};

int main() {
  Document d;
  d.new_project();
  auto block = [&](const char* name, float x, float y, float z, float sx, float sy, float sz) {
    Transform t; t.position[0] = x; t.position[1] = y; t.position[2] = z; t.scale[0] = sx; t.scale[1] = sy; t.scale[2] = sz;
    const uint64_t u = d.create_mesh_entity(name, Document::kBuiltinCube, 0, &t);
    CHECK(add_body_preset(d, u, PhysicsPreset::StaticBox));
    return u;
  };
  block("Ground", 0, -0.5f, 0, 60, 1, 60);
  block("Wall", 0, 1.5f, -6, 1, 3, 24);
  Transform vt; vt.position[1] = 8;
  const uint64_t vol = d.create_entity("NavMesh", 0, &vt);
  CHECK(d.add_component(vol, d.nav.mesh));
  nav::NavMeshVolume nv = *d.world.get<nav::NavMeshVolume>(d.find(vol));
  nv.size[0] = 50; nv.size[1] = 20; nv.size[2] = 50;
  CHECK(d.set_component(vol, d.nav.mesh, &nv));
  Transform ot; ot.position[0] = 12; ot.position[1] = 1;
  const uint64_t ob = d.create_entity("Barrel", 0, &ot);
  CHECK(d.add_component(ob, d.nav.obstacle));
  CHECK(d.world.get<nav::NavObstacle>(d.find(ob))->carve == 1 && d.world.get<nav::NavObstacle>(d.find(ob))->size[0] == 0.5f);   // schema defaults are the C++ defaults
  Transform lt; lt.position[0] = -2; lt.position[2] = 14;
  const uint64_t link = d.create_entity("Jump", 0, &lt);
  CHECK(d.add_component(link, d.nav.link));
  Transform mt; mt.position[0] = 8; mt.position[1] = 0.5f; mt.position[2] = 8;
  const uint64_t mud = d.create_entity("Mud", 0, &mt);
  CHECK(d.add_component(mud, d.nav.area));
  d.update();

  // bake
  nav::NavSystem sys(d.nav);
  nav::NavInputs in;
  std::string err;
  CHECK(sys.bake(d.world, in, false, &err));
  CHECK(sys.ready() && sys.mesh.polygon_count() > 4);
  const nav::NavMeshVolume* v = d.world.get<nav::NavMeshVolume>(d.find(vol));
  CHECK(v->ready == 1 && v->polygons == sys.mesh.stats().polygons);

  // gizmos
  CountSink mesh_lines;
  CHECK(draw_navmesh(sys.mesh, mesh_lines) == sys.mesh.polygon_count() && mesh_lines.lines == 4 * sys.mesh.polygon_count());
  CHECK(mesh_lines.lo[1] > 0.f && mesh_lines.lo[1] < 0.2f);          // lifted just above the floor
  CHECK(mesh_lines.lo[0] >= -25.01f && mesh_lines.hi[0] <= 25.01f);      // inside the bake volume
  CountSink one;
  draw_nav_components(d, vol, one, true);
  CHECK(one.lines == 12 && near(one.hi[0] - one.lo[0], 50.f, 0.01f));   // the bake box
  CountSink o, l, m;
  draw_nav_components(d, ob, o, false);
  draw_nav_components(d, link, l, true);
  draw_nav_components(d, mud, m, false);
  CHECK(o.lines == 12 && l.lines > 12 && m.lines == 12);
  CountSink none;
  draw_nav_components(d, block("Plain", 5, 1, 5, 1, 1, 1), none, true);
  CHECK(none.lines == 0);
  CountSink pathlines;
  nav::Path path;
  const float a[3] = {-15, 0, -15}, b[3] = {15, 0, -15};
  CHECK(sys.mesh.find_path(a, b, sys.default_filter(), &path) && path.points.size() >= 3);
  draw_nav_path(path, pathlines);
  CHECK(pathlines.lines > path.points.size());

  // an agent walks while the simulation plays, then Stop puts everything back
  Transform at; at.position[0] = -15; at.position[2] = -15;
  const uint64_t agent = d.create_entity("Walker", 0, &at);
  CHECK(d.add_component(agent, d.nav.agent));
  {
    nav::NavAgent na = *d.world.get<nav::NavAgent>(d.find(agent));
    na.move = 1; na.destination[0] = 15; na.destination[2] = -15;
    CHECK(d.set_component(agent, d.nav.agent, &na));
  }
  d.update();
  sys.forget_entities();
  const std::string before = d.copy_text(d.all_uids());
  {
    Simulation sim(d);
    sim.set_nav(&sys);
    IgnisInput input{};
    for (int i = 0; i < 60; ++i) sim.tick(1.f / 30.f, input);
    const Transform* t = d.world.get<Transform>(d.find(agent));
    CHECK(t->position[0] > -14.f);                                    // it is on its way
    CountSink agent_lines;
    draw_nav_agent(sys, d, agent, agent_lines);
    CHECK(agent_lines.lines > 0);
    for (int i = 0; i < 30 * 30; ++i) sim.tick(1.f / 30.f, input);
    CHECK(near(d.world.get<Transform>(d.find(agent))->position[0], 15.f, 0.3f));
    CHECK(d.world.get<nav::NavAgent>(d.find(agent))->state == uint32_t(nav::AgentState::Arrived));
  }
  sys.forget_entities();
  CHECK(!d.simulating());
  CHECK(d.copy_text(d.all_uids()) == before);                         // Stop restored the walker's pose and state
  CHECK(sys.crowd.size() == 0 && sys.ready());

  // undo / redo of nav components through the document
  CHECK(d.add_component(link, d.nav.agent));
  d.undo();
  CHECK(!d.world.has<nav::NavAgent>(d.find(link)));

  std::printf("nav_editor ok\n");
  return 0;
}
