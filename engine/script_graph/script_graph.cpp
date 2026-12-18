#include "script_graph/script_graph.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>

namespace ignis::sg {

// ---- values -------------------------------------------------------------------------------------------------------------------------------
const char* type_name(Type t) {
  switch (t) {
    case Type::Exec: return "Exec";
    case Type::Any: return "Any";
    case Type::Bool: return "Bool";
    case Type::Int: return "Int";
    case Type::Float: return "Float";
    case Type::Vec3: return "Vec3";
    case Type::Entity: return "Entity";
    case Type::String: return "String";
  }
  return "?";
}

bool type_from_name(const std::string& s, Type* out) {
  for (Type t : {Type::Bool, Type::Int, Type::Float, Type::Vec3, Type::Entity, Type::String})
    if (s == type_name(t)) { *out = t; return true; }
  return false;
}

Value Value::zero(Type t) {
  Value v;
  v.type = t == Type::Any || t == Type::Exec ? Type::Float : t;
  return v;
}

bool can_convert(Type from, Type to) {
  if (from == to || from == Type::Any || to == Type::Any) return true;
  if (to == Type::String) return from != Type::Exec;
  const bool num_from = from == Type::Int || from == Type::Float || from == Type::Bool;
  if ((to == Type::Int || to == Type::Float) && num_from) return true;
  if (to == Type::Vec3 && (from == Type::Int || from == Type::Float)) return true;   // broadcast
  return false;
}

float Value::to_float() const {
  switch (type) {
    case Type::Bool: return b ? 1.f : 0.f;
    case Type::Int: return float(i);
    case Type::Float: return f;
    case Type::Vec3: return v[0];
    default: return 0.f;
  }
}
int64_t Value::to_int() const {
  switch (type) {
    case Type::Bool: return b ? 1 : 0;
    case Type::Int: return i;
    case Type::Float: return std::isfinite(f) ? int64_t(f) : 0;
    default: return 0;
  }
}
bool Value::to_bool() const {
  switch (type) {
    case Type::Bool: return b;
    case Type::Int: return i != 0;
    case Type::Float: return f != 0.f;
    case Type::Entity: return e != 0;
    case Type::String: return !s.empty();
    default: return false;
  }
}
std::string Value::to_string() const {
  char buf[96];
  switch (type) {
    case Type::Bool: return b ? "true" : "false";
    case Type::Int: return std::to_string(i);
    case Type::Float: std::snprintf(buf, sizeof buf, "%g", double(f)); return buf;
    case Type::Vec3: std::snprintf(buf, sizeof buf, "(%g, %g, %g)", double(v[0]), double(v[1]), double(v[2])); return buf;
    case Type::Entity: return e ? "entity " + std::to_string(e) : "none";
    case Type::String: return s;
    default: return "";
  }
}
Value Value::as(Type t) const {
  if (t == type || t == Type::Any || t == Type::Exec) return *this;
  switch (t) {
    case Type::Bool: return boolean(to_bool());
    case Type::Int: return integer(to_int());
    case Type::Float: return number(to_float());
    case Type::Vec3: {
      if (type == Type::Int || type == Type::Float) { const float x = to_float(); return vec3(x, x, x); }
      return zero(Type::Vec3);
    }
    case Type::String: return string(to_string());
    default: return zero(t);
  }
}
bool Value::operator==(const Value& o) const {
  if (type != o.type) {
    const bool na = type == Type::Int || type == Type::Float, nb = o.type == Type::Int || o.type == Type::Float;
    return na && nb && to_float() == o.to_float();
  }
  switch (type) {
    case Type::Bool: return b == o.b;
    case Type::Int: return i == o.i;
    case Type::Float: return f == o.f;
    case Type::Vec3: return v == o.v;
    case Type::Entity: return e == o.e;
    case Type::String: return s == o.s;
    default: return true;
  }
}

// ---- the node library ------------------------------------------------------------------------------------------------------------------
bool NodeDef::pure() const {
  if (event) return false;
  for (const PinDef& p : inputs) if (p.type == Type::Exec) return false;
  for (const PinDef& p : outputs) if (p.type == Type::Exec) return false;
  return true;
}

namespace {
using T = Type;
PinDef ex(const char* n) { return {n, T::Exec, {}}; }
PinDef pin(const char* n, T t, Value d = {}) { if (t != T::Any && d.type != t) d = Value::zero(t); return {n, t, d}; }
PinDef fl(const char* n, float d = 0.f) { return {n, T::Float, Value::number(d)}; }
PinDef in_(const char* n, int64_t d = 0) { return {n, T::Int, Value::integer(d)}; }
PinDef bo(const char* n, bool d = false) { return {n, T::Bool, Value::boolean(d)}; }
PinDef st(const char* n, const char* d = "") { return {n, T::String, Value::string(d)}; }
PinDef any(const char* n, float d = 0.f) { return {n, T::Any, Value::number(d)}; }

// arithmetic on two values of one resolved type (Int, Float or Vec3)
template <class F>
Value arith(const Value& a, const Value& b, F op) {
  if (a.type == T::Int) return Value::integer(int64_t(op(double(a.i), double(b.to_int()))));
  if (a.type == T::Vec3) {
    const Value bb = b.as(T::Vec3);
    return Value::vec3(float(op(a.v[0], bb.v[0])), float(op(a.v[1], bb.v[1])), float(op(a.v[2], bb.v[2])));
  }
  return Value::number(float(op(double(a.to_float()), double(b.to_float()))));
}
template <class F>
Value unary(const Value& a, F op) {
  if (a.type == T::Int) return Value::integer(int64_t(op(double(a.i))));
  if (a.type == T::Vec3) return Value::vec3(float(op(a.v[0])), float(op(a.v[1])), float(op(a.v[2])));
  return Value::number(float(op(double(a.to_float()))));
}
int cmp(Ctx& c, bool (*f)(double, double)) {
  const Value a = c.in(0), b = c.in(1);
  c.out(0, Value::boolean(f(a.to_float(), b.to_float())));
  return 0;
}
float len3(const std::array<float, 3>& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

std::vector<NodeDef>& library() {
  static std::vector<NodeDef> lib = [] {
    std::vector<NodeDef> L;
    auto add = [&](NodeDef d) { L.push_back(std::move(d)); };
    auto ev = [&](const char* type, const char* help, std::vector<PinDef> outs, std::vector<PinDef> props = {}) {
      NodeDef d{type, "Events", help, {}, {}, std::move(props), true, nullptr};
      d.outputs.push_back(ex("Out"));
      for (PinDef& p : outs) d.outputs.push_back(std::move(p));
      add(std::move(d));
    };
    // events
    ev("Start", "Runs once, when the script starts.", {});
    ev("Update", "Runs every frame; DeltaTime is the frame's length in seconds.", {fl("DeltaTime")});
    ev("CustomEvent", "Runs when a Call Event node (or the host) fires its Name.", {}, {st("Name", "MyEvent")});

    // flow
    add({"Branch", "Flow", "Continues from True or False.", {ex("In"), bo("Condition")}, {ex("True"), ex("False")}, {}, false,
         [](Ctx& c) { return c.in(1).to_bool() ? 0 : 1; }});
    add({"Sequence", "Flow", "Runs Then 0, then Then 1, ... each chain to its end (or its first Delay).", {ex("In")},
         {ex("Then 0"), ex("Then 1"), ex("Then 2"), ex("Then 3")}, {}, false, [](Ctx& c) {
           auto& s = c.state();
           if (s.empty()) s.push_back(Value::integer(0));
           int k = c.resume ? int(s[0].i) + 1 : 0;
           const auto& next = c.inst.program().nodes[c.node].next;
           while (k < 4 && next[size_t(k)].node < 0) ++k;   // skip outputs with nothing linked
           if (k >= 4) return -1;
           s[0].i = k;
           c.push_resume();
           return k;
         }});
    add({"ForLoop", "Flow", "Runs Loop Body once for each Index from First to Last (both included), then Completed.",
         {ex("In"), in_("First", 0), in_("Last", 9)}, {ex("Loop Body"), pin("Index", T::Int), ex("Completed")}, {}, false, [](Ctx& c) {
           auto& s = c.state();
           if (s.size() < 2) s.assign(2, Value::integer(0));
           if (!c.resume) { s[0].i = c.in(1).to_int(); s[1].i = c.in(2).to_int(); }
           else ++s[0].i;
           if (s[0].i > s[1].i) return 2;
           c.out(1, Value::integer(s[0].i));
           c.push_resume();
           return 0;
         }});
    add({"WhileLoop", "Flow", "Runs Loop Body while Condition is true (checked before each run), then Completed.", {ex("In"), bo("Condition")},
         {ex("Loop Body"), ex("Completed")}, {}, false, [](Ctx& c) {
           if (!c.in(1).to_bool()) return 1;
           c.push_resume();
           return 0;
         }});
    add({"DoOnce", "Flow", "Lets the first In through, then nothing until Reset.", {ex("In"), ex("Reset")}, {ex("Completed")}, {}, false, [](Ctx& c) {
           auto& s = c.state();
           if (s.empty()) s.push_back(Value::boolean(false));
           if (c.entry == 1) { s[0].b = false; return -1; }
           if (s[0].b) return -1;
           s[0].b = true;
           return 0;
         }});
    add({"FlipFlop", "Flow", "Alternates between A and B, starting with A.", {ex("In")}, {ex("A"), ex("B"), pin("IsA", T::Bool)}, {}, false, [](Ctx& c) {
           auto& s = c.state();
           if (s.empty()) s.push_back(Value::boolean(false));
           s[0].b = !s[0].b;
           c.out(2, Value::boolean(s[0].b));
           return s[0].b ? 0 : 1;
         }});
    add({"Gate", "Flow", "Enter goes on to Exit while the gate is open; Open, Close and Toggle change it.", {ex("Enter"), ex("Open"), ex("Close"), ex("Toggle")},
         {ex("Exit")}, {bo("StartClosed")}, false, [](Ctx& c) {
           auto& s = c.state();
           if (s.empty()) s.push_back(Value::boolean(!c.prop(0).to_bool()));
           switch (c.entry) {
             case 1: s[0].b = true; return -1;
             case 2: s[0].b = false; return -1;
             case 3: s[0].b = !s[0].b; return -1;
             default: return s[0].b ? 0 : -1;
           }
         }});
    add({"Delay", "Flow", "Continues from Completed after Duration seconds; a new In while waiting is ignored.", {ex("In"), fl("Duration", 1.f)},
         {ex("Completed")}, {}, false, [](Ctx& c) {
           auto& s = c.state();
           if (s.empty()) s.push_back(Value::number(-1.f));
           if (s[0].f > c.inst.time()) return -1;   // already waiting
           const float d = std::max(0.f, c.in(1).to_float());
           s[0].f = c.inst.time() + d;
           c.delay(d);
           return -1;
         }});
    add({"CallEvent", "Flow", "Runs the custom event called Name now, then continues.", {ex("In")}, {ex("Out")}, {st("Name", "MyEvent")}, false,
         [](Ctx& c) {
           c.inst.fire(c.prop(0).s);
           return 0;
         }});
    add({"Print", "Flow", "Writes Text to the log.", {ex("In"), st("Text", "Hello")}, {ex("Out")}, {}, false, [](Ctx& c) {
           c.inst.log(c.in(1).to_string());
           return 0;
         }});

    // variables
    add({"GetVariable", "Variables", "The value of the variable called Name.", {}, {any("Value")}, {st("Name", "")}, false, [](Ctx& c) {
           c.out(0, c.state().empty() ? Value() : c.state()[0]);   // (filled by the instance: see pull())
           return 0;
         }});
    add({"SetVariable", "Variables", "Sets the variable called Name; Value passes the new value on.", {ex("In"), any("Value")}, {ex("Out"), any("Value")},
         {st("Name", "")}, false, nullptr});

    // constants and context
    add({"Float", "Constants", "A number.", {}, {fl("Value")}, {fl("Value")}, false, [](Ctx& c) { c.out(0, c.prop(0)); return 0; }});
    add({"Integer", "Constants", "A whole number.", {}, {in_("Value")}, {in_("Value")}, false, [](Ctx& c) { c.out(0, c.prop(0)); return 0; }});
    add({"Boolean", "Constants", "True or false.", {}, {bo("Value")}, {bo("Value")}, false, [](Ctx& c) { c.out(0, c.prop(0)); return 0; }});
    add({"Text", "Constants", "A string.", {}, {st("Value")}, {st("Value")}, false, [](Ctx& c) { c.out(0, c.prop(0)); return 0; }});
    add({"Self", "Context", "The entity this script runs on.", {}, {pin("Entity", T::Entity)}, {}, false,
         [](Ctx& c) { c.out(0, Value::entity(c.inst.self())); return 0; }});
    add({"Time", "Context", "Seconds since the script started.", {}, {fl("Seconds")}, {}, false,
         [](Ctx& c) { c.out(0, Value::number(c.inst.time())); return 0; }});

    // math (Any: Int, Float or Vec3; the widest connected type wins)
    auto bin = [&](const char* type, const char* help, NodeFn fn, float da = 0.f, float db = 0.f) {
      add({type, "Math", help, {any("A", da), any("B", db)}, {any("Result")}, {}, false, fn});
    };
    bin("Add", "A + B", [](Ctx& c) { c.out(0, arith(c.in(0), c.in(1), [](double a, double b) { return a + b; })); return 0; });
    bin("Subtract", "A - B", [](Ctx& c) { c.out(0, arith(c.in(0), c.in(1), [](double a, double b) { return a - b; })); return 0; });
    bin("Multiply", "A * B", [](Ctx& c) { c.out(0, arith(c.in(0), c.in(1), [](double a, double b) { return a * b; })); return 0; }, 1.f, 1.f);
    bin("Divide", "A / B (an integer division by zero gives 0 and an error)", [](Ctx& c) {
          const Value a = c.in(0), b = c.in(1);
          if (a.type == T::Int && b.to_int() == 0) { c.error("integer division by zero"); c.out(0, Value::integer(0)); return 0; }
          c.out(0, arith(a, b, [](double x, double y) { return x / y; }));
          return 0;
        }, 1.f, 1.f);
    bin("Modulo", "The remainder of A / B", [](Ctx& c) {
          const Value a = c.in(0), b = c.in(1);
          if (a.type == T::Int) { const int64_t d = b.to_int(); c.out(0, Value::integer(d ? a.i % d : 0)); return 0; }
          c.out(0, arith(a, b, [](double x, double y) { return y != 0 ? std::fmod(x, y) : 0.0; }));
          return 0;
        }, 0.f, 1.f);
    bin("Min", "The smaller of A and B", [](Ctx& c) { c.out(0, arith(c.in(0), c.in(1), [](double a, double b) { return std::min(a, b); })); return 0; });
    bin("Max", "The larger of A and B", [](Ctx& c) { c.out(0, arith(c.in(0), c.in(1), [](double a, double b) { return std::max(a, b); })); return 0; });
    add({"Negate", "Math", "-X", {any("X")}, {any("Result")}, {}, false, [](Ctx& c) { c.out(0, unary(c.in(0), [](double x) { return -x; })); return 0; }});
    add({"Abs", "Math", "|X|", {any("X")}, {any("Result")}, {}, false, [](Ctx& c) { c.out(0, unary(c.in(0), [](double x) { return std::fabs(x); })); return 0; }});
    add({"Clamp", "Math", "X kept between Min and Max", {any("X"), any("Min", 0.f), any("Max", 1.f)}, {any("Result")}, {}, false, [](Ctx& c) {
           const Value lo = c.in(1), hi = c.in(2);
           c.out(0, arith(arith(c.in(0), lo, [](double a, double b) { return std::max(a, b); }), hi, [](double a, double b) { return std::min(a, b); }));
           return 0;
         }});
    add({"Lerp", "Math", "From A to B by Alpha (0..1)", {any("A"), any("B", 1.f), fl("Alpha", 0.5f)}, {any("Result")}, {}, false, [](Ctx& c) {
           const float t = c.in(2).to_float();
           const Value a = c.in(0), b = c.in(1);
           if (a.type == T::Int) { c.out(0, Value::integer(int64_t(std::lround(double(a.i) + (double(b.to_int()) - double(a.i)) * t)))); return 0; }
           c.out(0, arith(a, b, [t](double x, double y) { return x + (y - x) * t; }));
           return 0;
         }});
    auto f1 = [&](const char* type, const char* help) {
      NodeDef d{type, "Math", help, {fl("X")}, {fl("Result")}, {}, false, nullptr};
      L.push_back(d);
      return &L.back();
    };
    f1("Sin", "sin(X), X in radians")->fn = [](Ctx& c) { c.out(0, Value::number(std::sin(c.in(0).to_float()))); return 0; };
    f1("Cos", "cos(X), X in radians")->fn = [](Ctx& c) { c.out(0, Value::number(std::cos(c.in(0).to_float()))); return 0; };
    f1("Sqrt", "The square root of X (0 below 0)")->fn = [](Ctx& c) { c.out(0, Value::number(std::sqrt(std::max(0.f, c.in(0).to_float())))); return 0; };
    add({"Power", "Math", "Base to the power Exponent", {fl("Base", 2.f), fl("Exponent", 2.f)}, {fl("Result")}, {}, false,
         [](Ctx& c) { c.out(0, Value::number(std::pow(c.in(0).to_float(), c.in(1).to_float()))); return 0; }});
    add({"Floor", "Math", "The largest whole number not above X", {fl("X")}, {pin("Result", T::Int)}, {}, false,
         [](Ctx& c) { c.out(0, Value::integer(int64_t(std::floor(c.in(0).to_float())))); return 0; }});
    add({"Round", "Math", "X to the nearest whole number", {fl("X")}, {pin("Result", T::Int)}, {}, false,
         [](Ctx& c) { c.out(0, Value::integer(int64_t(std::lround(c.in(0).to_float())))); return 0; }});
    add({"RandomFloat", "Math", "A random number from Min to Max (a new one each time it is read)", {fl("Min", 0.f), fl("Max", 1.f)}, {fl("Value")}, {}, false,
         [](Ctx& c) { const float a = c.in(0).to_float(), b = c.in(1).to_float(); c.out(0, Value::number(a + (b - a) * c.inst.random01())); return 0; }});
    add({"RandomInteger", "Math", "A random whole number from Min to Max (both included)", {in_("Min", 0), in_("Max", 9)}, {pin("Value", T::Int)}, {}, false,
         [](Ctx& c) {
           const int64_t a = c.in(0).to_int(), b = c.in(1).to_int();
           const int64_t lo = std::min(a, b), span = std::max(a, b) - lo + 1;
           c.out(0, Value::integer(lo + std::min<int64_t>(span - 1, int64_t(c.inst.random01() * double(span)))));
           return 0;
         }});

    // comparisons and logic
    auto cmpdef = [&](const char* type, const char* help, NodeFn fn) { add({type, "Logic", help, {any("A"), any("B")}, {bo("Result")}, {}, false, fn}); };
    cmpdef("Less", "A < B", [](Ctx& c) { return cmp(c, [](double a, double b) { return a < b; }); });
    cmpdef("LessEqual", "A <= B", [](Ctx& c) { return cmp(c, [](double a, double b) { return a <= b; }); });
    cmpdef("Greater", "A > B", [](Ctx& c) { return cmp(c, [](double a, double b) { return a > b; }); });
    cmpdef("GreaterEqual", "A >= B", [](Ctx& c) { return cmp(c, [](double a, double b) { return a >= b; }); });
    cmpdef("Equal", "A == B (any type)", [](Ctx& c) { c.out(0, Value::boolean(c.in(0) == c.in(1))); return 0; });
    cmpdef("NotEqual", "A != B (any type)", [](Ctx& c) { c.out(0, Value::boolean(!(c.in(0) == c.in(1)))); return 0; });
    add({"And", "Logic", "A and B", {bo("A"), bo("B")}, {bo("Result")}, {}, false, [](Ctx& c) { c.out(0, Value::boolean(c.in(0).to_bool() && c.in(1).to_bool())); return 0; }});
    add({"Or", "Logic", "A or B", {bo("A"), bo("B")}, {bo("Result")}, {}, false, [](Ctx& c) { c.out(0, Value::boolean(c.in(0).to_bool() || c.in(1).to_bool())); return 0; }});
    add({"Not", "Logic", "Not A", {bo("A")}, {bo("Result")}, {}, false, [](Ctx& c) { c.out(0, Value::boolean(!c.in(0).to_bool())); return 0; }});
    add({"Select", "Logic", "A when Condition is true, else B", {bo("Condition"), any("A"), any("B")}, {any("Result")}, {}, false,
         [](Ctx& c) { c.out(0, c.in(0).to_bool() ? c.in(1) : c.in(2)); return 0; }});

    // vectors
    add({"MakeVec3", "Vector", "A vector from X, Y and Z", {fl("X"), fl("Y"), fl("Z")}, {pin("Vector", T::Vec3)}, {}, false,
         [](Ctx& c) { c.out(0, Value::vec3(c.in(0).to_float(), c.in(1).to_float(), c.in(2).to_float())); return 0; }});
    add({"BreakVec3", "Vector", "The components of a vector", {pin("Vector", T::Vec3)}, {fl("X"), fl("Y"), fl("Z")}, {}, false, [](Ctx& c) {
           const Value v = c.in(0);
           for (int k = 0; k < 3; ++k) c.out(k, Value::number(v.v[size_t(k)]));
           return 0;
         }});
    add({"Length", "Vector", "The length of a vector", {pin("Vector", T::Vec3)}, {fl("Length")}, {}, false,
         [](Ctx& c) { c.out(0, Value::number(len3(c.in(0).v))); return 0; }});
    add({"Normalize", "Vector", "The vector scaled to length 1 (zero stays zero)", {pin("Vector", T::Vec3)}, {pin("Result", T::Vec3)}, {}, false, [](Ctx& c) {
           Value v = c.in(0);
           const float l = len3(v.v);
           if (l > 0) for (float& x : v.v) x /= l;
           c.out(0, v);
           return 0;
         }});
    add({"Dot", "Vector", "A . B", {pin("A", T::Vec3), pin("B", T::Vec3)}, {fl("Result")}, {}, false, [](Ctx& c) {
           const Value a = c.in(0), b = c.in(1);
           c.out(0, Value::number(a.v[0] * b.v[0] + a.v[1] * b.v[1] + a.v[2] * b.v[2]));
           return 0;
         }});
    add({"Cross", "Vector", "A x B", {pin("A", T::Vec3), pin("B", T::Vec3)}, {pin("Result", T::Vec3)}, {}, false, [](Ctx& c) {
           const auto a = c.in(0).v, b = c.in(1).v;
           c.out(0, Value::vec3(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]));
           return 0;
         }});
    add({"Distance", "Vector", "How far apart A and B are", {pin("A", T::Vec3), pin("B", T::Vec3)}, {fl("Distance")}, {}, false, [](Ctx& c) {
           const auto a = c.in(0).v, b = c.in(1).v;
           c.out(0, Value::number(len3({a[0] - b[0], a[1] - b[1], a[2] - b[2]})));
           return 0;
         }});

    // functions (their pins follow the function's signature: Graph::def)
    add({"FunctionEntry", "Functions", "Where a function starts; its outputs are the function's parameters.", {}, {ex("Out")}, {st("Name", "MyFunction")}, false,
         [](Ctx&) { return 0; }});
    add({"FunctionReturn", "Functions", "Ends the function; its inputs are the function's results.", {ex("In")}, {}, {st("Name", "MyFunction")}, false,
         [](Ctx& c) {
           c.inst.return_from(c.node);
           return -1;
         }});
    add({"CallFunction", "Functions", "Runs a function of this graph, then continues with its results.", {ex("In")}, {ex("Out")}, {st("Name", "MyFunction")}, false,
         [](Ctx& c) {
           const Program::CNode& cn = c.inst.program().nodes[c.node];
           std::vector<Value> args, res;
           for (size_t i = 1; i < cn.def->inputs.size(); ++i) args.push_back(c.in(int(i)));
           for (size_t o = 1; o < cn.def->outputs.size(); ++o) res.push_back(Value::zero(cn.out_types[o]));
           if (!c.inst.call(c.prop(0).s, args, &res)) c.error("there is no function \"" + c.prop(0).s + "\"");
           for (size_t o = 0; o < res.size(); ++o) c.out(int(o + 1), res[o]);
           return 0;
         }});

    // more math
    add({"MapRange", "Math", "Value moved from the range In Min..In Max to Out Min..Out Max (Clamped: kept inside)",
         {fl("Value"), fl("InMin", 0.f), fl("InMax", 1.f), fl("OutMin", 0.f), fl("OutMax", 1.f), bo("Clamped")}, {fl("Result")}, {}, false, [](Ctx& c) {
           const float v = c.in(0).to_float(), a = c.in(1).to_float(), b = c.in(2).to_float(), x = c.in(3).to_float(), y = c.in(4).to_float();
           float t = b != a ? (v - a) / (b - a) : 0.f;
           if (c.in(5).to_bool()) t = std::clamp(t, 0.f, 1.f);
           c.out(0, Value::number(x + (y - x) * t));
           return 0;
         }});
    add({"Sign", "Math", "-1, 0 or 1", {fl("X")}, {fl("Result")}, {}, false,
         [](Ctx& c) { const float x = c.in(0).to_float(); c.out(0, Value::number(x > 0 ? 1.f : x < 0 ? -1.f : 0.f)); return 0; }});
    add({"Ceil", "Math", "The smallest whole number not below X", {fl("X")}, {pin("Result", T::Int)}, {}, false,
         [](Ctx& c) { c.out(0, Value::integer(int64_t(std::ceil(c.in(0).to_float())))); return 0; }});
    add({"Tan", "Math", "tan(X), X in radians", {fl("X")}, {fl("Result")}, {}, false, [](Ctx& c) { c.out(0, Value::number(std::tan(c.in(0).to_float()))); return 0; }});
    add({"Atan2", "Math", "The angle of the point (X, Y) in radians", {fl("Y"), fl("X", 1.f)}, {fl("Result")}, {}, false,
         [](Ctx& c) { c.out(0, Value::number(std::atan2(c.in(0).to_float(), c.in(1).to_float()))); return 0; }});
    add({"RandomBool", "Math", "True or false, each half the time (a new one each time it is read)", {}, {bo("Value")}, {}, false,
         [](Ctx& c) { c.out(0, Value::boolean(c.inst.random01() < 0.5f)); return 0; }});

    // text
    add({"Append", "Text", "A followed by B", {st("A"), st("B")}, {st("Result")}, {}, false,
         [](Ctx& c) { c.out(0, Value::string(c.in(0).to_string() + c.in(1).to_string())); return 0; }});
    add({"ToText", "Text", "Any value as text", {any("Value")}, {st("Text")}, {}, false, [](Ctx& c) { c.out(0, Value::string(c.in(0).to_string())); return 0; }});
    return L;
  }();
  return lib;
}
}  // namespace

const std::vector<NodeDef>& node_library() { return library(); }

const NodeDef* find_def(const std::string& type) {
  for (const NodeDef& d : library())
    if (d.type == type) return &d;
  return nullptr;
}

void register_node(NodeDef def) {
  auto& L = library();
  for (NodeDef& d : L)
    if (d.type == def.type) { d = std::move(def); return; }
  L.push_back(std::move(def));
}

// ---- graphs ---------------------------------------------------------------------------------------------------------------------------
namespace {
bool is_function_node(const std::string& t) { return t == "FunctionEntry" || t == "FunctionReturn" || t == "CallFunction"; }
bool same_pins(const std::vector<PinDef>& a, const std::vector<PinDef>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) if (a[i].name != b[i].name || a[i].type != b[i].type) return false;
  return true;
}
}  // namespace

