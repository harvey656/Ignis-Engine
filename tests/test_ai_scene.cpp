// AI in the ECS: components load from scene JSON, trees drive NavAgents, perception (sight cone, occlusion, hearing, memory), blackboard values, actions.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "ai/ai_scene.h"
#include "check.h"
#include "scene/transform.h"
using namespace ignis;
using namespace ignis::ai;

struct Rig {
  World world;
  SceneSchema schema;
  CoreComponents core;
  nav::NavComponents nc;
  AIComponents ac;
  PhysicsWorld physics;
  std::unique_ptr<nav::NavSystem> nav;
  std::unique_ptr<AISystem> ai;
  Rig() {
    core = register_core_components(world, schema);
    nc = nav::register_nav_components(world, schema);
    ac = register_ai_components(world, schema);
    nav = std::make_unique<nav::NavSystem>(nc);
    ai = std::make_unique<AISystem>(ac);
  }
  void load(const char* scene) {
    scene_from_string(world, schema, scene);
  }
  void step(float dt = 1.f / 30.f) {
    propagate_transforms(world);
    ai->update(world, dt, AIInputs{nav.get(), &physics});
    nav->update(world, dt, nav::NavInputs{nullptr, &physics});
  }
  void run(float seconds) { for (float t = 0; t < seconds; t += 1.f / 30.f) step(); }
  Entity named(const char* n) {
    Entity out;
    world.each<Name>([&](Entity e, Name& nm) { if (std::strcmp(nm.text, n) == 0) out = e; });
    return out;
  }
  Transform* tf(const char* n) { return world.get<Transform>(named(n)); }
};

static const char* kGround = R"({"components":{"Name":{"text":"ground"},"Transform":{"position":[0,-0.5,0],"scale":[60,1,60]},"Collider":{"shape":0,"size":[0.5,0.5,0.5]}}})";

