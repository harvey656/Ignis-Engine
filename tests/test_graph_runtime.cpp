// Visual scripts in the script runtime (script/graph_system.h): ScriptGraph components start and update, engine nodes (transforms, names,
// events between entities, triggers), errors and missing files, hot reload, and instances going away with their entity or component.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#include "check.h"
#include "physics/physics.h"
#include "script/script_host.h"
#include "script/script_runtime.h"
#include "script_graph/graph_component.h"

using namespace ignis;
namespace fs = std::filesystem;

static Name named(const char* s) { Name n; std::snprintf(n.text, sizeof n.text, "%s", s); return n; }
static ScriptGraph graph(const char* file) { ScriptGraph g; std::snprintf(g.file, sizeof g.file, "%s", file); return g; }
static bool logged(const GraphSystem& gs, const char* text) {
  for (const std::string& l : gs.log()) if (l.find(text) != std::string::npos) return true;
  return false;
}
static void save(const fs::path& dir, const char* name, const sg::Graph& g) {
  std::string err;
  CHECK(sg::save((dir / name).string(), g, &err));
}

// Start: Print("hello " + GetName()); Update: Translate(self, step)
static sg::Graph mover(float step) {
  sg::Graph g;
  const uint32_t s = g.add("Start"), p = g.add("Print"), ap = g.add("Append"), nm = g.add("GetName");
  g.set_input(ap, "A", sg::Value::string("hello "));
  CHECK(g.connect(s, "Out", p, "In") && g.connect(nm, "Name", ap, "B") && g.connect(ap, "Result", p, "Text"));
  const uint32_t u = g.add("Update"), tr = g.add("Translate");
  g.set_input(tr, "Offset", sg::Value::vec3(step, 0, 0));
  CHECK(g.connect(u, "Out", tr, "In"));
  return g;
}