Function* Graph::function(const std::string& name) {
  for (Function& f : functions) if (f.name == name) return &f;
  return nullptr;
}
const Function* Graph::function(const std::string& name) const {
  for (const Function& f : functions) if (f.name == name) return &f;
  return nullptr;
}

std::shared_ptr<const NodeDef> Graph::def_shared(const Node& n) const {
  if (!is_function_node(n.type) || n.props.empty()) return nullptr;
  const Function* f = function(n.props[0].s);
  const NodeDef* base = find_def(n.type);
  if (!f || !base) return nullptr;
  NodeDef d = *base;
  auto data = [](std::vector<PinDef> pins) {
    for (PinDef& p : pins) { if (p.type == Type::Exec || p.type == Type::Any) p.type = Type::Float; if (p.def.type != p.type) p.def = Value::zero(p.type); }
    return pins;
  };
  if (n.type == "FunctionEntry") for (PinDef& p : data(f->inputs)) d.outputs.push_back(p);
  if (n.type == "FunctionReturn") for (PinDef& p : data(f->outputs)) d.inputs.push_back(p);
  if (n.type == "CallFunction") {
    for (PinDef& p : data(f->inputs)) d.inputs.push_back(p);
    for (PinDef& p : data(f->outputs)) d.outputs.push_back(p);
  }
  std::shared_ptr<NodeDef>& slot = sig_defs_[n.type + "|" + f->name];
  if (!slot || !same_pins(slot->inputs, d.inputs) || !same_pins(slot->outputs, d.outputs)) slot = std::make_shared<NodeDef>(std::move(d));
  return slot;
}