int main() {
  // ---- the scene loads the components ----
  {
    Rig r;
    r.load(R"({"format":"ignis-scene","version":1,"entities":[
      {"components":{"Name":{"text":"a"},"AIAgent":{"file":"x.ignisai","tree":"guard","interval":0.2},"AIPerception":{"sight_range":12,"sight_angle":90},"AITarget":{"team":2,"noise":3}}}]})");
    Entity a = r.named("a");
    const AIAgent* ag = r.world.get<AIAgent>(a);
    CHECK(ag && std::string(ag->file) == "x.ignisai" && std::string(ag->tree) == "guard" && ag->interval == 0.2f);
    const AIPerception* p = r.world.get<AIPerception>(a);
    CHECK(p && p->sight_range == 12 && p->sight_angle == 90 && p->hearing_range == 20 && !p->target.valid());
    const AITarget* t = r.world.get<AITarget>(a);
    CHECK(t && t->team == 2 && t->noise == 3 && t->visibility == 1);
  }

  // ---- a tree walks an agent to a point (move_to) and logs ----
  {
    Rig r;
    std::string scene = std::string(R"({"format":"ignis-scene","version":1,"entities":[
      {"components":{"Name":{"text":"navmesh"},"Transform":{"position":[0,4,0]},"NavMesh":{"size":[60,20,60]}}},)") + kGround + R"(,
      {"components":{"Name":{"text":"bot"},"Transform":{"position":[-10,0,0]},"NavAgent":{"speed":5},"AIAgent":{"tree":"walk"}}}]})";
    r.load(scene.c_str());
    Document d;
    std::string err;
    CHECK(d.load_text(R"({"format":"ignis-ai","version":1,"trees":{"walk":{"root":{"type":"sequence","children":[
      {"type":"action","name":"move_to","to":[10,0,5],"range":0.5},{"type":"action","name":"log","text":"arrived"},{"type":"wait","seconds":100}]}}}})", &err));
    r.ai->set_document("", std::move(d));
    r.run(8);
    Transform* t = r.tf("bot");
    CHECK(std::fabs(t->position[0] - 10) < 1.0f && std::fabs(t->position[2] - 5) < 1.0f);
    CHECK(!r.ai->log.empty() && r.ai->log.back() == "arrived");
    CHECK(r.world.get<AIAgent>(r.named("bot"))->status == 2 && r.world.get<AIAgent>(r.named("bot"))->ticks > 10);
    const Blackboard* bb = r.ai->blackboard(r.named("bot"));
    CHECK(bb && bb->has("self_pos") && bb->has("self"));
  }

  // ---- perception: cone, range, occlusion, memory ----
  {
    Rig r;
    std::string scene = std::string(R"({"format":"ignis-scene","version":1,"entities":[)") + kGround + R"(,
      {"components":{"Name":{"text":"guard"},"Transform":{"position":[0,0,0]},"AIAgent":{"tree":"idle"},"AIPerception":{"sight_range":15,"sight_angle":90,"near_range":0,"memory":1.0,"interval":0.05}}},
      {"components":{"Name":{"text":"hero"},"Transform":{"position":[0,0,-8]},"AITarget":{"team":1}}}]})";
    r.load(scene.c_str());
    Document d; std::string err;
    CHECK(d.load_text(R"({"format":"ignis-ai","version":1,"trees":{"idle":{"root":{"type":"wait","seconds":1000}}}})", &err));
    r.ai->set_document("", std::move(d));
    Entity g = r.named("guard"), h = r.named("hero");
    r.run(0.3f);
    AIPerception* p = r.world.get<AIPerception>(g);
    CHECK(p->visible == 1 && p->target == h);   // straight ahead (-Z), 8 m
    const Blackboard* bb = r.ai->blackboard(g);
    CHECK(bb->boolean("visible") && bb->boolean("has_target") && std::fabs(bb->number("target_dist") - 8.16) < 0.1);
    float tp[3]; CHECK(bb->vec3("target_pos", tp) && std::fabs(tp[2] + 8) < 0.01f);
    // behind the guard: outside the cone, but still remembered for `memory` seconds
    r.tf("hero")->position[2] = 8;
    r.run(0.3f);
    CHECK(p->visible == 0 && p->target == h && p->since_seen > 0);
    CHECK(r.ai->blackboard(g)->boolean("has_target") && !r.ai->blackboard(g)->boolean("visible"));
    r.run(1.2f);
    CHECK(!p->target.valid() && !r.ai->blackboard(g)->boolean("has_target") && !r.ai->blackboard(g)->has("target_pos"));   // forgotten
    // out of range
    r.tf("hero")->position[2] = -20;
    r.run(0.3f);
    CHECK(p->visible == 0);
    // a visibility factor shrinks the range, a near radius ignores the cone
    r.tf("hero")->position[2] = -10;
    r.world.get<AITarget>(h)->visibility = 0.5f;
    r.run(0.3f);
    CHECK(p->visible == 0);
    r.world.get<AITarget>(h)->visibility = 1.f;
    r.run(0.3f);
    CHECK(p->visible == 1);
    r.tf("hero")->position[2] = 2;
    r.run(0.3f);
    CHECK(p->visible == 0);
    p->near_range = 3.f;
    r.run(0.3f);
    CHECK(p->visible == 1);
    // a wall in between blocks the view
    p->near_range = 0;
    r.tf("hero")->position[2] = -8;
    r.run(0.3f);
    CHECK(p->visible == 1);
    r.load(R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Name":{"text":"wall"},"Transform":{"position":[0,1.5,-4],"scale":[6,3,0.5]},"Collider":{"shape":0,"size":[0.5,0.5,0.5]}}}]})");
    r.run(0.3f);
    CHECK(p->visible == 0);
    // team mask
    r.world.get<AITarget>(h)->team = 4;
    r.world.remove<Collider>(r.named("wall"));
    r.run(0.3f);
    CHECK(p->visible == 1);
    p->target_mask = 1;
    r.run(0.3f);
    CHECK(p->visible == 0);
  }

  // ---- hearing: events and constant noise, range, hold time ----
  {
    Rig r;
    std::string scene = std::string(R"({"format":"ignis-scene","version":1,"entities":[)") + kGround + R"(,
      {"components":{"Name":{"text":"guard"},"Transform":{"position":[0,0,0]},"AIAgent":{"tree":"idle"},"AIPerception":{"sight_range":0,"hearing_range":10,"hear_hold":0.5,"interval":0.05}}},
      {"components":{"Name":{"text":"thief"},"Transform":{"position":[0,0,30]},"AITarget":{"team":1,"noise":0}}}]})";
    r.load(scene.c_str());
    Document d; std::string err;
    CHECK(d.load_text(R"({"format":"ignis-ai","version":1,"trees":{"idle":{"root":{"type":"wait","seconds":1000}}}})", &err));
    r.ai->set_document("", std::move(d));
    Entity g = r.named("guard");
    r.run(0.2f);
    CHECK(!r.ai->blackboard(g)->boolean("heard"));
    const float far[3] = {0, 0, 25}, near[3] = {6, 0, 0};
    r.ai->emit_sound(far, 40.f);                    // loud, but beyond the guard's own hearing range
    r.run(0.2f);
    CHECK(!r.ai->blackboard(g)->boolean("heard"));
    r.ai->emit_sound(near, 4.f);                    // too quiet for 6 m
    r.run(0.2f);
    CHECK(!r.ai->blackboard(g)->boolean("heard"));
    r.ai->emit_sound(near, 8.f);
    r.run(0.1f);
    float hp[3];
    CHECK(r.ai->blackboard(g)->boolean("heard") && r.ai->blackboard(g)->vec3("heard_pos", hp) && std::fabs(hp[0] - 6) < 1e-3f);
    CHECK(r.world.get<AIPerception>(g)->heard == 1);
    r.run(0.8f);
    CHECK(!r.ai->blackboard(g)->boolean("heard"));   // held for 0.5 s
    // constant noise of a target
    r.tf("thief")->position[2] = 5;
    r.world.get<AITarget>(r.named("thief"))->noise = 7.f;
    r.run(0.2f);
    CHECK(r.ai->blackboard(g)->boolean("heard"));
    r.tf("thief")->position[2] = 9;
    r.run(1.0f);
    CHECK(!r.ai->blackboard(g)->boolean("heard"));   // 9 m > noise 7
    // the emit_sound action: a sound from the agent itself is not heard by it
    float own[3] = {0, 0, 0};
    r.ai->emit_sound(own, 5.f, g);
    r.run(0.2f);
    CHECK(!r.ai->blackboard(g)->boolean("heard"));
  }

  // ---- chase with a state machine: patrol -> chase (sees) -> search (lost) -> patrol ----
  {
    Rig r;
    std::string scene = std::string(R"({"format":"ignis-scene","version":1,"entities":[
      {"components":{"Name":{"text":"navmesh"},"Transform":{"position":[0,4,0]},"NavMesh":{"size":[60,20,60]}}},)") + kGround + R"(,
      {"components":{"Name":{"text":"wp_0"},"Transform":{"position":[-12,0,-10]}}},
      {"components":{"Name":{"text":"wp_1"},"Transform":{"position":[12,0,-10]}}},
      {"components":{"Name":{"text":"guard"},"Transform":{"position":[-12,0,-10],"rotation":[0,0.7071068,0,0.7071068]},"NavAgent":{"speed":4},"AIAgent":{"tree":"guard"},
        "AIPerception":{"sight_range":14,"sight_angle":120,"memory":2,"interval":0.05}}},
      {"components":{"Name":{"text":"hero"},"Transform":{"position":[0,0,20]},"AITarget":{"team":1}}}]})";
    r.load(scene.c_str());
    Document d; std::string err;
    CHECK(d.load_text(R"({"format":"ignis-ai","version":1,"trees":{"guard":{"root":{"type":"state_machine","state_key":"state","initial":"patrol",
      "states":[
        {"name":"patrol","node":{"type":"sequence","children":[{"type":"action","name":"patrol_next","prefix":"wp_","key":"patrol_point"},{"type":"action","name":"move_to","key":"patrol_point","range":1},{"type":"wait","seconds":0.3}]},
         "transitions":[{"to":"chase","checks":["visible"]}]},
        {"name":"chase","node":{"type":"action","name":"move_to","key":"target","range":2.5},"transitions":[{"to":"search","checks":["!has_target"]}]},
        {"name":"search","node":{"type":"sequence","children":[{"type":"action","name":"move_to","key":"target_pos"},{"type":"wait","seconds":0.5}]},"transitions":[{"to":"chase","checks":["visible"]},{"to":"patrol","after":3}]}]}}}})", &err));
    r.ai->set_document("", std::move(d));
    Entity g = r.named("guard");
    r.run(3);
    CHECK(r.ai->blackboard(g)->text("state") == "patrol");
    CHECK(r.tf("guard")->position[0] > -11.5f);                 // it is patrolling towards wp_1
    // the hero steps in front of the guard: it chases (and stops near it)
    Transform* ht = r.tf("hero");
    ht->position[0] = r.tf("guard")->position[0] + 9;           // the guard faces +X when walking to wp_1
    ht->position[2] = r.tf("guard")->position[2];
    r.run(0.5f);
    CHECK(r.ai->blackboard(g)->text("state") == "chase");
    r.run(5);
    const float* gp = r.tf("guard")->position;
    CHECK(std::sqrt((gp[0] - ht->position[0]) * (gp[0] - ht->position[0]) + (gp[2] - ht->position[2]) * (gp[2] - ht->position[2])) < 3.5f);
    // the hero is gone: memory runs out, the guard searches, then goes back to patrolling
    ht->position[2] = 40;
    r.run(2.5f);
    CHECK(r.ai->blackboard(g)->text("state") == "search" || r.ai->blackboard(g)->text("state") == "patrol");
    r.run(6);
    CHECK(r.ai->blackboard(g)->text("state") == "patrol");
  }

  // ---- load problems are reported; reload swaps trees in place ----
  {
    Rig r;
    r.load(R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Name":{"text":"a"},"Transform":{},"AIAgent":{"file":"does-not-exist.ignisai","tree":"t"}}}]})");
    r.run(0.2f);
    CHECK(!r.ai->log.empty() && r.ai->log[0].find("does-not-exist.ignisai") != std::string::npos);
    Document d; std::string err;
    CHECK(d.load_text(R"({"format":"ignis-ai","version":1,"trees":{"t":{"blackboard":{"k":1},"root":{"type":"action","name":"log","text":"one"}}}})", &err));
    r.ai->set_document("does-not-exist.ignisai", std::move(d));
    r.run(0.2f);
    CHECK(r.ai->log.back() == "one" && r.ai->blackboard(r.named("a"))->number("k") == 1);
    Document d2;
    CHECK(d2.load_text(R"({"format":"ignis-ai","version":1,"trees":{"t":{"root":{"type":"action","name":"log","text":"two"}}}})", &err));
    r.ai->set_document("does-not-exist.ignisai", std::move(d2));
    r.run(0.2f);
    CHECK(r.ai->log.back() == "two");
    r.world.destroy(r.named("a"));
    r.run(0.1f);
    CHECK(r.ai->agent_count() == 0);
    // an unknown action is reported once and fails
    Rig q;
    q.load(R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Name":{"text":"a"},"Transform":{},"AIAgent":{"tree":"t"}}}]})");
    Document d3;
    CHECK(d3.load_text(R"({"format":"ignis-ai","version":1,"trees":{"t":{"root":{"type":"action","name":"teleport"}}}})", &err));
    q.ai->set_document("", std::move(d3));
    q.run(0.3f);
    int told = 0;
    for (const auto& l : q.ai->log) told += l.find("teleport") != std::string::npos;
    CHECK(told == 1 && q.world.get<AIAgent>(q.named("a"))->status == 0);
  }
  std::puts("test_ai_scene: ok");
  return 0;
}
