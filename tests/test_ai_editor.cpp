// Game AI in the editor: components in the Document, perception gizmos (through a line sink), node labels, agents thinking in a Simulation, and the scene coming back after Stop.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "editor/ai_gizmos.h"
#include "editor/document.h"
#include "editor/simulation.h"
using namespace ignis;
using namespace ignis::editor;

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
  Transform gt; gt.position[0] = 0;
  const uint64_t guard = d.create_entity("Guard", 0, &gt);
  CHECK(d.add_component(guard, d.ai.agent) && d.add_component(guard, d.ai.perception));
  const ai::AIPerception* dp = d.world.get<ai::AIPerception>(d.find(guard));
  CHECK(dp->sight_range == 20 && dp->sight_angle == 110 && dp->hearing_range == 20);   // schema defaults are the C++ defaults
  ai::AIPerception per = *dp;
  per.sight_range = 10; per.sight_angle = 90; per.near_range = 2; per.eye_height = 1;
  CHECK(d.set_component(guard, d.ai.perception, &per));
  Transform ht; ht.position[2] = -6;
  const uint64_t hero = d.create_entity("Hero", 0, &ht);
  CHECK(d.add_component(hero, d.ai.target));
  d.update();

  // gizmos: the cone (two edges + arc), the near circle; the hearing circle only when selected; the line to what it sees
  CountSink a, b;
  draw_ai(d, guard, a, false);
  draw_ai(d, guard, b, true);
  CHECK(a.lines > 10 && b.lines == a.lines + 32);                               // + the hearing circle
  CHECK(a.hi[1] > 0.9f && a.lo[1] > 0.9f && a.hi[1] < 1.1f);                    // at eye height
  CHECK(a.hi[2] - a.lo[2] > 9.f && a.hi[2] <= 10.01f && a.lo[2] >= -10.01f);    // reaches the sight range
  CountSink noise;
  draw_ai(d, hero, noise, true);
  CHECK(noise.lines == 0);                                                     // a silent target draws nothing
  ai::AITarget tg = *d.world.get<ai::AITarget>(d.find(hero));
  tg.noise = 4.f;
  CHECK(d.set_component(hero, d.ai.target, &tg));
  draw_ai(d, hero, noise, true);
  CHECK(noise.lines == 32 && std::fabs(noise.hi[0] - noise.lo[0] - 8.f) < 0.01f);

  // node labels
  ai::Document doc;
  std::string err;
  CHECK(doc.load_text(R"({"format":"ignis-ai","version":1,"trees":{"t":{"root":{"type":"sequence","reactive":true,"children":[
    {"type":"condition","checks":["a","b"]},{"type":"action","name":"move_to","key":"x"},{"type":"wait","seconds":2.5,"name":"pause"},{"type":"repeat","count":3,"child":{"type":"set","key":"k","value":1}},
    {"type":"parallel","policy":"any","children":[{"type":"wait"}]},{"label":"look","type":"action","name":"face"}]}}}})", &err));
  const ai::Tree* tr = doc.find("t");
  CHECK(tr);
  CHECK(ai_node_label(*tr, 0) == "sequence (reactive)");
  CHECK(ai_node_label(*tr, 1) == "condition a ...");
  CHECK(ai_node_label(*tr, 2) == "action move_to");
  CHECK(ai_node_label(*tr, 3) == "pause: wait 2.5s");
  CHECK(ai_node_label(*tr, 4) == "repeat x3");
  CHECK(ai_node_label(*tr, 5) == "set k");
  CHECK(ai_node_label(*tr, 8) == "look: action face");
  CHECK(ai_node_label(*tr, 999).empty());

  // a Simulation runs the tree; Stop restores the scene
  ai::AISystem sys(d.ai);
  ai::Document sd;
  CHECK(sd.load_text(R"({"format":"ignis-ai","version":1,"trees":{"g":{"root":{"type":"sequence","children":[{"type":"set","key":"seen","value":1},{"type":"action","name":"log","text":"thinking"},{"type":"wait","seconds":100}]}}}})", &err));
  sys.set_document("g.ignisai", std::move(sd));
  ai::AIAgent ag;
  std::strcpy(ag.file, "g.ignisai"); std::strcpy(ag.tree, "g");
  CHECK(d.set_component(guard, d.ai.agent, &ag));
  {
    Simulation sim(d);
    sim.set_ai(&sys);
    for (int i = 0; i < 30; ++i) sim.step(IgnisInput{}, nullptr);
    const Entity g = d.find(guard);
    const ai::AIAgent* live = d.world.get<ai::AIAgent>(g);
    CHECK(live->ticks >= 25 && live->status == 2);
    const ai::Blackboard* bb = sys.blackboard(g);
    CHECK(bb && bb->number("seen") == 1 && bb->has("self_pos"));
    CHECK(!sys.log.empty() && sys.log.back() == "thinking");
    const ai::Runner* r = sys.runner(g);
    CHECK(r && r->tree() && r->info(0).active);
  }
  CHECK(d.world.get<ai::AIAgent>(d.find(guard))->ticks == 0);   // restored: the simulated outputs are gone
  sys.forget();
  CHECK(sys.agent_count() == 0);
  std::puts("test_ai_editor: ok");
  return 0;
}