const NodeDef* Graph::def(const Node& n) const {
  if (auto s = def_shared(n)) return s.get();
  return find_def(n.type);
}

void Graph::fit(Node& n) {
  const NodeDef* d = def(n);
  if (!d) return;
  while (n.inputs.size() > d->inputs.size()) n.inputs.pop_back();
  for (size_t i = 0; i < d->inputs.size(); ++i) {
    if (i >= n.inputs.size()) n.inputs.push_back(d->inputs[i].def);
    else if (d->inputs[i].type != Type::Any && d->inputs[i].type != Type::Exec && n.inputs[i].type != d->inputs[i].type) n.inputs[i] = n.inputs[i].as(d->inputs[i].type);
  }
}

void Graph::fit_pins() {
  for (Node& n : nodes) fit(n);
  std::vector<Link> keep = std::move(links);
  links.clear();
  for (const Link& l : keep) connect(l.from, l.from_pin, l.to, l.to_pin);   // re-checks pins and types
}

uint32_t Graph::add(const std::string& type, float x, float y) {
  const NodeDef* d = find_def(type);
  if (!d) return 0;
  Node n;
  n.id = next_id++;
  n.type = type;
  n.x = x;
  n.y = y;
  for (const PinDef& p : d->inputs) n.inputs.push_back(p.def);
  for (const PinDef& p : d->props) n.props.push_back(p.def);
  nodes.push_back(std::move(n));
  fit(nodes.back());   // function nodes of an existing function
  return nodes.back().id;
}

