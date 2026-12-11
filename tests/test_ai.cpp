// AI core: blackboard, checks, every node kind, reactive aborts, state machines, loading errors.
#include <cstdio>
#include <string>

#include "ai/ai.h"
#include "check.h"
using namespace ignis::ai;

static Document doc_of(const std::string& trees, std::string* err = nullptr) {
  Document d;
  std::string e;
  const bool ok = d.load_text("{\"format\":\"ignis-ai\",\"version\":1,\"trees\":" + trees + "}", &e);
  if (err) *err = e;
  else if (!ok) { std::fprintf(stderr, "load failed: %s\n", e.c_str()); CHECK(ok); }
  return d;
}
struct Rig {
  Document d;
  Blackboard bb;
  ActionRegistry reg;
  Runner run;
  double time = 0;
  std::vector<std::string> log;
  explicit Rig(const std::string& trees, const char* name = "t") : d(doc_of(trees)) {
    run.set_tree(d.find(name), 7);
    reg.add("ok", [this](ActionCall& c) { if (c.phase == Phase::Update) log.push_back("ok"); return Status::Success; });
    reg.add("bad", [this](ActionCall& c) { if (c.phase == Phase::Update) log.push_back("bad"); return Status::Failure; });
    reg.add("busy", [this](ActionCall& c) {
      std::string id = c.args.find("id") ? c.args.find("id")->as_string() : "busy";
      log.push_back(c.phase == Phase::Abort ? "abort " + id : (c.first ? "start " : "run ") + id);
      return Status::Running;
    });
  }
  Status tick(float dt = 0.1f) { time += dt; TickContext c; c.bb = &bb; c.actions = &reg; c.dt = dt; c.time = time; return run.tick(c); }
  void reset() { TickContext c; c.bb = &bb; c.actions = &reg; run.reset(&c); }
  std::string joined() const { std::string s; for (auto& l : log) s += l + ","; return s; }
};