int main() {
  register_engine_nodes();   // before building graphs that use them
  const fs::path dir = fs::temp_directory_path() / "ignis_graph_runtime_test";
  fs::remove_all(dir);
  fs::create_directories(dir);

  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  World& world = cpp_world(cworld);
  CHECK(cpp_schema(cworld).find("ScriptGraph") != kInvalidComponent);   // registered with the core components
  SceneAssets assets;
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  fill_host(host, hs);

  // pack / unpack
  CHECK(GraphSystem::pack({IGNIS_NO_ENTITY, 0}) == 0 && GraphSystem::unpack(0).index == IGNIS_NO_ENTITY);
  CHECK(GraphSystem::unpack(GraphSystem::pack({5, 3})).index == 5 && GraphSystem::unpack(GraphSystem::pack({5, 3})).generation == 3);
  CHECK(GraphSystem::pack({0, 0}) != 0);

  save(dir, "mover.igscript", mover(0.5f));
  {  // door: CustomEvent Open -> SetPosition(0, 3, 0)
    sg::Graph g;
    const uint32_t ev = g.add("CustomEvent"), sp = g.add("SetPosition");
    g.set_prop(ev, "Name", sg::Value::string("Open"));
    g.set_input(sp, "Position", sg::Value::vec3(0, 3, 0));
    CHECK(g.connect(ev, "Out", sp, "In"));
    save(dir, "door.igscript", g);
  }
  {  // switch: Start -> SendEvent(FindEntity("door"), "Open"); LookAt (0,0,-5) from its own position
    sg::Graph g;
    const uint32_t s = g.add("Start"), se = g.add("SendEvent"), fe = g.add("FindEntity"), la = g.add("LookAt");
    g.set_input(fe, "Name", sg::Value::string("door"));
    g.set_input(se, "Event", sg::Value::string("Open"));
    g.set_input(la, "Point", sg::Value::vec3(5, 0, 0));
    CHECK(g.connect(s, "Out", se, "In") && g.connect(fe, "Entity", se, "Target") && g.connect(se, "Out", la, "In"));
    save(dir, "switch.igscript", g);
  }
  {  // trigger: TriggerEnter -> Print("entered: " + GetName(Other))
    sg::Graph g;
    const uint32_t ev = g.add("TriggerEnter"), p = g.add("Print"), ap = g.add("Append"), nm = g.add("GetName");
    g.set_input(ap, "A", sg::Value::string("entered: "));
    CHECK(g.connect(ev, "Out", p, "In") && g.connect(ev, "Other", nm, "Target") && g.connect(nm, "Name", ap, "B") && g.connect(ap, "Result", p, "Text"));
    save(dir, "trigger.igscript", g);
  }
  {  // broken: an unknown variable
    sg::Graph g;
    const uint32_t gv = g.add("GetVariable");
    g.set_prop(gv, "Name", sg::Value::string("Nope"));
    save(dir, "broken.igscript", g);
  }

  ScriptRuntime rt(cworld, host);
  GraphSystem& gs = rt.graphs();
  gs.set_base_dir(dir.generic_string());
  const IgnisInput in{};

  const Entity m = world.create(Transform{}, named("mover"), graph("mover.igscript"));
  Transform dt;
  dt.position[1] = 0.f;
  const Entity door = world.create(dt, named("door"), graph("door.igscript"));
  const Entity sw = world.create(Transform{}, named("switch"), graph("switch.igscript"));
  const Entity bad = world.create(Transform{}, graph("broken.igscript"));
  const Entity missing = world.create(Transform{}, graph("nothing_here.igscript"));
  ScriptGraph off = graph("mover.igscript");
  off.enabled = 0;
  const Entity disabled = world.create(Transform{}, off);
  // a trigger box and a ball overlapping it
  Collider tc; tc.trigger = 1;
  RigidBody st; st.type = uint32_t(BodyType::Static);
  const Entity trig = world.create(Transform{}, tc, st, named("zone"), graph("trigger.igscript"));
  Transform bt; bt.position[1] = 0.2f;
  Collider bc; bc.shape = uint32_t(ColliderShape::Sphere); bc.size[0] = 0.25f;
  const Entity ball = world.create(bt, bc, RigidBody{}, named("ball"));
  (void)ball;

  rt.update(0.1f, in);
  CHECK(gs.instance_count() == 4);   // mover, door, switch, zone; not the broken, missing or disabled ones
  CHECK(world.get<ScriptGraph>(m)->status == 1 && world.get<ScriptGraph>(bad)->status == 2 && world.get<ScriptGraph>(missing)->status == 2);
  CHECK(world.get<ScriptGraph>(disabled)->status == 0);
  CHECK(logged(gs, "hello mover"));
  CHECK(logged(gs, "there is no variable \"Nope\"") && logged(gs, "nothing_here.igscript"));
  CHECK(std::fabs(world.get<Transform>(m)->position[0] - 0.5f) < 1e-5f);   // Start, then the first Update
  CHECK(world.get<Transform>(door)->position[1] == 3.f);                  // the switch's Start opened the door
  {  // LookAt +X: forward (-Z) turned to +X
    const float* q = world.get<Transform>(sw)->rotation;
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float fx = -(2 * (x * z + w * y)), fz = -(1 - 2 * (x * x + y * y));   // R * (0,0,-1)
    CHECK(std::fabs(fx - 1.f) < 1e-4f && std::fabs(fz) < 1e-4f);
  }
  rt.update(0.1f, in);
  CHECK(std::fabs(world.get<Transform>(m)->position[0] - 1.0f) < 1e-5f);

  // triggers: a physics step reports the overlap, the next update delivers it
  hs.physics.update(world, 1.f / 60.f);
  rt.update(1.f / 60.f, in);
  hs.physics.update(world, 0.f);   // no step
  CHECK(logged(gs, "entered: ball"));
  (void)trig;

  // hot reload: a new step; the graph restarts (Start prints again)
  save(dir, "mover.igscript", mover(2.f));
  fs::last_write_time(dir / "mover.igscript", fs::last_write_time(dir / "mover.igscript") + std::chrono::seconds(2));
  const size_t hellos = [&] { size_t n = 0; for (const std::string& l : gs.log()) n += l.find("hello mover") != std::string::npos; return n; }();
  rt.update(0.6f, in);   // the file poll runs every half second
  CHECK(gs.reload_count() == 1 && logged(gs, "reloaded"));
  {
    size_t n = 0;
    for (const std::string& l : gs.log()) n += l.find("hello mover") != std::string::npos;
    CHECK(n == hellos + 1);
  }
  const float x0 = world.get<Transform>(m)->position[0];
  rt.update(0.1f, in);
  CHECK(std::fabs(world.get<Transform>(m)->position[0] - (x0 + 2.f)) < 1e-4f);

  // a reload with errors keeps the last good version running
  {
    sg::Graph g = mover(2.f);
    const uint32_t gv = g.add("GetVariable");
    g.set_prop(gv, "Name", sg::Value::string("Missing"));
    save(dir, "mover.igscript", g);
    fs::last_write_time(dir / "mover.igscript", fs::last_write_time(dir / "mover.igscript") + std::chrono::seconds(4));
  }
  rt.update(0.6f, in);
  CHECK(gs.reload_count() == 1 && logged(gs, "keeps running the last version"));
  CHECK(world.get<ScriptGraph>(m)->status == 2 && gs.instance(IgnisEntity{m.index, m.generation}));

  // instances go with their component, their entity, or when disabled
  world.get<ScriptGraph>(sw)->enabled = 0;
  world.destroy(door);
  rt.update(0.1f, in);
  CHECK(!gs.instance(IgnisEntity{sw.index, sw.generation}) && !gs.instance(IgnisEntity{door.index, door.generation}));
  CHECK(gs.instance_count() == 2);
  world.remove<ScriptGraph>(m);
  rt.update(0.1f, in);
  CHECK(gs.instance_count() == 1);

  {  // the trigger event arrived once (frames without a physics step report nothing again)
    size_t n = 0;
    for (const std::string& l : gs.log()) n += l.find("entered: ball") != std::string::npos;
    CHECK(n == 1);
  }
  rt.shutdown();
  CHECK(gs.instance_count() == 0);
  ignis_world_destroy(cworld);
  fs::remove_all(dir);
  std::printf("graph runtime: ok\n");
  return 0;
}