Node* Graph::find(uint32_t id) {
  for (Node& n : nodes) if (n.id == id) return &n;
  return nullptr;
}
const Node* Graph::find(uint32_t id) const {
  for (const Node& n : nodes) if (n.id == id) return &n;
  return nullptr;
}

void Graph::remove(uint32_t id) {
  nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; }), nodes.end());
  links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.from == id || l.to == id; }), links.end());
}

namespace {
const NodeDef* def_of(const Graph& g, uint32_t id) {
  const Node* n = g.find(id);
  return n ? g.def(*n) : nullptr;
}
// Is `target` reachable from `start` going upstream through data links of pure nodes?
bool pure_reaches(const Graph& g, uint32_t start, uint32_t target, std::set<uint32_t>& seen) {
  if (start == target) return true;
  if (!seen.insert(start).second) return false;
  const NodeDef* d = def_of(g, start);
  if (!d || !d->pure()) return false;
  for (const Link& l : g.links)
    if (l.to == start && l.to_pin < d->inputs.size() && d->inputs[l.to_pin].type != Type::Exec && pure_reaches(g, l.from, target, seen)) return true;
  return false;
}
}  // namespace

bool Graph::connect(uint32_t from, uint32_t from_pin, uint32_t to, uint32_t to_pin) {
  const NodeDef* fd = def_of(*this, from);
  const NodeDef* td = def_of(*this, to);
  if (!fd || !td || from == to || from_pin >= fd->outputs.size() || to_pin >= td->inputs.size()) return false;
  const Type ft = fd->outputs[from_pin].type, tt = td->inputs[to_pin].type;
  if ((ft == Type::Exec) != (tt == Type::Exec)) return false;
  if (ft != Type::Exec) {
    if (!can_convert(ft, tt)) return false;
    if (td->pure() && fd->pure()) {   // a loop through pure nodes could never be evaluated
      std::set<uint32_t> seen;
      if (pure_reaches(*this, from, to, seen)) return false;
    }
    disconnect(to, to_pin);
  } else {
    disconnect_output(from, from_pin);
  }
  links.push_back({from, from_pin, to, to_pin});
  return true;
}

