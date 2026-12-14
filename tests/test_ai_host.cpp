// Game AI through the script host ABI (IgnisHost::ai_*): blackboard get/set/erase, sounds, agent info, tree switching, graceful refusal, the action bridge.
#include <cmath>
#include <cstdio>
#include <cstring>

#include "ai/ai_scene.h"
#include "check.h"
#include "script/script_host.h"
#include "script/script_runtime.h"
using namespace ignis;

int main() {
  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  SceneSchema schema;
  const ai::AIComponents ac = ai::register_ai_components(world, schema);
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);
  CHECK(host.size >= offsetof(IgnisHost, ai_set_tree) + sizeof(void*));

  IgnisEntity none{~0u, 0};
  IgnisAiValue v{};
  CHECK(host.ai_bb_get(host.user, none, "x", &v) == 0);                    // no AISystem yet: refused
  CHECK(host.ai_bb_set(host.user, none, "x", &v) != IGNIS_OK);
  const float pos[3] = {0, 0, 0};
  CHECK(host.ai_emit_sound(host.user, pos, 5.f, none) != IGNIS_OK);

  ai::AISystem sys(ac);
  hs.ai = &sys;
  // a guard that watches a thief
  Transform gt; gt.position[0] = 0;
  ai::AIAgent agent; std::strcpy(agent.tree, "t");
  ai::AIPerception per; per.sight_range = 20; per.sight_angle = 180; per.interval = 0.02f; per.hearing_range = 15; per.hear_hold = 1.f;
  Entity guard = world.create(gt, agent, per);
  Transform tt; tt.position[2] = -6;
  ai::AITarget tg;
  Entity thief = world.create(tt, tg);
  ai::Document d;
  std::string err;
  CHECK(d.load_text(R"({"format":"ignis-ai","version":1,"trees":{"t":{"blackboard":{"alert":2},"root":{"type":"wait","seconds":100}},"u":{"root":{"type":"set","key":"mode","value":"u"}}}})", &err));
  sys.set_document("", std::move(d));
  const IgnisEntity ge{guard.index, guard.generation}, te{thief.index, thief.generation};
  CHECK(host.ai_bb_get(host.user, ge, "alert", &v) == 0);                   // no blackboard before the first tick
  ignis_propagate_transforms(cworld);
  sys.update(world, 0.05f, ai::AIInputs{});

  // tree defaults + perception keys are visible
  CHECK(host.ai_bb_get(host.user, ge, "alert", &v) == 1 && v.type == 2 && v.number == 2);
  CHECK(host.ai_bb_get(host.user, ge, "has_target", &v) == 1 && v.type == 1 && v.number == 1);
  CHECK(host.ai_bb_get(host.user, ge, "target", &v) == 1 && v.type == 4 && v.entity.index == te.index && v.entity.generation == te.generation);
  CHECK(host.ai_bb_get(host.user, ge, "target_pos", &v) == 1 && v.type == 3 && std::fabs(v.vec[2] + 6) < 1e-3f);
  CHECK(host.ai_bb_get(host.user, ge, "nope", &v) == 0 && host.ai_bb_get(host.user, ge, nullptr, &v) == 0);

  // set / erase of every value type
  IgnisAiValue w{};
  w.type = 2; w.number = 7.5;
  CHECK(host.ai_bb_set(host.user, ge, "n", &w) == IGNIS_OK && host.ai_bb_get(host.user, ge, "n", &v) == 1 && v.number == 7.5);
  w = {}; w.type = 3; w.vec[0] = 1; w.vec[1] = 2; w.vec[2] = 3;
  CHECK(host.ai_bb_set(host.user, ge, "p", &w) == IGNIS_OK && host.ai_bb_get(host.user, ge, "p", &v) == 1 && v.type == 3 && v.vec[1] == 2);
  w = {}; w.type = 5; std::strcpy(w.text, "hello");
  CHECK(host.ai_bb_set(host.user, ge, "s", &w) == IGNIS_OK && host.ai_bb_get(host.user, ge, "s", &v) == 1 && v.type == 5 && std::strcmp(v.text, "hello") == 0);
  w = {}; w.type = 4; w.entity = te;
  CHECK(host.ai_bb_set(host.user, ge, "e", &w) == IGNIS_OK && host.ai_bb_get(host.user, ge, "e", &v) == 1 && v.type == 4 && v.entity.index == te.index);
  w = {}; w.type = 1; w.number = 1;
  CHECK(host.ai_bb_set(host.user, ge, "b", &w) == IGNIS_OK && host.ai_bb_get(host.user, ge, "b", &v) == 1 && v.type == 1);
  CHECK(host.ai_bb_erase(host.user, ge, "n") == IGNIS_OK && host.ai_bb_get(host.user, ge, "n", &v) == 0 && host.ai_bb_erase(host.user, ge, "n") != IGNIS_OK);
  CHECK(host.ai_bb_set(host.user, te, "x", &w) != IGNIS_OK);                // the thief has no AIAgent / blackboard
  CHECK(host.ai_bb_set(host.user, ge, "", &w) != IGNIS_OK);

  // agent info
  IgnisAiAgentInfo info{};
  CHECK(host.ai_agent_info(host.user, ge, &info) == 1 && info.status == 2 && info.visible == 1 && info.has_target == 1 && info.target.index == te.index && info.since_seen == 0);
  CHECK(std::fabs(info.last_seen[2] + 6) < 1e-3f && info.distance > 5.f);
  CHECK(host.ai_agent_info(host.user, te, &info) == 0);

  // sounds
  const float near[3] = {3, 0, 0}, far[3] = {0, 0, 40};
  CHECK(host.ai_emit_sound(host.user, far, 100.f, none) == IGNIS_OK);
  CHECK(host.ai_emit_sound(host.user, near, 0.f, none) != IGNIS_OK);        // silence is refused
  sys.update(world, 0.05f, ai::AIInputs{});
  CHECK(host.ai_agent_info(host.user, ge, &info) == 1 && info.heard == 0);  // beyond the guard's hearing range
  CHECK(host.ai_emit_sound(host.user, near, 10.f, none) == IGNIS_OK);
  sys.update(world, 0.05f, ai::AIInputs{});
  CHECK(host.ai_agent_info(host.user, ge, &info) == 1 && info.heard == 1 && std::fabs(info.last_heard[0] - 3) < 1e-3f);
  CHECK(host.ai_bb_get(host.user, ge, "heard_pos", &v) == 1);

  // switching trees
  CHECK(host.ai_set_tree(host.user, ge, nullptr, "u") == IGNIS_OK);
  sys.update(world, 0.05f, ai::AIInputs{});
  CHECK(host.ai_bb_get(host.user, ge, "mode", &v) == 1 && v.type == 5 && std::strcmp(v.text, "u") == 0);
  CHECK(host.ai_set_tree(host.user, ge, "other.ignisai", "zzz") == IGNIS_OK);
  CHECK(std::strcmp(world.get<ai::AIAgent>(guard)->file, "other.ignisai") == 0 && std::strcmp(world.get<ai::AIAgent>(guard)->tree, "zzz") == 0);
  CHECK(host.ai_set_tree(host.user, te, nullptr, "u") != IGNIS_OK && host.ai_set_tree(host.user, ge, nullptr, nullptr) != IGNIS_OK);

  // the action bridge: with no plugin loaded an unknown action fails (and is reported once)
  {
    ai::Document d2;
    CHECK(d2.load_text(R"({"format":"ignis-ai","version":1,"trees":{"a":{"root":{"type":"action","name":"shoot","range":8}}}})", &err));
    sys.set_document("bridge.ignisai", std::move(d2));
    ai::AIAgent a2; std::strcpy(a2.file, "bridge.ignisai"); std::strcpy(a2.tree, "a");
    Entity shooter = world.create(Transform{}, a2);
    IgnisHost h2{};
    ScriptRuntime rt(cworld, h2);
    host_bridge_ai(hs, sys, rt);
    sys.update(world, 0.05f, ai::AIInputs{});
    CHECK(world.get<ai::AIAgent>(shooter)->status == 0 && !rt.running());
  }
  ignis_world_destroy(cworld);
  std::puts("test_ai_host: ok");
  return 0;
}