int main() {
  // ---- blackboard + checks ----
  {
    Blackboard bb;
    bb.set_number("hp", 5); bb.set_bool("alert", true); bb.set_text("mode", "idle");
    const float p[3] = {1, 2, 3}; bb.set_vec3("goal", p);
    bb.set_entity("target", 42);
    CHECK(bb.number("hp") == 5 && bb.boolean("alert") && bb.text("mode") == "idle" && bb.entity("target") == 42);
    float q[3]; CHECK(bb.vec3("goal", q) && q[2] == 3);
    CHECK(!bb.vec3("hp", q));
    const uint32_t rev = bb.revision();
    bb.set_number("hp", 5);
    CHECK(bb.revision() == rev);          // same value: no change
    bb.set_number("hp", 6);
    CHECK(bb.revision() != rev);
    Check c; c.key = "hp"; c.op = Check::Op::Gt; c.value = Value::number(5);
    CHECK(evaluate(c, bb));
    c.op = Check::Op::Le; CHECK(!evaluate(c, bb));
    c.key = "missing"; c.op = Check::Op::Eq; c.value = Value::number(1); CHECK(!evaluate(c, bb));
    c.op = Check::Op::Ne; CHECK(evaluate(c, bb));
    c.op = Check::Op::Unset; CHECK(evaluate(c, bb));
    Check t; t.key = "mode"; t.op = Check::Op::Eq; t.value = Value::text("idle"); CHECK(evaluate(t, bb));
    Check o; o.key = "hp"; o.op = Check::Op::Gt; o.other = "alert"; CHECK(evaluate(o, bb));   // 6 > true(1)
    CHECK(bb.erase("hp") && !bb.has("hp") && !bb.erase("hp"));
  }

  // ---- sequence / selector ----
  {
    Rig r(R"({"t":{"root":{"type":"sequence","children":[{"type":"action","name":"ok"},{"type":"action","name":"bad"},{"type":"action","name":"ok"}]}}})");
    CHECK(r.tick() == Status::Failure && r.joined() == "ok,bad,");
    Rig s(R"({"t":{"root":{"type":"selector","children":[{"type":"action","name":"bad"},{"type":"action","name":"ok"},{"type":"action","name":"ok"}]}}})");
    CHECK(s.tick() == Status::Success && s.joined() == "bad,ok,");
  }
  // memory: a running child is resumed, earlier ones are not re-run
  {
    Rig r(R"({"t":{"root":{"type":"sequence","children":[{"type":"action","name":"ok"},{"type":"action","name":"busy"}]}}})");
    CHECK(r.tick() == Status::Running);
    CHECK(r.tick() == Status::Running);
    CHECK(r.joined() == "ok,start busy,run busy,");
  }
  // reactive: the condition is re-checked and the running branch is aborted when it stops holding
  {
    Rig r(R"({"t":{"root":{"type":"sequence","reactive":true,"children":[{"type":"condition","checks":["go"]},{"type":"action","name":"busy"}]}}})");
    r.bb.set_bool("go", true);
    CHECK(r.tick() == Status::Running);
    CHECK(r.tick() == Status::Running);
    r.bb.set_bool("go", false);
    CHECK(r.tick() == Status::Failure);
    CHECK(r.joined() == "start busy,run busy,abort busy,");
    r.bb.set_bool("go", true);
    CHECK(r.tick() == Status::Running && r.log.back() == "start busy");   // restarts from scratch
  }
  // reactive selector: a higher priority branch takes over
  {
    Rig r(R"({"t":{"root":{"type":"selector","reactive":true,"children":[
      {"type":"if","checks":["danger"],"child":{"type":"action","name":"busy","id":"flee"}},
      {"type":"action","name":"busy","id":"patrol"}]}}})");
    CHECK(r.tick() == Status::Running);
    r.bb.set_bool("danger", true);
    CHECK(r.tick() == Status::Running);
    r.bb.set_bool("danger", false);
    CHECK(r.tick() == Status::Running);
    CHECK(r.joined() == "start patrol,start flee,abort patrol,abort flee,start patrol,");
  }

  // ---- parallel ----
  {
    Rig all(R"({"t":{"root":{"type":"parallel","children":[{"type":"action","name":"ok"},{"type":"action","name":"busy"}]}}})");
    CHECK(all.tick() == Status::Running);
    Rig any(R"({"t":{"root":{"type":"parallel","policy":"any","children":[{"type":"action","name":"busy"},{"type":"action","name":"ok"}]}}})");
    CHECK(any.tick() == Status::Success);
    CHECK(any.joined() == "start busy,ok,abort busy,");
    Rig fl(R"({"t":{"root":{"type":"parallel","children":[{"type":"action","name":"busy"},{"type":"action","name":"bad"}]}}})");
    CHECK(fl.tick() == Status::Failure && fl.joined().find("abort busy") != std::string::npos);
  }

  // ---- decorators ----
  {
    Rig inv(R"({"t":{"root":{"type":"inverter","child":{"type":"action","name":"bad"}}}})");
    CHECK(inv.tick() == Status::Success);
    Rig suc(R"({"t":{"root":{"type":"succeeder","child":{"type":"action","name":"bad"}}}})");
    CHECK(suc.tick() == Status::Success);
    Rig fa(R"({"t":{"root":{"type":"failer","child":{"type":"action","name":"ok"}}}})");
    CHECK(fa.tick() == Status::Failure);
    Rig rep(R"({"t":{"root":{"type":"repeat","count":3,"child":{"type":"action","name":"ok"}}}})");
    CHECK(rep.tick() == Status::Running && rep.tick() == Status::Running && rep.tick() == Status::Success && rep.joined() == "ok,ok,ok,");
    Rig ret(R"({"t":{"root":{"type":"retry","count":2,"child":{"type":"action","name":"bad"}}}})");
    CHECK(ret.tick() == Status::Running && ret.tick() == Status::Failure);
    Rig cd(R"({"t":{"root":{"type":"cooldown","seconds":1,"child":{"type":"action","name":"ok"}}}})");
    CHECK(cd.tick(0.1f) == Status::Success);
    CHECK(cd.tick(0.1f) == Status::Failure);
    int waited = 0;
    while (cd.tick(0.1f) == Status::Failure && waited < 50) ++waited;
    CHECK(waited >= 8 && waited <= 10);   // about a second of cooling down
    Rig to(R"({"t":{"root":{"type":"timeout","seconds":0.35,"child":{"type":"action","name":"busy"}}}})");
    CHECK(to.tick() == Status::Running && to.tick() == Status::Running && to.tick() == Status::Running && to.tick() == Status::Failure);
    CHECK(to.joined().find("abort busy") != std::string::npos);
    Rig w(R"({"t":{"root":{"type":"wait","seconds":0.25}}})");
    CHECK(w.tick() == Status::Running && w.tick() == Status::Running && w.tick() == Status::Success);
  }

  // ---- if (non-reactive) and set ----
  {
    Rig r(R"({"t":{"blackboard":{"n":1},"root":{"type":"sequence","children":[
      {"type":"set","key":"n","op":"add","value":2},
      {"type":"set","key":"copy","from":"n"},
      {"type":"set","key":"where","value":[1,2,3]},
      {"type":"set","key":"name","value":"bob"},
      {"type":"set","key":"gone","value":1},
      {"type":"set","key":"gone","op":"erase"},
      {"type":"if","checks":[{"key":"n","op":"==","value":3}],"reactive":false,"child":{"type":"action","name":"ok"}}]}}})");
    for (const auto& kv : r.d.find("t")->defaults.all()) r.bb.set(kv.first, kv.second);
    CHECK(r.tick() == Status::Success);
    CHECK(r.bb.number("n") == 3 && r.bb.number("copy") == 3 && r.bb.text("name") == "bob" && !r.bb.has("gone"));
    float p[3]; CHECK(r.bb.vec3("where", p) && p[1] == 2);
    CHECK(r.joined() == "ok,");
  }

  // ---- random: weights pick only the weighted child ----
  {
    Rig r(R"({"t":{"root":{"type":"random","weights":[0,1],"children":[{"type":"action","name":"bad"},{"type":"action","name":"ok"}]}}})");
    for (int i = 0; i < 20; ++i) CHECK(r.tick() == Status::Success);
    CHECK(r.joined().find("bad") == std::string::npos);
    Rig u(R"({"t":{"root":{"type":"random","children":[{"type":"action","name":"bad"},{"type":"action","name":"ok"}]}}})");
    int ok = 0;
    for (int i = 0; i < 200; ++i) ok += u.tick() == Status::Success;
    CHECK(ok > 60 && ok < 140);
  }

  // ---- state machine ----
  {
    Rig r(R"({"t":{"root":{"type":"state_machine","state_key":"state","initial":"patrol",
      "any":[{"to":"dead","checks":[{"key":"hp","op":"<=","value":0}]}],
      "states":[
        {"name":"patrol","node":{"type":"action","name":"busy","id":"patrol"},"transitions":[{"to":"chase","checks":["sees"]}]},
        {"name":"chase","node":{"type":"action","name":"busy","id":"chase"},"transitions":[{"to":"search","checks":["!sees"]}]},
        {"name":"search","node":{"type":"action","name":"busy","id":"search"},"transitions":[{"to":"chase","checks":["sees"]},{"to":"patrol","after":0.35}]},
        {"name":"dead","final":true,"node":{"type":"action","name":"ok"}}]}}})");
    r.bb.set_number("hp", 3);
    CHECK(r.tick() == Status::Running && r.bb.text("state") == "patrol");
    r.bb.set_bool("sees", true);
    r.tick(); CHECK(r.bb.text("state") == "chase");
    r.bb.set_bool("sees", false);
    r.tick(); CHECK(r.bb.text("state") == "search");
    r.tick(); r.tick(); CHECK(r.bb.text("state") == "search");
    r.tick(); r.tick(); CHECK(r.bb.text("state") == "patrol");     // 0.35 s elapsed in search
    CHECK(r.joined().find("abort patrol") != std::string::npos && r.joined().find("abort chase") != std::string::npos && r.joined().find("abort search") != std::string::npos);
    CHECK(r.run.state_name(r.d.find("t")->root) == "patrol");
    r.bb.set_number("hp", 0);
    CHECK(r.tick() == Status::Success && r.bb.text("state") == "dead");   // final state finished
    // on-finish transitions
    Rig f(R"({"t":{"root":{"type":"state_machine","states":[
      {"name":"a","node":{"type":"action","name":"ok"},"transitions":[{"to":"b","on":"success"}]},
      {"name":"b","node":{"type":"action","name":"bad"},"transitions":[{"to":"a","on":"failure"}]}]}}})");
    f.tick(); CHECK(f.run.state_name(f.d.find("t")->root) == "a");
    f.tick(); CHECK(f.run.state_name(f.d.find("t")->root) == "b");
    f.tick(); CHECK(f.run.state_name(f.d.find("t")->root) == "a");
  }

  // ---- subtrees are inlined; the tree can be reset (aborting actions) ----
  {
    Rig r(R"({"t":{"root":{"type":"sequence","children":[{"type":"subtree","tree":"inner"},{"type":"action","name":"busy","id":"after"}]}},
              "inner":{"root":{"type":"action","name":"ok"}}})");
    CHECK(r.tick() == Status::Running && r.joined() == "ok,start after,");
    r.reset();
    CHECK(r.log.back() == "abort after");
    CHECK(r.tick() == Status::Running && r.log.back() == "ok" == false);   // restarts: ok, start after
    CHECK(r.joined().find("ok,start after,abort after,ok,start after,") != std::string::npos);
  }

  // ---- unknown actions fail and are remembered; fallback gets them ----
  {
    Rig r(R"({"t":{"root":{"type":"action","name":"mystery"}}})");
    CHECK(r.tick() == Status::Failure && r.reg.missing.count("mystery") == 1);
    r.reg.set_fallback([](ActionCall& c) { return c.name == "mystery" ? Status::Success : Status::Failure; });
    CHECK(r.tick() == Status::Success);
  }

  // ---- debug info ----
  {
    Rig r(R"({"t":{"root":{"type":"sequence","children":[{"type":"action","name":"ok"},{"type":"action","name":"busy"}]}}})");
    r.tick();
    CHECK(r.run.info(0).active && r.run.info(0).last == Status::Running && r.run.info(1).last == Status::Success && r.run.info(2).active);
    CHECK(r.run.info(2).stamp == r.run.ticks());
  }

  // ---- load errors ----
  {
    const char* bad[] = {
      R"({"t":{"root":{"type":"nonsense"}}})",
      R"({"t":{}})",
      R"({"t":{"root":{"type":"sequence","children":[]}}})",
      R"({"t":{"root":{"type":"sequence","children":[{"type":"inverter"}]}}})",
      R"({"t":{"root":{"type":"subtree","tree":"t"}}})",
      R"({"a":{"root":{"type":"subtree","tree":"b"}},"b":{"root":{"type":"subtree","tree":"a"}}})",
      R"({"t":{"root":{"type":"condition","checks":[{"key":"x","op":"~~"}]}}})",
      R"({"t":{"root":{"type":"condition","checks":[{"key":"x","op":"<"}]}}})",
      R"({"t":{"root":{"type":"state_machine","states":[{"name":"a","node":{"type":"wait"},"transitions":[{"to":"zzz","after":1}]}]}}})",
      R"({"t":{"root":{"type":"state_machine","states":[{"name":"a","node":{"type":"wait"},"transitions":[{"to":"a"}]}]}}})",
      R"({"t":{"root":{"type":"cooldown","child":{"type":"wait"}}}})",
      R"({"t":{"root":{"type":"set","key":"k"}}})",
      R"({"t":{"root":{"type":"random","weights":[1],"children":[{"type":"wait"},{"type":"wait"}]}}})",
      R"({"t":{"root":{"type":"action"}}})",
    };
    for (const char* b : bad) { std::string e; Document d = doc_of(b, &e); CHECK(!e.empty()); CHECK(d.names().empty()); }
    Document d; std::string e;
    CHECK(!d.load_text("not json", &e) && !e.empty());
    CHECK(!d.load_text(R"({"format":"other","version":1,"trees":{}})", &e));
    CHECK(!d.load_text(R"({"format":"ignis-ai","version":2,"trees":{}})", &e));
    // a failed load leaves the previous contents
    Document good = doc_of(R"({"t":{"root":{"type":"wait"}}})");
    CHECK(!good.load_text("{}", &e) && good.find("t"));
  }

  // ---- document round trip and editing ----
  {
    Document d = doc_of(R"({"t":{"root":{"type":"wait","seconds":2}}})");
    Document d2;
    std::string e;
    CHECK(d2.load(d.to_json(), &e) && d2.find("t") && d2.find("t")->nodes[0].seconds == 2);
    CHECK(d.set_tree("u", ignis::json::Value::parse(R"({"root":{"type":"subtree","tree":"t"}})"), &e) && d.find("u")->nodes[0].kind == Kind::Wait);
    CHECK(!d.set_tree("t", ignis::json::Value::parse(R"({"root":{"type":"subtree","tree":"u"}})"), &e));   // would make a cycle
    CHECK(d.find("t")->nodes[0].kind == Kind::Wait);
  }

  // ---- fuzz: garbage documents never crash ----
  {
    const std::string seedtxt = R"({"format":"ignis-ai","version":1,"trees":{"t":{"root":{"type":"sequence","children":[{"type":"wait","seconds":1},{"type":"if","checks":["a"],"child":{"type":"action","name":"x"}}]}}}})";
    uint32_t s = 12345;
    for (int i = 0; i < 3000; ++i) {
      std::string m = seedtxt;
      for (int k = 0; k < 3; ++k) { s = s * 1664525u + 1013904223u; m[(s >> 8) % m.size()] = static_cast<char>(32 + (s >> 20) % 90); }
      Document d; std::string e;
      d.load_text(m, &e);
    }
  }
  std::puts("test_ai: ok");
  return 0;
}