bool Graph::connect(uint32_t from, const std::string& out, uint32_t to, const std::string& in) {
  const int o = output_index(from, out), i = input_index(to, in);
  return o >= 0 && i >= 0 && connect(from, uint32_t(o), to, uint32_t(i));
}

void Graph::disconnect(uint32_t to, uint32_t to_pin) {
  links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.to == to && l.to_pin == to_pin; }), links.end());
}
void Graph::disconnect_output(uint32_t from, uint32_t from_pin) {
  links.erase(std::remove_if(links.begin(), links.end(), [&](const Link& l) { return l.from == from && l.from_pin == from_pin; }), links.end());
}

int Graph::input_index(uint32_t node, const std::string& name) const {
  const NodeDef* d = def_of(*this, node);
  if (d) for (size_t i = 0; i < d->inputs.size(); ++i) if (d->inputs[i].name == name) return int(i);
  return -1;
}
int Graph::output_index(uint32_t node, const std::string& name) const {
  const NodeDef* d = def_of(*this, node);
  if (d) for (size_t i = 0; i < d->outputs.size(); ++i) if (d->outputs[i].name == name) return int(i);
  return -1;
}
int Graph::prop_index(uint32_t node, const std::string& name) const {
  const NodeDef* d = def_of(*this, node);
  if (d) for (size_t i = 0; i < d->props.size(); ++i) if (d->props[i].name == name) return int(i);
  return -1;
}
bool Graph::set_input(uint32_t node, const std::string& name, Value v) {
  const int i = input_index(node, name);
  Node* n = find(node);
  if (i < 0 || !n || size_t(i) >= n->inputs.size()) return false;
  const Type t = def_of(*this, node)->inputs[size_t(i)].type;
  n->inputs[size_t(i)] = t == Type::Any ? v : v.as(t);
  return true;
}
bool Graph::set_prop(uint32_t node, const std::string& name, Value v) {
  const int i = prop_index(node, name);
  Node* n = find(node);
  if (i < 0 || !n || size_t(i) >= n->props.size()) return false;
  n->props[size_t(i)] = v.as(def_of(*this, node)->props[size_t(i)].type);
  if (is_function_node(n->type)) fit(*n);   // a function node's pins follow its function
  return true;
}
const Link* Graph::link_into(uint32_t to, uint32_t to_pin) const {
  for (const Link& l : links) if (l.to == to && l.to_pin == to_pin) return &l;
  return nullptr;
}
Variable* Graph::variable(const std::string& name) {
  for (Variable& v : variables) if (v.name == name) return &v;
  return nullptr;
}
const Variable* Graph::variable(const std::string& name) const {
  for (const Variable& v : variables) if (v.name == name) return &v;
  return nullptr;
}

// ---- files ------------------------------------------------------------------------------------------------------------------------------
namespace {
json::Value value_json(const Value& v) {
  switch (v.type) {
    case Type::Bool: return json::Value(v.b);
    case Type::Int: return json::Value(double(v.i));
    case Type::Float: return json::Value(double(v.f));
    case Type::Vec3: { json::Value a = json::Value::array(); for (float f : v.v) a.push(double(f)); return a; }
    case Type::String: return json::Value(v.s);
    default: return json::Value();
  }
}
// A JSON literal as a value of type `t` (Any: whatever the JSON holds).
bool json_value(const json::Value& j, Type t, Value* out) {
  Value v;
  if (j.is_bool()) v = Value::boolean(j.as_bool());
  else if (j.is_number()) v = t == Type::Int ? Value::integer(int64_t(j.as_number())) : Value::number(float(j.as_number()));
  else if (j.is_string()) v = Value::string(j.as_string());
  else if (j.is_array() && j.as_array().size() == 3) {
    v = Value::vec3(0, 0, 0);
    for (size_t k = 0; k < 3; ++k) if (j.as_array()[k].is_number()) v.v[k] = float(j.as_array()[k].as_number());
  } else return false;
  if (t != Type::Any) { if (!can_convert(v.type, t)) return false; v = v.as(t); }
  *out = v;
  return true;
}
}  // namespace

json::Value to_json(const Graph& g) {
  json::Value root = json::Value::object();
  root.set("format", "ignis-script-graph");
  root.set("version", 1);
  json::Value vars = json::Value::array();
  for (const Variable& v : g.variables) {
    json::Value o = json::Value::object();
    o.set("name", v.name);
    o.set("type", type_name(v.type));
    if (v.type != Type::Entity) o.set("value", value_json(v.value.as(v.type)));
    vars.push(std::move(o));
  }
  root.set("variables", std::move(vars));
  if (!g.functions.empty()) {
    json::Value fns = json::Value::array();
    for (const Function& f : g.functions) {
      json::Value o = json::Value::object();
      o.set("name", f.name);
      auto pins = [](const std::vector<PinDef>& v) {
        json::Value a = json::Value::array();
        for (const PinDef& p : v) { json::Value po = json::Value::object(); po.set("name", p.name); po.set("type", type_name(p.type)); a.push(std::move(po)); }
        return a;
      };
      o.set("inputs", pins(f.inputs));
      o.set("outputs", pins(f.outputs));
      fns.push(std::move(o));
    }
    root.set("functions", std::move(fns));
  }
  json::Value arr = json::Value::array();
  for (const Node& n : g.nodes) {
    const NodeDef* d = g.def(n);
    if (!d) continue;
    json::Value o = json::Value::object();
    o.set("id", double(n.id));
    o.set("type", n.type);
    o.set("x", double(n.x));
    o.set("y", double(n.y));
    json::Value ins = json::Value::object();
    for (size_t i = 0; i < d->inputs.size() && i < n.inputs.size(); ++i) {
      const PinDef& p = d->inputs[i];
      if (p.type == Type::Exec || p.type == Type::Entity || g.link_into(n.id, uint32_t(i))) continue;
      if (!(n.inputs[i] == p.def) || n.inputs[i].type != p.def.type) ins.set(p.name, value_json(n.inputs[i]));
    }
    if (!ins.as_object().empty()) o.set("inputs", std::move(ins));
    json::Value props = json::Value::object();
    for (size_t i = 0; i < d->props.size() && i < n.props.size(); ++i) props.set(d->props[i].name, value_json(n.props[i]));
    if (!props.as_object().empty()) o.set("props", std::move(props));
    arr.push(std::move(o));
  }
  root.set("nodes", std::move(arr));
  json::Value links = json::Value::array();
  for (const Link& l : g.links) {
    const NodeDef* fd = def_of(g, l.from);
    const NodeDef* td = def_of(g, l.to);
    if (!fd || !td || l.from_pin >= fd->outputs.size() || l.to_pin >= td->inputs.size()) continue;
    json::Value o = json::Value::object();
    o.set("from", double(l.from));
    o.set("out", fd->outputs[l.from_pin].name);
    o.set("to", double(l.to));
    o.set("in", td->inputs[l.to_pin].name);
    links.push(std::move(o));
  }
  root.set("links", std::move(links));
  return root;
}

