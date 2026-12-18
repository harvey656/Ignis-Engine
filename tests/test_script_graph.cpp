// Visual scripting core (script_graph/script_graph.h): editing rules, the .igscript round trip, compile errors, and the interpreter
// (events, flow nodes, variables, delays, custom events, the step limit, vector math, deterministic random, host-registered nodes).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "script_graph/script_graph.h"

using namespace ignis;
using namespace ignis::sg;

static bool has_error(const Program& p, uint32_t node, const char* text) {
  for (const Diagnostic& d : p.errors)
    if ((node == 0 || d.node == node) && d.message.find(text) != std::string::npos) return true;
  return false;
}

struct Run {
  std::shared_ptr<const Program> prog;
  std::unique_ptr<Instance> inst;
  std::vector<std::string> lines;
  explicit Run(const Graph& g, uint64_t seed = 7) {
    prog = compile(g);
    for (const Diagnostic& d : prog->errors) std::printf("compile error (node %u): %s\n", d.node, d.message.c_str());
    CHECK(prog->ok);
    inst = std::make_unique<Instance>(prog, 42, seed);
    inst->set_log([this](const std::string& l) { lines.push_back(l); });
  }
};

static Variable var(const char* name, Value v) { return {name, v.type, v}; }

int main() {
  // ---- library ----
  CHECK(find_def("Branch") && !find_def("Branch")->pure());
  CHECK(find_def("Add") && find_def("Add")->pure());
  CHECK(find_def("Start")->event);
  for (const NodeDef& d : node_library()) {
    if (!d.fn && !d.event && d.type != "SetVariable") std::printf("no fn: %s\n", d.type.c_str());
    CHECK(d.fn || d.event || d.type == "SetVariable");
  }

  // ---- editing rules ----
  {
    Graph g;
    const uint32_t s = g.add("Start"), p = g.add("Print"), b = g.add("Branch"), a = g.add("Add"), m = g.add("Multiply");
    CHECK(g.add("NoSuchNode") == 0);
    CHECK(g.connect(s, "Out", p, "In"));
    CHECK(!g.connect(s, "Out", a, "A"));         // exec to data
    CHECK(!g.connect(a, "Result", p, "In"));     // data to exec
    CHECK(g.connect(s, "Out", b, "In"));         // an exec output takes one link: replaces Start -> Print
    CHECK(g.links.size() == 1 && g.links[0].to == b);
    CHECK(g.connect(a, "Result", m, "A"));
    CHECK(!g.connect(m, "Result", a, "A"));      // a loop through pure nodes
    CHECK(g.connect(a, "Result", p, "Text"));    // numbers convert to text
    const uint32_t mk = g.add("MakeVec3");
    CHECK(!g.connect(mk, "Vector", b, "Condition"));   // Vec3 is no Bool
    CHECK(g.connect(m, "Result", p, "Text"));    // a data input takes one link
    CHECK(g.link_into(p, uint32_t(g.input_index(p, "Text")))->from == m);
    g.remove(m);
    CHECK(!g.link_into(p, uint32_t(g.input_index(p, "Text"))));
    CHECK(g.set_input(p, "Text", Value::string("hi")) && g.find(p)->inputs[1].s == "hi");
    CHECK(!g.set_input(p, "Nope", Value::number(1)));
  }

  // ---- Start / Print, JSON round trip ----
  {
    Graph g;
    g.variables.push_back(var("Count", Value::integer(3)));
    const uint32_t s = g.add("Start", 10, 20), p = g.add("Print", 200, 20), ap = g.add("Append"), gv = g.add("GetVariable");
    g.set_prop(gv, "Name", Value::string("Count"));
    g.set_input(ap, "A", Value::string("count = "));
    CHECK(g.connect(s, "Out", p, "In"));
    CHECK(g.connect(gv, "Value", ap, "B"));
    CHECK(g.connect(ap, "Result", p, "Text"));
    {
      Run r(g);
      r.inst->start();
      CHECK(r.lines.size() == 1 && r.lines[0] == "count = 3");
    }
    const std::string text = to_json(g).dump();
    Graph h;
    std::string err, warn;
    CHECK(from_json(json::Value::parse(text), &h, &err, &warn));
    CHECK(warn.empty());
    CHECK(h.nodes.size() == g.nodes.size() && h.links.size() == g.links.size() && h.variables.size() == 1);
    CHECK(h.find(p)->x == 200.f && h.next_id == g.next_id);
    CHECK(to_json(h).dump() == text);
    Run r(h);
    r.inst->start();
    CHECK(r.lines.size() == 1 && r.lines[0] == "count = 3");

    // unknown types and pins are dropped with warnings; broken files fail
    const char* odd = R"({"format":"ignis-script-graph","version":1,"nodes":[{"id":1,"type":"Start"},{"id":2,"type":"Teleport"},
      {"id":3,"type":"Print","inputs":{"Text":"x","Bogus":1}}],"links":[{"from":1,"out":"Out","to":2,"in":"In"},{"from":1,"out":"Out","to":3,"in":"In"}]})";
    warn.clear();
    CHECK(from_json(json::Value::parse(odd), &h, &err, &warn));
    CHECK(warn.find("Teleport") != std::string::npos && warn.find("Bogus") != std::string::npos);
    CHECK(h.nodes.size() == 2 && h.links.size() == 1 && h.next_id == 4);
    CHECK(!from_json(json::Value::parse(R"({"nodes":[{"id":1,"type":"Start"},{"id":1,"type":"Start"}]})"), &h, &err));
    CHECK(err.find("unique") != std::string::npos);
    CHECK(!from_json(json::Value::parse(R"([1,2])"), &h, &err));
  }

  // ---- compile errors ----
  {
    Graph g;
    const uint32_t s1 = g.add("Start"), s2 = g.add("Start");
    const uint32_t gv = g.add("GetVariable");
    g.set_prop(gv, "Name", Value::string("Missing"));
    const uint32_t ce = g.add("CustomEvent");
    g.set_prop(ce, "Name", Value::string(""));
    const uint32_t add = g.add("Add"), mk = g.add("MakeVec3"), tx = g.add("Text");
    CHECK(g.connect(mk, "Vector", add, "A"));
    // Text into an Any input: allowed by connect (Any), refused by the compiler
    CHECK(g.connect(tx, "Value", add, "B"));
    g.nodes.push_back({99, "Ghost", 0, 0, {}, {}});
    auto p = compile(g);
    CHECK(!p->ok);
    CHECK(has_error(*p, s2, "twice") || has_error(*p, s1, "twice"));
    CHECK(has_error(*p, gv, "no variable \"Missing\""));
    CHECK(has_error(*p, ce, "needs a name"));
    CHECK(has_error(*p, add, "do not agree"));
    CHECK(has_error(*p, 99, "unknown node type"));
    Instance i(p);
    CHECK(!i.fire("Start"));
    // a pure loop written into a file is caught by the compiler
    Graph l;
    const uint32_t a = l.add("Add"), b = l.add("Add");
    l.links.push_back({a, 0, b, 0});
    l.links.push_back({b, 0, a, 0});
    CHECK(has_error(*compile(l), 0, "loop through pure nodes"));
  }

  // ---- Update accumulates, Branch ----
  {
    Graph g;
    g.variables.push_back(var("Total", Value::number(0)));
    g.variables.push_back(var("Big", Value::boolean(false)));
    const uint32_t up = g.add("Update"), set = g.add("SetVariable"), get = g.add("GetVariable"), add = g.add("Add");
    g.set_prop(set, "Name", Value::string("Total"));
    g.set_prop(get, "Name", Value::string("Total"));
    CHECK(g.connect(up, "Out", set, "In"));
    CHECK(g.connect(get, "Value", add, "A"));
    CHECK(g.connect(up, "DeltaTime", add, "B"));
    CHECK(g.connect(add, "Result", set, "Value"));
    const uint32_t br = g.add("Branch"), gt = g.add("Greater"), setb = g.add("SetVariable");
    g.set_prop(setb, "Name", Value::string("Big"));
    g.set_input(setb, "Value", Value::boolean(true));
    g.set_input(gt, "B", Value::number(1.0f));
    CHECK(g.connect(set, "Out", br, "In"));
    CHECK(g.connect(set, "Value", gt, "A"));   // an impure node's output: its last value
    CHECK(g.connect(gt, "Result", br, "Condition"));
    CHECK(g.connect(br, "True", setb, "In"));
    Run r(g);
    for (int k = 0; k < 4; ++k) r.inst->update(0.25f);
    CHECK(std::fabs(r.inst->get("Total").f - 1.0f) < 1e-5f && !r.inst->get("Big").b);
    r.inst->update(0.25f);
    CHECK(r.inst->get("Big").b);
    CHECK(std::fabs(r.inst->time() - 1.25f) < 1e-5f);
    CHECK(r.inst->set("Total", Value::integer(7)) && r.inst->get("Total").f == 7.f);
    CHECK(!r.inst->set("Nope", Value::integer(1)));
  }

  // ---- Sequence order, ForLoop sum, DoOnce, FlipFlop ----
  {
    Graph g;
    g.variables.push_back(var("Sum", Value::integer(0)));
    const uint32_t s = g.add("Start"), seq = g.add("Sequence");
    const uint32_t p0 = g.add("Print"), p1 = g.add("Print"), p3 = g.add("Print");
    g.set_input(p0, "Text", Value::string("first"));
    g.set_input(p1, "Text", Value::string("second"));
    g.set_input(p3, "Text", Value::string("done"));
    const uint32_t loop = g.add("ForLoop"), set = g.add("SetVariable"), get = g.add("GetVariable"), add = g.add("Add");
    g.set_input(loop, "First", Value::integer(1));
    g.set_input(loop, "Last", Value::integer(10));
    g.set_prop(set, "Name", Value::string("Sum"));
    g.set_prop(get, "Name", Value::string("Sum"));
    CHECK(g.connect(s, "Out", seq, "In"));
    CHECK(g.connect(seq, "Then 0", p0, "In"));
    CHECK(g.connect(p0, "Out", loop, "In"));
    CHECK(g.connect(loop, "Loop Body", set, "In"));
    CHECK(g.connect(get, "Value", add, "A"));
    CHECK(g.connect(loop, "Index", add, "B"));
    CHECK(g.connect(add, "Result", set, "Value"));
    CHECK(g.connect(seq, "Then 1", p1, "In"));
    CHECK(g.connect(seq, "Then 3", p3, "In"));   // Then 2 is skipped
    // DoOnce and FlipFlop driven by a custom event
    const uint32_t ev = g.add("CustomEvent"), once = g.add("DoOnce"), po = g.add("Print"), ff = g.add("FlipFlop"), pa = g.add("Print"),
                   pb = g.add("Print"), seq2 = g.add("Sequence");
    g.set_prop(ev, "Name", Value::string("Tick"));
    g.set_input(po, "Text", Value::string("once"));
    g.set_input(pa, "Text", Value::string("A"));
    g.set_input(pb, "Text", Value::string("B"));
    CHECK(g.connect(ev, "Out", seq2, "In"));
    CHECK(g.connect(seq2, "Then 0", once, "In"));
    CHECK(g.connect(once, "Completed", po, "In"));
    CHECK(g.connect(seq2, "Then 1", ff, "In"));
    CHECK(g.connect(ff, "A", pa, "In"));
    CHECK(g.connect(ff, "B", pb, "In"));
    Run r(g);
    r.inst->start();
    CHECK(r.lines.size() == 3 && r.lines[0] == "first" && r.lines[1] == "second" && r.lines[2] == "done");
    CHECK(r.inst->get("Sum").type == Type::Int && r.inst->get("Sum").i == 55);
    r.lines.clear();
    for (int k = 0; k < 3; ++k) CHECK(r.inst->fire("Tick"));
    CHECK((r.lines == std::vector<std::string>{"once", "A", "B", "A"}));
    CHECK(!r.inst->fire("Nope"));
  }

  // ---- Delay, CallEvent ----
  {
    Graph g;
    const uint32_t s = g.add("Start"), d = g.add("Delay"), p = g.add("Print"), call = g.add("CallEvent"), ev = g.add("CustomEvent"), pe = g.add("Print");
    g.set_input(d, "Duration", Value::number(0.5f));
    g.set_input(p, "Text", Value::string("later"));
    g.set_prop(call, "Name", Value::string("Hello"));
    g.set_prop(ev, "Name", Value::string("Hello"));
    g.set_input(pe, "Text", Value::string("hello"));
    CHECK(g.connect(s, "Out", call, "In"));
    CHECK(g.connect(call, "Out", d, "In"));
    CHECK(g.connect(d, "Completed", p, "In"));
    CHECK(g.connect(ev, "Out", pe, "In"));
    // an Update that keeps retriggering the delay: ignored while it waits
    const uint32_t up = g.add("Update");
    CHECK(g.connect(up, "Out", d, "In"));
    Run r(g);
    r.inst->start();
    CHECK(r.lines.size() == 1 && r.lines[0] == "hello" && r.inst->pending_delays() == 1);
    r.inst->update(0.2f);
    r.inst->update(0.2f);
    CHECK(r.lines.size() == 1 && r.inst->pending_delays() == 1);
    r.inst->update(0.2f);   // t = 0.6: the delay is due (and Update starts a new one)
    CHECK(r.lines.size() == 2 && r.lines[1] == "later");
    CHECK(r.inst->pending_delays() == 1);

    // a custom event calling itself stops at the nesting limit
    Graph rec;
    const uint32_t e = rec.add("CustomEvent"), c = rec.add("CallEvent");
    rec.set_prop(e, "Name", Value::string("Again"));
    rec.set_prop(c, "Name", Value::string("Again"));
    CHECK(rec.connect(e, "Out", c, "In"));
    Run rr(rec);
    rr.inst->fire("Again");
    CHECK(!rr.inst->runtime_errors().empty() && rr.inst->runtime_errors()[0].find("too deeply") != std::string::npos);
  }

  // ---- the step limit ----
  {
    Graph g;
    const uint32_t s = g.add("Start"), w = g.add("WhileLoop"), p = g.add("Print");
    g.set_input(w, "Condition", Value::boolean(true));
    CHECK(g.connect(s, "Out", w, "In"));
    CHECK(g.connect(w, "Loop Body", p, "In"));
    Run r(g);
    r.inst->start();
    CHECK(!r.inst->runtime_errors().empty() && r.inst->runtime_errors().back().find("endless loop") != std::string::npos);
    CHECK(r.lines.size() < Instance::kMaxSteps);
    // the next fire starts with a fresh budget
    const size_t before = r.inst->runtime_errors().size();
    r.inst->start();
    CHECK(r.inst->runtime_errors().size() == before + 1);
  }

  // ---- vectors, Any typing, conversions, random ----
  {
    Graph g;
    g.variables.push_back(var("V", Value::vec3(0, 0, 0)));
    g.variables.push_back(var("L", Value::number(0)));
    g.variables.push_back(var("I", Value::integer(0)));
    const uint32_t s = g.add("Start"), mk = g.add("MakeVec3"), mul = g.add("Multiply"), setv = g.add("SetVariable"), len = g.add("Length"),
                   setl = g.add("SetVariable"), seti = g.add("SetVariable"), idiv = g.add("Divide");
    g.set_input(mk, "X", Value::number(3));
    g.set_input(mk, "Y", Value::number(4));
    g.set_input(mul, "B", Value::number(2));   // broadcast onto the vector
    g.set_prop(setv, "Name", Value::string("V"));
    g.set_prop(setl, "Name", Value::string("L"));
    g.set_prop(seti, "Name", Value::string("I"));
    g.set_input(idiv, "A", Value::integer(7));
    g.set_input(idiv, "B", Value::integer(2));
    CHECK(g.connect(s, "Out", setv, "In"));
    CHECK(g.connect(mk, "Vector", mul, "A"));
    CHECK(g.connect(mul, "Result", setv, "Value"));
    CHECK(g.connect(setv, "Out", setl, "In"));
    CHECK(g.connect(setv, "Value", len, "Vector"));
    CHECK(g.connect(len, "Length", setl, "Value"));
    CHECK(g.connect(setl, "Out", seti, "In"));
    CHECK(g.connect(idiv, "Result", seti, "Value"));
    Run r(g);
    r.inst->start();
    const Value v = r.inst->get("V");
    CHECK(v.type == Type::Vec3 && v.v[0] == 6.f && v.v[1] == 8.f && v.v[2] == 0.f);
    CHECK(std::fabs(r.inst->get("L").f - 10.f) < 1e-5f);
    CHECK(r.inst->get("I").i == 3);   // Int / Int stays an Int
    CHECK(r.prog->nodes[1].out_types.size() == 1);

    CHECK(Value::integer(3).as(Type::String).s == "3" && Value::number(2.5f).as(Type::Int).i == 2 && Value::boolean(true).as(Type::Float).f == 1.f);
    CHECK(can_convert(Type::Int, Type::Float) && !can_convert(Type::Vec3, Type::Float) && !can_convert(Type::String, Type::Int));
    CHECK(Value::integer(2) == Value::number(2.f));

    // the same seed gives the same numbers
    Instance a(r.prog, 1, 123), b(r.prog, 1, 123), c(r.prog, 1, 124);
    bool differ = false;
    for (int k = 0; k < 16; ++k) {
      const float x = a.random01(), y = b.random01(), z = c.random01();
      CHECK(x == y && x >= 0.f && x < 1.f);
      differ |= x != z;
    }
    CHECK(differ);
  }

  // ---- a host node ----
  {
    struct Host { int hits = 0; };
    register_node({"Poke", "Test", "Counts on the host.", {{"In", Type::Exec, {}}, {"Times", Type::Int, Value::integer(1)}}, {{"Out", Type::Exec, {}}}, {}, false,
                   [](Ctx& c) {
                     static_cast<Host*>(c.host())->hits += int(c.in(1).to_int());
                     return 0;
                   }});
    CHECK(find_def("Poke"));
    Graph g;
    const uint32_t s = g.add("Start"), pk = g.add("Poke");
    g.set_input(pk, "Times", Value::integer(5));
    CHECK(g.connect(s, "Out", pk, "In"));
    Host h;
    Run r(g);
    r.inst->set_host(&h);
    r.inst->start();
    CHECK(h.hits == 5 && r.inst->steps() >= 1);
  }

  // ---- functions ----
  {
    Graph g;
    g.functions.push_back({"Double", {{"X", Type::Float, Value::number(0)}}, {{"Y", Type::Float, Value::number(0)}}});
    const uint32_t en = g.add("FunctionEntry"), re = g.add("FunctionReturn"), mul = g.add("Multiply");
    g.set_prop(en, "Name", Value::string("Double"));
    g.set_prop(re, "Name", Value::string("Double"));
    CHECK(g.def(*g.find(en))->outputs.size() == 2 && g.def(*g.find(re))->inputs.size() == 2);
    CHECK(g.connect(en, "Out", re, "In"));
    CHECK(g.connect(en, "X", mul, "A"));
    g.set_input(mul, "B", Value::number(2));
    CHECK(g.connect(mul, "Result", re, "Y"));
    const uint32_t s = g.add("Start"), call = g.add("CallFunction"), p = g.add("Print");
    CHECK(!g.connect(call, "Y", p, "Text"));   // still "MyFunction": no such pin
    g.set_prop(call, "Name", Value::string("Double"));
    CHECK(g.find(call)->inputs.size() == 2);
    g.set_input(call, "X", Value::number(21));
    CHECK(g.connect(s, "Out", call, "In"));
    CHECK(g.connect(call, "Out", p, "In"));
    CHECK(g.connect(call, "Y", p, "Text"));
    {
      Run r(g);
      r.inst->start();
      CHECK(r.lines.size() == 1 && r.lines[0] == "42");
      std::vector<Value> res;
      CHECK(r.inst->call("Double", {Value::number(4)}, &res) && res.size() == 1 && res[0].to_float() == 8.f);
      CHECK(!r.inst->call("Nope", {}, &res));
    }
    // JSON keeps functions and the function nodes' pins and links
    const std::string text = to_json(g).dump();
    Graph h;
    std::string err, warn;
    CHECK(from_json(json::Value::parse(text), &h, &err, &warn));
    CHECK(warn.empty() && h.functions.size() == 1 && h.links.size() == g.links.size());
    CHECK(to_json(h).dump() == text);
    {
      Run r(h);
      r.inst->start();
      CHECK(r.lines.size() == 1 && r.lines[0] == "42");
    }
    // a signature change: the result pin goes, so do its links
    h.functions[0].outputs.clear();
    h.fit_pins();
    CHECK(h.find(re)->inputs.size() == 1 && !h.link_into(re, 1) && !h.link_into(p, 1));
    CHECK(compile(h)->ok);
    // errors: no entry, two entries, unknown function
    Graph b = g;
    b.nodes.erase(std::find_if(b.nodes.begin(), b.nodes.end(), [&](const Node& n) { return n.id == en; }));
    CHECK(has_error(*compile(b), call, "no entry"));
    b = g;
    b.set_prop(b.add("FunctionEntry"), "Name", Value::string("Double"));
    CHECK(has_error(*compile(b), 0, "two entry"));
    b = g;
    b.set_prop(b.add("CallFunction"), "Name", Value::string("Missing"));
    CHECK(has_error(*compile(b), 0, "no function \"Missing\""));
  }
  // a function that calls itself: Fact(N) = N <= 1 ? 1 : N * Fact(N - 1)
  {
    Graph g;
    g.functions.push_back({"Fact", {{"N", Type::Int, Value::integer(0)}}, {{"R", Type::Int, Value::integer(0)}}});
    auto fnode = [&](const char* type) { const uint32_t id = g.add(type); g.set_prop(id, "Name", Value::string("Fact")); return id; };
    const uint32_t en = fnode("FunctionEntry"), br = g.add("Branch"), le = g.add("LessEqual"), one = fnode("FunctionReturn");
    const uint32_t sub = g.add("Subtract"), rec = fnode("CallFunction"), mul = g.add("Multiply"), ret = fnode("FunctionReturn");
    CHECK(g.connect(en, "Out", br, "In"));
    CHECK(g.connect(en, "N", le, "A"));
    g.set_input(le, "B", Value::number(1));
    CHECK(g.connect(le, "Result", br, "Condition"));
    CHECK(g.connect(br, "True", one, "In"));
    g.set_input(one, "R", Value::integer(1));
    CHECK(g.connect(br, "False", rec, "In"));
    CHECK(g.connect(en, "N", sub, "A"));
    g.set_input(sub, "B", Value::number(1));
    CHECK(g.connect(sub, "Result", rec, "N"));
    CHECK(g.connect(rec, "Out", ret, "In"));
    CHECK(g.connect(en, "N", mul, "A"));
    CHECK(g.connect(rec, "R", mul, "B"));
    CHECK(g.connect(mul, "Result", ret, "R"));
    Run r(g);
    std::vector<Value> res;
    CHECK(r.inst->call("Fact", {Value::integer(5)}, &res) && res.size() == 1 && res[0].to_int() == 120);
    CHECK(r.inst->call("Fact", {Value::integer(40)}, &res) && !r.inst->runtime_errors().empty());   // deeper than 32 calls: stopped
  }
  // the newer math nodes
  {
    Graph g;
    const uint32_t s = g.add("Start"), p = g.add("Print"), mr = g.add("MapRange"), ap = g.add("Append"), sg = g.add("Sign"), ce = g.add("Ceil");
    g.set_input(mr, "Value", Value::number(5));
    g.set_input(mr, "InMax", Value::number(10));
    g.set_input(mr, "OutMin", Value::number(100));
    g.set_input(mr, "OutMax", Value::number(200));
    g.set_input(sg, "X", Value::number(-3));
    g.set_input(ce, "X", Value::number(1.2f));
    CHECK(g.connect(s, "Out", p, "In"));
    CHECK(g.connect(mr, "Result", ap, "A"));
    CHECK(g.connect(sg, "Result", ap, "B"));
    CHECK(g.connect(ap, "Result", p, "Text"));
    Run r(g);
    r.inst->start();
    CHECK(r.lines.size() == 1 && r.lines[0] == "150-1");
    (void)ce;
  }

  std::printf("script graph: ok\n");
  return 0;
}