bool from_json(const json::Value& v, Graph* out, std::string* err, std::string* warnings) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
  auto warn = [&](const std::string& m) { if (warnings) *warnings += m + "\n"; };
  if (!v.is_object()) return fail("not a script graph (expected an object)");
  if (const json::Value* f = v.find("format"); f && (!f->is_string() || f->as_string() != "ignis-script-graph")) return fail("not a script graph (format)");
  const json::Value* nodes = v.find("nodes");
  if (!nodes || !nodes->is_array()) return fail("no \"nodes\" array");
  Graph g;
  if (const json::Value* vars = v.find("variables"); vars && vars->is_array())
    for (const json::Value& vo : vars->as_array()) {
      const json::Value* n = vo.is_object() ? vo.find("name") : nullptr;
      const json::Value* t = vo.is_object() ? vo.find("type") : nullptr;
      Variable var;
      if (!n || !n->is_string() || n->as_string().empty() || !t || !t->is_string() || !type_from_name(t->as_string(), &var.type)) return fail("a variable without a name or a known type");
      var.name = n->as_string();
      if (g.variable(var.name)) return fail("variable \"" + var.name + "\" is declared twice");
      var.value = Value::zero(var.type);
      if (const json::Value* val = vo.find("value"); val && !json_value(*val, var.type, &var.value)) warn("variable " + var.name + ": its value does not fit its type");
      g.variables.push_back(std::move(var));
    }
  if (const json::Value* fns = v.find("functions"); fns && fns->is_array())
    for (const json::Value& fo : fns->as_array()) {
      const json::Value* n = fo.is_object() ? fo.find("name") : nullptr;
      if (!n || !n->is_string() || n->as_string().empty()) return fail("a function without a name");
      if (g.function(n->as_string())) return fail("function \"" + n->as_string() + "\" is declared twice");
      Function f;
      f.name = n->as_string();
      for (const char* key : {"inputs", "outputs"})
        if (const json::Value* a = fo.find(key); a && a->is_array())
          for (const json::Value& po : a->as_array()) {
            const json::Value* pn = po.is_object() ? po.find("name") : nullptr;
            const json::Value* pt = po.is_object() ? po.find("type") : nullptr;
            Type t;
            if (!pn || !pn->is_string() || !pt || !pt->is_string() || !type_from_name(pt->as_string(), &t)) return fail("function " + f.name + ": a pin without a name or a known type");
            (key[0] == 'i' ? f.inputs : f.outputs).push_back({pn->as_string(), t, Value::zero(t)});
          }
      g.functions.push_back(std::move(f));
    }
  uint32_t max_id = 0;
  for (const json::Value& nv : nodes->as_array()) {
    if (!nv.is_object()) return fail("a node is not an object");
    const json::Value* id = nv.find("id");
    const json::Value* type = nv.find("type");
    if (!id || !id->is_number() || id->as_number() < 1 || !type || !type->is_string()) return fail("a node without id or type");
    const uint32_t nid = uint32_t(id->as_number());
    if (g.find(nid)) return fail("node id " + std::to_string(nid) + " is not unique");
    const NodeDef* d = find_def(type->as_string());
    if (!d) { warn("unknown node type \"" + type->as_string() + "\" dropped"); continue; }
    g.next_id = nid;
    g.add(d->type);
    Node& n = g.nodes.back();
    max_id = std::max(max_id, nid);
    if (const json::Value* x = nv.find("x"); x && x->is_number()) n.x = float(x->as_number());
    if (const json::Value* y = nv.find("y"); y && y->is_number()) n.y = float(y->as_number());
    if (const json::Value* props = nv.find("props"); props && props->is_object())
      for (const auto& [name, pv] : props->as_object()) {
        const int i = g.prop_index(nid, name);
        if (i < 0) { warn(n.type + ": unknown property \"" + name + "\" dropped"); continue; }
        if (!json_value(pv, d->props[size_t(i)].type, &n.props[size_t(i)])) warn(n.type + ": the value of \"" + name + "\" does not fit its type");
      }
    g.fit(n);   // function nodes: the pins of their function
    if (const json::Value* ins = nv.find("inputs"); ins && ins->is_object())
      for (const auto& [name, iv] : ins->as_object()) {
        const NodeDef* nd = g.def(n);
        const int i = g.input_index(nid, name);
        if (i < 0 || nd->inputs[size_t(i)].type == Type::Exec) { warn(n.type + ": unknown input \"" + name + "\" dropped"); continue; }
        if (!json_value(iv, nd->inputs[size_t(i)].type, &n.inputs[size_t(i)])) warn(n.type + ": the value of \"" + name + "\" does not fit its type");
      }
  }
  g.next_id = max_id + 1;
  if (const json::Value* links = v.find("links"); links && links->is_array())
    for (const json::Value& lo : links->as_array()) {
      const json::Value *f = lo.is_object() ? lo.find("from") : nullptr, *o = lo.is_object() ? lo.find("out") : nullptr;
      const json::Value *t = lo.is_object() ? lo.find("to") : nullptr, *i = lo.is_object() ? lo.find("in") : nullptr;
      if (!f || !f->is_number() || !o || !o->is_string() || !t || !t->is_number() || !i || !i->is_string()) { warn("a malformed link dropped"); continue; }
      if (!g.connect(uint32_t(f->as_number()), o->as_string(), uint32_t(t->as_number()), i->as_string()))
        warn("a link from node " + std::to_string(uint32_t(f->as_number())) + " (" + o->as_string() + ") to node " + std::to_string(uint32_t(t->as_number())) + " (" +
             i->as_string() + ") dropped");
    }
  *out = std::move(g);
  return true;
}

bool load(const std::string& path, Graph* g, std::string* err, std::string* warnings) {
  std::ifstream in(path, std::ios::binary);
  if (!in) { if (err) *err = "cannot open " + path; return false; }
  std::stringstream ss;
  ss << in.rdbuf();
  try {
    return from_json(json::Value::parse(ss.str()), g, err, warnings);
  } catch (const std::exception& e) {
    if (err) *err = path + ": " + e.what();
    return false;
  }
}

bool save(const std::string& path, const Graph& g, std::string* err) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) { if (err) *err = "cannot write " + path; return false; }
  out << to_json(g).dump() << "\n";
  return bool(out);
}

// ---- compiling -------------------------------------------------------------------------------------------------------------------------
namespace {
bool numeric(Type t) { return t == Type::Int || t == Type::Float || t == Type::Vec3; }
// The type two Any inputs agree on: the wider number, or the same type; Any when they cannot agree (*bad set).
Type merge(Type a, Type b, bool* bad) {
  if (a == Type::Any) return b;
  if (b == Type::Any || a == b) return a;
  if (numeric(a) && numeric(b)) return std::max(a, b);
  if ((a == Type::Bool && numeric(b)) || (b == Type::Bool && numeric(a))) return numeric(a) ? a : b;
  *bad = true;
  return a;
}

struct Compiler {
  const Graph& g;
  Program& p;
  std::map<uint32_t, uint32_t> index;      // node id -> program index
  std::vector<int> state;                  // 0 unvisited, 1 visiting, 2 done (output type resolution)
  std::vector<Type> any_type;              // per node: what its Any pins resolve to

  void error(uint32_t id, const std::string& m) { p.errors.push_back({id, m}); }
  void warning(uint32_t id, const std::string& m) { p.warnings.push_back({id, m}); }

  // Resolves node `k`'s Any type (and so its output types).
  void resolve(uint32_t k) {
    if (state[k] == 2) return;
    Program::CNode& c = p.nodes[k];
    if (state[k] == 1) {   // a loop: through pure nodes it is an error (connect() refuses those; a file may still hold one)
      if (c.def->pure()) error(c.id, "a loop through pure nodes: their values can never be worked out");
      any_type[k] = Type::Float;
      return;
    }
    state[k] = 1;
    Type t = Type::Any;
    bool bad = false;
    if (c.var >= 0) {
      t = p.variables[size_t(c.var)].type;
    } else {
      for (size_t i = 0; i < c.def->inputs.size(); ++i) {
        if (c.def->inputs[i].type != Type::Any) continue;
        const Program::Src& s = c.inputs[i];
        Type it;
        if (s.node >= 0) {
          resolve(uint32_t(s.node));
          if (state[k] == 2) return;   // resolved through a loop meanwhile
          it = p.nodes[size_t(s.node)].out_types[s.pin];
        } else {
          it = s.value.type;
        }
        const Type before = t;
        t = merge(t, it, &bad);
        if (bad) {
          error(c.id, std::string("its inputs do not agree: ") + type_name(before) + " and " + type_name(it));
          bad = false;
        }
      }
    }
    if (t == Type::Any) t = Type::Float;
    any_type[k] = t;
    for (size_t o = 0; o < c.def->outputs.size(); ++o) c.out_types[o] = c.def->outputs[o].type == Type::Any ? t : c.def->outputs[o].type;
    state[k] = 2;
  }
};
}  // namespace

std::shared_ptr<const Program> compile(const Graph& g) {
  auto prog = std::make_shared<Program>();
  Program& p = *prog;
  Compiler C{g, p, {}, {}, {}};
  p.variables = g.variables;
  for (Variable& v : p.variables) v.value = v.value.as(v.type);
  for (const Node& n : g.nodes) {
    const NodeDef* d = g.def(n);
    if (!d) { C.error(n.id, "unknown node type \"" + n.type + "\""); continue; }
    if (auto own = g.def_shared(n)) p.owned.push_back(own);
    else if (n.type == "FunctionEntry" || n.type == "FunctionReturn" || n.type == "CallFunction") {
      const std::string fname = n.props.empty() ? "" : n.props[0].s;
      C.error(n.id, fname.empty() ? "no function chosen" : "there is no function \"" + fname + "\"");
    }
    Program::CNode c;
    c.id = n.id;
    c.def = d;
    c.inputs.resize(d->inputs.size());
    for (size_t i = 0; i < d->inputs.size(); ++i) c.inputs[i].value = i < n.inputs.size() ? n.inputs[i] : d->inputs[i].def;
    c.next.resize(d->outputs.size());
    c.out_types.resize(d->outputs.size(), Type::Float);
    c.in_types.resize(d->inputs.size(), Type::Float);
    c.props.resize(d->props.size());
    for (size_t i = 0; i < d->props.size(); ++i) c.props[i] = i < n.props.size() ? n.props[i] : d->props[i].def;
    if (n.type == "GetVariable" || n.type == "SetVariable") {
      const std::string& name = c.props[0].s;
      for (size_t v = 0; v < p.variables.size(); ++v) if (p.variables[v].name == name) c.var = int32_t(v);
      if (c.var < 0) C.error(n.id, name.empty() ? "no variable chosen" : "there is no variable \"" + name + "\"");
    }
    if (!d->fn && !d->event && n.type != "SetVariable") C.error(n.id, "node type \"" + n.type + "\" has no implementation");
    C.index[n.id] = uint32_t(p.nodes.size());
    p.nodes.push_back(std::move(c));
  }
  for (const Link& l : g.links) {
    auto fi = C.index.find(l.from), ti = C.index.find(l.to);
    if (fi == C.index.end() || ti == C.index.end()) continue;
    Program::CNode& from = p.nodes[fi->second];
    Program::CNode& to = p.nodes[ti->second];
    if (l.from_pin >= from.def->outputs.size() || l.to_pin >= to.def->inputs.size()) continue;
    if (from.def->outputs[l.from_pin].type == Type::Exec) from.next[l.from_pin] = {int32_t(ti->second), l.to_pin};
    else { to.inputs[l.to_pin].node = int32_t(fi->second); to.inputs[l.to_pin].pin = l.from_pin; }
  }
  C.state.assign(p.nodes.size(), 0);
  C.any_type.assign(p.nodes.size(), Type::Float);
  for (uint32_t k = 0; k < p.nodes.size(); ++k) C.resolve(k);
  // input types, link checks, literal conversion
  for (uint32_t k = 0; k < p.nodes.size(); ++k) {
    Program::CNode& c = p.nodes[k];
    for (size_t i = 0; i < c.def->inputs.size(); ++i) {
      const Type dt = c.def->inputs[i].type;
      if (dt == Type::Exec) { c.in_types[i] = Type::Exec; continue; }
      const Type want = dt == Type::Any ? C.any_type[k] : dt;
      c.in_types[i] = want;
      Program::Src& s = c.inputs[i];
      const Type have = s.node >= 0 ? p.nodes[size_t(s.node)].out_types[s.pin] : s.value.type;
      if (!can_convert(have, want))
        C.error(c.id, "input " + c.def->inputs[i].name + ": cannot use " + type_name(have) + " as " + type_name(want));
      else if (s.node < 0) s.value = s.value.as(want);
    }
  }
  // events
  for (uint32_t k = 0; k < p.nodes.size(); ++k) {
    const Program::CNode& c = p.nodes[k];
    if (!c.def->event) continue;
    std::string name = c.def->type;
    if (name == "CustomEvent") {
      name = c.props.empty() ? "" : c.props[0].s;
      if (name.empty()) { C.error(c.id, "a custom event needs a name"); continue; }
      if (find_def(name) && find_def(name)->event) { C.error(c.id, "\"" + name + "\" is the name of a built-in event"); continue; }
    }
    auto& list = p.events[name];
    if (!list.empty()) { C.error(c.id, "event \"" + name + "\" is in the graph twice"); continue; }
    list.push_back(k);
  }
  for (const Program::CNode& c : p.nodes)
    if (c.def->type == "CallEvent" && !c.props.empty() && !p.events.count(c.props[0].s))
      C.warning(c.id, "there is no custom event \"" + c.props[0].s + "\" (nothing runs)");
  // functions
  for (uint32_t k = 0; k < p.nodes.size(); ++k) {
    const Program::CNode& c = p.nodes[k];
    if (c.def->type != "FunctionEntry" || c.props.empty() || !g.function(c.props[0].s)) continue;
    if (!p.functions.emplace(c.props[0].s, k).second) C.error(c.id, "function \"" + c.props[0].s + "\" has two entry nodes");
  }
  for (const Program::CNode& c : p.nodes)
    if (c.def->type == "CallFunction" && !c.props.empty() && g.function(c.props[0].s) && !p.functions.count(c.props[0].s))
      C.error(c.id, "function \"" + c.props[0].s + "\" has no entry node");
  for (const Function& f : g.functions)
    if (!p.functions.count(f.name)) C.warning(0, "function \"" + f.name + "\" has no entry node");
  p.ok = p.errors.empty();
  return prog;
}

// ---- running -------------------------------------------------------------------------------------------------------------------------------
Value Ctx::in(int i) { return inst.eval(node, i); }
void Ctx::out(int o, Value v) {
  auto& outs = inst.outs_[node];
  if (size_t(o) >= outs.size()) return;
  outs[size_t(o)] = v.as(inst.prog_->nodes[node].out_types[size_t(o)]);
}
std::vector<Value>& Ctx::state() { return inst.state_[node]; }
const Value& Ctx::prop(int i) const {
  static const Value none;
  const auto& pr = inst.prog_->nodes[node].props;
  return size_t(i) < pr.size() ? pr[size_t(i)] : none;
}
void Ctx::push_resume() { if (inst.stack_) inst.stack_->push_back({node, entry}); }
void Ctx::delay(float seconds) { inst.delayed_out_ = 0; inst.delay_for_ = seconds; }
void Ctx::error(const std::string& msg) { inst.runtime_error(node, msg); }
void* Ctx::host() const { return inst.host_; }

Instance::Instance(std::shared_ptr<const Program> p, uint64_t self, uint64_t seed) : prog_(std::move(p)), self_(self), rng_(seed ? seed : 1) {
  vars_.reserve(prog_->variables.size());
  for (const Variable& v : prog_->variables) vars_.push_back(v.value);
  outs_.resize(prog_->nodes.size());
  for (size_t k = 0; k < prog_->nodes.size(); ++k)
    for (Type t : prog_->nodes[k].out_types) outs_[k].push_back(Value::zero(t));
  state_.resize(prog_->nodes.size());
  ran_.assign(prog_->nodes.size(), -1.f);
}

float Instance::random01() {
  rng_ ^= rng_ << 13; rng_ ^= rng_ >> 7; rng_ ^= rng_ << 17;
  return float(rng_ >> 40) / float(1ull << 24);
}

void Instance::log(const std::string& line) {
  if (log_) log_(line);
  else std::fprintf(stderr, "[script graph] %s\n", line.c_str());
}

void Instance::runtime_error(uint32_t node, const std::string& msg) {
  const uint32_t id = node < prog_->nodes.size() ? prog_->nodes[node].id : 0;
  const std::string line = "error in node " + std::to_string(id) + (node < prog_->nodes.size() ? " (" + prog_->nodes[node].def->type + ")" : "") + ": " + msg;
  if (rt_errors_.size() >= 32) rt_errors_.erase(rt_errors_.begin());
  rt_errors_.push_back(line);
  log(line);
}

Value Instance::get(const std::string& name) const {
  for (size_t i = 0; i < prog_->variables.size(); ++i) if (prog_->variables[i].name == name) return vars_[i];
  return Value::number(0);
}
bool Instance::set(const std::string& name, const Value& v) {
  for (size_t i = 0; i < prog_->variables.size(); ++i)
    if (prog_->variables[i].name == name) {
      if (!can_convert(v.type, prog_->variables[i].type)) return false;
      vars_[i] = v.as(prog_->variables[i].type);
      return true;
    }
  return false;
}

Value Instance::pull(uint32_t node, uint32_t pin) {
  const Program::CNode& c = prog_->nodes[node];
  ran_[node] = time_;
  if (c.var >= 0 && c.def->pure()) return vars_[size_t(c.var)];   // GetVariable
  if (c.def->pure()) {
    if (++pull_depth_ > 256) { --pull_depth_; runtime_error(node, "values nested too deeply"); abort_ = true; return Value::zero(c.out_types[pin]); }
    if (++steps_ > kMaxSteps) abort_ = true;
    if (!abort_) {
      Ctx ctx{*this, node};
      c.def->fn(ctx);
    }
    --pull_depth_;
  }
  return pin < outs_[node].size() ? outs_[node][pin] : Value();
}

Value Instance::eval(uint32_t node, int input) {
  const Program::CNode& c = prog_->nodes[node];
  if (size_t(input) >= c.inputs.size()) return Value();
  const Program::Src& s = c.inputs[size_t(input)];
  if (s.node < 0) return s.value;
  return pull(uint32_t(s.node), s.pin).as(c.in_types[size_t(input)]);
}

int Instance::exec_node(uint32_t node, int entry, bool resume) {
  const Program::CNode& c = prog_->nodes[node];
  ++steps_total_;
  ran_[node] = time_;
  if (c.def->type == "SetVariable") {   // built in: it writes the instance's variables
    if (c.var < 0) return -1;
    const Value v = eval(node, 1).as(prog_->variables[size_t(c.var)].type);
    vars_[size_t(c.var)] = v;
    outs_[node][1] = v;
    return 0;
  }
  if (!c.def->fn) return -1;
  Ctx ctx{*this, node, entry, resume};
  delayed_out_ = -2;
  const int r = c.def->fn(ctx);
  if (delayed_out_ >= 0) {
    delays_.push_back({time_ + delay_for_, node});
    delayed_out_ = -2;
    return -1;
  }
  return r;
}

void Instance::run(uint32_t start, int entry) {
  std::vector<Frame> stack;
  std::vector<Frame>* outer = stack_;
  stack_ = &stack;
  int32_t cur = int32_t(start);
  bool resume = false;
  while (!abort_) {
    if (cur < 0) {
      if (stack.empty()) break;
      const Frame f = stack.back();
      stack.pop_back();
      cur = int32_t(f.node);
      entry = f.entry;
      resume = true;
      continue;
    }
    if (++steps_ > kMaxSteps) {
      runtime_error(uint32_t(cur), "more than " + std::to_string(kMaxSteps) + " steps in one go: stopped (an endless loop?)");
      abort_ = true;
      break;
    }
    const int out = exec_node(uint32_t(cur), entry, resume);
    resume = false;
    if (returning_) break;   // FunctionReturn: the function's chain ends here
    const auto& next = prog_->nodes[size_t(cur)].next;
    if (out < 0 || size_t(out) >= next.size()) { cur = -1; continue; }
    cur = next[size_t(out)].node;
    entry = int(next[size_t(out)].pin);
  }
  stack_ = outer;
}

namespace {
struct Depth {
  int& d;
  explicit Depth(int& x) : d(x) { ++d; }
  ~Depth() { --d; }
};
}  // namespace

bool Instance::fire(const std::string& name, const std::vector<Value>& args) {
  if (!prog_->ok) return false;
  auto it = prog_->events.find(name);
  if (it == prog_->events.end()) return false;
  if (depth_ == 0) { steps_ = 0; abort_ = false; }
  if (depth_ >= 32) { runtime_error(it->second.front(), "events call each other too deeply"); abort_ = true; return false; }
  Depth guard(depth_);
  for (uint32_t ev : it->second) {
    auto& outs = outs_[ev];
    for (size_t i = 0; i < args.size() && i + 1 < outs.size(); ++i) outs[i + 1] = args[i].as(prog_->nodes[ev].out_types[i + 1]);
    const Program::Next& n = prog_->nodes[ev].next[0];
    ran_[ev] = time_;
    if (n.node >= 0 && !abort_) { ++steps_total_; run(uint32_t(n.node), int(n.pin)); }
  }
  return true;
}

bool Instance::call(const std::string& name, const std::vector<Value>& args, std::vector<Value>* results) {
  if (!prog_->ok) return false;
  auto it = prog_->functions.find(name);
  if (it == prog_->functions.end()) return false;
  const bool top = depth_ == 0;
  if (top) { steps_ = 0; abort_ = false; }
  if (depth_ >= 32) { runtime_error(it->second, "functions call each other too deeply"); abort_ = true; return true; }
  Depth guard(depth_);
  const uint32_t ev = it->second;
  const std::vector<Value> saved = outs_[ev];   // the caller's parameters, back after the call (so a function can call itself)
  auto& outs = outs_[ev];
  for (size_t i = 0; i < args.size() && i + 1 < outs.size(); ++i) outs[i + 1] = args[i].as(prog_->nodes[ev].out_types[i + 1]);
  ran_[ev] = time_;
  std::vector<Value> scratch;
  ret_stack_.push_back(results ? results : &scratch);
  const Program::Next& n = prog_->nodes[ev].next[0];
  if (n.node >= 0 && !abort_) { ++steps_total_; run(uint32_t(n.node), int(n.pin)); }
  ret_stack_.pop_back();
  returning_ = false;
  outs_[ev] = saved;
  return true;
}

void Instance::return_from(uint32_t node) {
  if (ret_stack_.empty()) return;   // reached outside a call (after a Delay): nothing waits for the results
  std::vector<Value>& res = *ret_stack_.back();
  const Program::CNode& c = prog_->nodes[node];
  res.resize(c.def->inputs.size() - 1);
  for (size_t i = 1; i < c.def->inputs.size(); ++i) res[i - 1] = eval(node, int(i));
  returning_ = true;
}

void Instance::update(float dt) {
  if (!prog_->ok) return;
  if (std::isfinite(dt) && dt > 0) time_ += dt;
  // Delays that are due, in the order they were started
  for (size_t guard = 0; guard < 64; ++guard) {
    auto due = std::find_if(delays_.begin(), delays_.end(), [&](const Pending& p) { return p.at <= time_; });
    if (due == delays_.end()) break;
    const uint32_t node = due->node;
    delays_.erase(due);
    steps_ = 0;
    abort_ = false;
    const Program::Next& n = prog_->nodes[node].next[0];
    if (n.node >= 0) run(uint32_t(n.node), int(n.pin));
  }
  fire("Update", {Value::number(dt)});
}

}  // namespace ignis::sg
