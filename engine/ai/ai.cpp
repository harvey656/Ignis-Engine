#include "ai/ai.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace ignis::ai {

const char* status_name(Status s) { return s == Status::Success ? "success" : s == Status::Running ? "running" : "failure"; }
const char* kind_name(Kind k) {
  static const char* n[] = {"sequence", "selector", "parallel", "random", "inverter", "succeeder", "failer", "repeat", "retry", "cooldown", "timeout", "if", "wait", "condition", "set", "action", "state_machine"};
  return n[static_cast<int>(k)];
}

// ---------------------------------------------------------------------------------------------- values

bool Value::truthy() const {
  switch (type) {
    case Type::None: return false;
    case Type::Bool: case Type::Number: return n != 0;
    case Type::Vec3: return v[0] != 0 || v[1] != 0 || v[2] != 0;
    case Type::Entity: return entity != 0;
    case Type::Text: return !s.empty();
  }
  return false;
}
bool Value::operator==(const Value& o) const {
  const bool num_a = type == Type::Bool || type == Type::Number, num_b = o.type == Type::Bool || o.type == Type::Number;
  if (num_a && num_b) return n == o.n;
  if (type != o.type) return false;
  switch (type) {
    case Type::None: return true;
    case Type::Vec3: return std::fabs(v[0] - o.v[0]) < 1e-4f && std::fabs(v[1] - o.v[1]) < 1e-4f && std::fabs(v[2] - o.v[2]) < 1e-4f;
    case Type::Entity: return entity == o.entity;
    case Type::Text: return s == o.s;
    default: return false;
  }
}
std::string Value::describe() const {
  char b[96];
  switch (type) {
    case Type::None: return "none";
    case Type::Bool: return n != 0 ? "true" : "false";
    case Type::Number: std::snprintf(b, sizeof b, "%g", n); return b;
    case Type::Vec3: std::snprintf(b, sizeof b, "(%.2f, %.2f, %.2f)", v[0], v[1], v[2]); return b;
    case Type::Entity: std::snprintf(b, sizeof b, "entity %llu", static_cast<unsigned long long>(entity)); return b;
    case Type::Text: return "\"" + s + "\"";
  }
  return "";
}

void Blackboard::set(const std::string& key, Value v) {
  auto it = values_.find(key);
  if (it != values_.end() && it->second == v && it->second.type == v.type) return;
  values_[key] = std::move(v);
  ++revision_;
}
const Value* Blackboard::get(const std::string& key) const { auto it = values_.find(key); return it == values_.end() ? nullptr : &it->second; }
bool Blackboard::erase(const std::string& key) { if (values_.erase(key) == 0) return false; ++revision_; return true; }
void Blackboard::clear() { if (!values_.empty()) ++revision_; values_.clear(); }
double Blackboard::number(const std::string& k, double def) const {
  const Value* v = get(k);
  return v && (v->type == Value::Type::Number || v->type == Value::Type::Bool) ? v->n : def;
}
bool Blackboard::boolean(const std::string& k, bool def) const { const Value* v = get(k); return v ? v->truthy() : def; }
bool Blackboard::vec3(const std::string& k, float out[3]) const {
  const Value* v = get(k);
  if (!v || v->type != Value::Type::Vec3) return false;
  out[0] = v->v[0]; out[1] = v->v[1]; out[2] = v->v[2];
  return true;
}
uint64_t Blackboard::entity(const std::string& k, uint64_t def) const { const Value* v = get(k); return v && v->type == Value::Type::Entity ? v->entity : def; }
std::string Blackboard::text(const std::string& k, const std::string& def) const { const Value* v = get(k); return v && v->type == Value::Type::Text ? v->s : def; }

bool evaluate(const Check& c, const Blackboard& bb) {
  const Value* a = bb.get(c.key);
  switch (c.op) {
    case Check::Op::Set: return a != nullptr;
    case Check::Op::Unset: return a == nullptr;
    case Check::Op::True: return a && a->truthy();
    case Check::Op::False: return !a || !a->truthy();
    default: break;
  }
  const Value* b = &c.value;
  if (!c.other.empty()) { b = bb.get(c.other); if (!b) return c.op == Check::Op::Ne && a != nullptr; }
  if (!a) return c.op == Check::Op::Ne;
  if (c.op == Check::Op::Eq) return *a == *b;
  if (c.op == Check::Op::Ne) return !(*a == *b);
  const bool na = a->type == Value::Type::Number || a->type == Value::Type::Bool, nb = b->type == Value::Type::Number || b->type == Value::Type::Bool;
  if (!na || !nb) return false;
  switch (c.op) {
    case Check::Op::Lt: return a->n < b->n;
    case Check::Op::Le: return a->n <= b->n;
    case Check::Op::Gt: return a->n > b->n;
    case Check::Op::Ge: return a->n >= b->n;
    default: return false;
  }
}
bool evaluate_all(const std::vector<Check>& checks, const Blackboard& bb) {
  for (const Check& c : checks) if (!evaluate(c, bb)) return false;
  return true;
}

Status ActionRegistry::call(ActionCall& c) {
  auto it = fns_.find(c.name);
  if (it != fns_.end()) return it->second(c);
  if (fallback_) return fallback_(c);
  missing.insert(c.name);
  return Status::Failure;
}

// ---------------------------------------------------------------------------------------------- loading

namespace {

struct Fail { std::string msg; };
[[noreturn]] void fail(const std::string& m) { throw Fail{m}; }

Value parse_value(const json::Value& j) {
  switch (j.type()) {
    case json::Value::Type::Bool: return Value::boolean(j.as_bool());
    case json::Value::Type::Number: return Value::number(j.as_number());
    case json::Value::Type::String: return Value::text(j.as_string());
    case json::Value::Type::Array: {
      const auto& a = j.as_array();
      if (a.size() != 3) fail("a vector value needs 3 numbers");
      for (const auto& e : a) if (!e.is_number()) fail("a vector value needs 3 numbers");
      return Value::vec3(static_cast<float>(a[0].as_number()), static_cast<float>(a[1].as_number()), static_cast<float>(a[2].as_number()));
    }
    default: return Value();
  }
}

Check parse_check(const json::Value& j) {
  Check c;
  if (j.is_string()) {
    std::string s = j.as_string();
    if (!s.empty() && s[0] == '!') { c.op = Check::Op::False; s.erase(0, 1); }
    c.key = s;
    if (c.key.empty()) fail("empty check");
    return c;
  }
  if (!j.is_object()) fail("a check is a string or an object");
  const json::Value* k = j.find("key");
  if (!k || !k->is_string() || k->as_string().empty()) fail("check without a key");
  c.key = k->as_string();
  std::string op = "true";
  if (const json::Value* o = j.find("op")) { if (!o->is_string()) fail("check op must be text"); op = o->as_string(); }
  static const std::pair<const char*, Check::Op> ops[] = {{"==", Check::Op::Eq}, {"!=", Check::Op::Ne}, {"<", Check::Op::Lt}, {"<=", Check::Op::Le}, {">", Check::Op::Gt}, {">=", Check::Op::Ge},
                                                            {"set", Check::Op::Set}, {"unset", Check::Op::Unset}, {"true", Check::Op::True}, {"false", Check::Op::False}};
  bool found = false;
  for (const auto& p : ops) if (op == p.first) { c.op = p.second; found = true; }
  if (!found) fail("unknown check op '" + op + "'");
  if (const json::Value* v = j.find("value")) c.value = parse_value(*v);
  if (const json::Value* o = j.find("other")) { if (!o->is_string()) fail("check other must be a key name"); c.other = o->as_string(); }
  const bool needs_rhs = c.op <= Check::Op::Ge;
  if (needs_rhs && c.other.empty() && c.value.type == Value::Type::None) fail("check on '" + c.key + "' needs a value or other");
  return c;
}
std::vector<Check> parse_checks(const json::Value* j) {
  std::vector<Check> out;
  if (!j) return out;
  if (!j->is_array()) { out.push_back(parse_check(*j)); return out; }
  for (const auto& e : j->as_array()) out.push_back(parse_check(e));
  return out;
}

double num(const json::Value& j, const char* k, double def) {
  const json::Value* v = j.find(k);
  if (!v) return def;
  if (!v->is_number()) fail(std::string("'") + k + "' must be a number");
  return v->as_number();
}
bool flag(const json::Value& j, const char* k, bool def) {
  const json::Value* v = j.find(k);
  if (!v) return def;
  if (!v->is_bool()) fail(std::string("'") + k + "' must be true or false");
  return v->as_bool();
}
std::string str(const json::Value& j, const char* k, const std::string& def = {}) {
  const json::Value* v = j.find(k);
  if (!v) return def;
  if (!v->is_string()) fail(std::string("'") + k + "' must be text");
  return v->as_string();
}

struct Compiler {
  const json::Value* trees = nullptr;   // the document's "trees" object
  std::vector<std::string> stack;       // subtree names being inlined (cycle check)
  size_t total = 0;

  uint32_t add(Tree& t, const json::Value& j, uint32_t parent, int depth);
  std::vector<Transition> transitions(const json::Value* arr, const std::map<std::string, uint32_t>& names, const std::string& where);
  uint32_t child_of(Tree& t, const json::Value& j, uint32_t id, int depth) {
    const json::Value* c = j.find("child");
    if (!c) { const json::Value* cs = j.find("children"); if (cs && cs->is_array() && cs->as_array().size() == 1) c = &cs->as_array()[0]; }
    if (!c || !c->is_object()) fail(std::string(kind_name(t.nodes[id].kind)) + " needs a \"child\" node");
    const uint32_t k = add(t, *c, id, depth + 1);
    t.nodes[id].children.push_back(k);
    return k;
  }
};

std::vector<Transition> Compiler::transitions(const json::Value* arr, const std::map<std::string, uint32_t>& names, const std::string& where) {
  std::vector<Transition> out;
  if (!arr) return out;
  if (!arr->is_array()) fail(where + ": transitions must be an array");
  for (const auto& e : arr->as_array()) {
    if (!e.is_object()) fail(where + ": a transition is an object");
    Transition t;
    const std::string to = str(e, "to");
    auto it = names.find(to);
    if (it == names.end()) fail(where + ": transition to unknown state '" + to + "'");
    t.to = it->second;
    t.checks = parse_checks(e.find("checks"));
    t.after = static_cast<float>(num(e, "after", -1));
    const std::string on = str(e, "on");
    if (on == "success") t.on_finish = 1;
    else if (on == "failure") t.on_finish = 2;
    else if (on == "finish") t.on_finish = 3;
    else if (!on.empty()) fail(where + ": 'on' must be success, failure or finish");
    out.push_back(std::move(t));
  }
  return out;
}

uint32_t Compiler::add(Tree& t, const json::Value& j, uint32_t parent, int depth) {
  if (depth > 48) fail("tree is nested too deeply");
  if (!j.is_object()) fail("a node is a JSON object");
  if (++total > 20000) fail("tree is too large");
  const std::string type = str(j, "type");
  if (type.empty()) fail("node without a \"type\"");
  if (type == "subtree") {
    const std::string name = str(j, "tree");
    const json::Value* src = trees ? trees->find(name) : nullptr;
    if (!src || !src->is_object()) fail("subtree: unknown tree '" + name + "'");
    if (std::find(stack.begin(), stack.end(), name) != stack.end()) fail("subtree: '" + name + "' includes itself");
    const json::Value* root = src->find("root");
    if (!root) fail("subtree: tree '" + name + "' has no root");
    stack.push_back(name);
    const uint32_t id = add(t, *root, parent, depth + 1);
    stack.pop_back();
    return id;
  }
  const uint32_t id = static_cast<uint32_t>(t.nodes.size());
  t.nodes.emplace_back();
  t.nodes[id].parent = parent;
  t.nodes[id].name = str(j, type == "action" ? "label" : "name");   // an action's "name" is the action to run
  auto set_kind = [&](Kind k) { t.nodes[id].kind = k; };

  const bool composite = type == "sequence" || type == "selector" || type == "parallel" || type == "random";
  const bool decorator = type == "inverter" || type == "succeeder" || type == "failer" || type == "repeat" || type == "retry" || type == "cooldown" || type == "timeout" || type == "if";
  if (composite) {
    set_kind(type == "sequence" ? Kind::Sequence : type == "selector" ? Kind::Selector : type == "parallel" ? Kind::Parallel : Kind::Random);
    const json::Value* cs = j.find("children");
    if (!cs || !cs->is_array() || cs->as_array().empty()) fail(type + " needs a non-empty \"children\" array");
    for (const auto& c : cs->as_array()) { const uint32_t k = add(t, c, id, depth + 1); t.nodes[id].children.push_back(k); }
    Node& n = t.nodes[id];
    n.reactive = flag(j, "reactive", false);
    if (n.kind == Kind::Parallel) {
      if (n.children.size() > 32) fail("parallel has at most 32 children");
      const std::string pol = str(j, "policy", "all");
      if (pol != "all" && pol != "any") fail("parallel policy must be all or any");
      n.any = pol == "any";
    }
    if (n.kind == Kind::Random) {
      if (const json::Value* w = j.find("weights")) {
        if (!w->is_array() || w->as_array().size() != n.children.size()) fail("random weights must match the children");
        for (const auto& e : w->as_array()) { if (!e.is_number() || e.as_number() < 0) fail("random weights must be non-negative numbers"); n.weights.push_back(static_cast<float>(e.as_number())); }
      }
    }
  } else if (decorator) {
    set_kind(type == "inverter" ? Kind::Inverter : type == "succeeder" ? Kind::Succeeder : type == "failer" ? Kind::Failer : type == "repeat" ? Kind::Repeat : type == "retry" ? Kind::Retry
             : type == "cooldown" ? Kind::Cooldown : type == "timeout" ? Kind::Timeout : Kind::If);
    child_of(t, j, id, depth);
    Node& n = t.nodes[id];
    n.count = static_cast<int>(num(j, "count", 0));
    n.seconds = static_cast<float>(num(j, "seconds", 0));
    if (n.kind == Kind::Repeat && n.count < 0) fail("repeat count must be >= 0");
    if ((n.kind == Kind::Cooldown || n.kind == Kind::Timeout) && !(n.seconds > 0)) fail(type + " needs \"seconds\" > 0");
    if (n.kind == Kind::If) { n.checks = parse_checks(j.find("checks")); if (n.checks.empty()) fail("if needs \"checks\""); n.reactive = flag(j, "reactive", true); }
  } else if (type == "wait") {
    set_kind(Kind::Wait);
    t.nodes[id].seconds = static_cast<float>(num(j, "seconds", 1));
    t.nodes[id].extra = static_cast<float>(num(j, "random", 0));
    if (t.nodes[id].seconds < 0 || t.nodes[id].extra < 0) fail("wait times must be >= 0");
  } else if (type == "condition") {
    set_kind(Kind::Condition);
    t.nodes[id].checks = parse_checks(j.find("checks"));
    if (t.nodes[id].checks.empty()) fail("condition needs \"checks\"");
  } else if (type == "set") {
    set_kind(Kind::Set);
    Node& n = t.nodes[id];
    n.key = str(j, "key");
    if (n.key.empty()) fail("set needs a \"key\"");
    n.from = str(j, "from");
    n.op = str(j, "op", "assign");
    if (n.op != "assign" && n.op != "add" && n.op != "erase") fail("set op must be assign, add or erase");
    if (const json::Value* v = j.find("value")) n.value = parse_value(*v);
    if (n.op != "erase" && n.from.empty() && n.value.type == Value::Type::None) fail("set '" + n.key + "' needs a \"value\" or \"from\"");
  } else if (type == "action") {
    set_kind(Kind::Action);
    Node& n = t.nodes[id];
    n.action = str(j, "name");
    if (n.action.empty()) fail("action needs a \"name\"");
    n.args = j;
  } else if (type == "state_machine") {
    set_kind(Kind::StateMachine);
    const json::Value* ss = j.find("states");
    if (!ss || !ss->is_array() || ss->as_array().empty()) fail("state_machine needs a non-empty \"states\" array");
    std::map<std::string, uint32_t> names;
    std::vector<std::string> order;
    for (const auto& s : ss->as_array()) {
      if (!s.is_object()) fail("a state is an object");
      const std::string nm = str(s, "name");
      if (nm.empty()) fail("a state needs a \"name\"");
      if (names.count(nm)) fail("duplicate state '" + nm + "'");
      names[nm] = static_cast<uint32_t>(order.size());
      order.push_back(nm);
    }
    t.nodes[id].state_key = str(j, "state_key");
    uint32_t idx = 0;
    for (const auto& s : ss->as_array()) {
      StateInfo si;
      si.name = order[idx];
      const json::Value* body = s.find("node");
      if (!body) fail("state '" + si.name + "' needs a \"node\"");
      si.node = add(t, *body, id, depth + 1);
      t.nodes[id].children.push_back(si.node);
      si.final = flag(s, "final", false);
      si.transitions = transitions(s.find("transitions"), names, "state '" + si.name + "'");
      for (const Transition& tr : si.transitions) if (tr.checks.empty() && tr.after < 0 && tr.on_finish == 0) fail("state '" + si.name + "': a transition needs checks, after or on");
      t.nodes[id].states.push_back(std::move(si));
      ++idx;
    }
    t.nodes[id].any_transitions = transitions(j.find("any"), names, "any");
    for (const Transition& tr : t.nodes[id].any_transitions) if (tr.checks.empty() && tr.after < 0 && tr.on_finish == 0) fail("any: a transition needs checks, after or on");
    const std::string init = str(j, "initial");
    if (!init.empty()) { auto it = names.find(init); if (it == names.end()) fail("unknown initial state '" + init + "'"); t.nodes[id].initial = it->second; }
  } else {
    fail("unknown node type '" + type + "'");
  }
  return id;
}

bool compile_tree(const std::string& name, const json::Value& src, const json::Value* trees, Tree* out, std::string* error) {
  try {
    if (!src.is_object()) fail("a tree is an object");
    const json::Value* root = src.find("root");
    if (!root) fail("no \"root\" node");
    Tree t;
    t.name = name;
    t.source = src;
    Compiler c;
    c.trees = trees;
    c.stack.push_back(name);
    t.root = c.add(t, *root, UINT32_MAX, 0);
    if (const json::Value* bb = src.find("blackboard")) {
      if (!bb->is_object()) fail("\"blackboard\" must be an object");
      for (const auto& kv : bb->as_object()) t.defaults.set(kv.first, parse_value(kv.second));
    }
    *out = std::move(t);
    return true;
  } catch (const Fail& f) {
    if (error) *error = "tree '" + name + "': " + f.msg;
    return false;
  } catch (const json::ParseError& e) {
    if (error) *error = "tree '" + name + "': " + e.what();
    return false;
  }
}

}  // namespace

bool Document::load(const json::Value& doc, std::string* error) {
  if (!doc.is_object()) { if (error) *error = "AI document must be an object"; return false; }
  const json::Value* fmt = doc.find("format");
  if (!fmt || !fmt->is_string() || fmt->as_string() != "ignis-ai") { if (error) *error = "AI document: missing format \"ignis-ai\""; return false; }
  const json::Value* ver = doc.find("version");
  if (!ver || !ver->is_number() || ver->as_number() != 1) { if (error) *error = "AI document: unsupported version"; return false; }
  const json::Value* trees = doc.find("trees");
  if (!trees || !trees->is_object()) { if (error) *error = "AI document: missing \"trees\" object"; return false; }
  std::map<std::string, Tree> out;
  for (const auto& kv : trees->as_object()) {
    Tree t;
    if (!compile_tree(kv.first, kv.second, trees, &t, error)) return false;
    out[kv.first] = std::move(t);
  }
  trees_ = std::move(out);
  return true;
}
bool Document::load_text(const std::string& text, std::string* error) {
  try { return load(json::Value::parse(text), error); }
  catch (const json::ParseError& e) { if (error) *error = std::string("AI document: ") + e.what(); return false; }
}
bool Document::load_file(const std::string& path, std::string* error) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (error) *error = "cannot open " + path; return false; }
  std::stringstream ss;
  ss << f.rdbuf();
  return load_text(ss.str(), error);
}
json::Value Document::to_json() const {
  json::Value d = json::Value::object();
  d.set("format", "ignis-ai");
  d.set("version", 1);
  json::Value t = json::Value::object();
  for (const auto& kv : trees_) t.set(kv.first, kv.second.source);
  d.set("trees", t);
  return d;
}
const Tree* Document::find(const std::string& name) const { auto it = trees_.find(name); return it == trees_.end() ? nullptr : &it->second; }
std::vector<std::string> Document::names() const { std::vector<std::string> n; for (const auto& kv : trees_) n.push_back(kv.first); return n; }
bool Document::set_tree(const std::string& name, const json::Value& tree, std::string* error) {
  json::Value all = to_json();
  json::Value* trees = nullptr;
  for (auto& kv : all.as_object()) if (kv.first == "trees") trees = &kv.second;
  trees->set(name, tree);
  Tree t;
  if (!compile_tree(name, tree, trees, &t, error)) return false;
  Document next;
  if (!next.load(all, error)) return false;   // other trees that inline this one must still be valid
  *this = std::move(next);
  return true;
}

// ---------------------------------------------------------------------------------------------- running

void Runner::set_tree(const Tree* t, uint32_t seed) {
  tree_ = t;
  rt_.assign(t ? t->nodes.size() : 0, Rt());
  tick_ = 0;
  rng_ = seed ? seed : 1;
  last_ = Status::Failure;
}
float Runner::rand01() {
  rng_ ^= rng_ << 13; rng_ ^= rng_ >> 17; rng_ ^= rng_ << 5;
  return static_cast<float>(rng_ & 0xFFFFFF) / 16777216.f;
}
void Runner::clear(Rt& r) {
  const double until = r.until;
  const Status last = r.last;
  const uint32_t stamp = r.stamp;
  r = Rt();
  r.until = until; r.last = last; r.stamp = stamp;
}
Runner::NodeInfo Runner::info(uint32_t node) const {
  NodeInfo i;
  if (node >= rt_.size()) return i;
  const Rt& r = rt_[node];
  i.last = r.last; i.active = r.active; i.stamp = r.stamp; i.state = r.state; i.timer = r.t;
  return i;
}
std::string Runner::state_name(uint32_t node) const {
  if (!tree_ || node >= rt_.size() || tree_->nodes[node].kind != Kind::StateMachine) return {};
  const Node& n = tree_->nodes[node];
  return rt_[node].state < n.states.size() ? n.states[rt_[node].state].name : std::string();
}

Status Runner::tick(TickContext& ctx) {
  if (!tree_ || tree_->nodes.empty()) return Status::Failure;
  ++tick_;
  last_ = exec(tree_->root, ctx);
  return last_;
}
void Runner::reset(TickContext* ctx) {
  if (!tree_) return;
  if (ctx) abort(tree_->root, *ctx);
  for (Rt& r : rt_) clear(r);
}

void Runner::abort(uint32_t id, TickContext& ctx) {
  Rt& r = rt_[id];
  if (!r.active) return;
  const Node& n = tree_->nodes[id];
  if (n.kind == Kind::Action) {
    if (ctx.actions && ctx.bb) {
      ActionCall c{n.action, n.args, *ctx.bb, ctx.agent, ctx.dt, ctx.time, false, Phase::Abort};
      ctx.actions->call(c);
    }
  } else {
    for (uint32_t c : n.children) abort(c, ctx);
  }
  clear(r);
}

Status Runner::exec(uint32_t id, TickContext& ctx) {
  Rt& r = rt_[id];
  const Node& n = tree_->nodes[id];
  const Status s = run(id, r, n, ctx);
  Rt& r2 = rt_[id];   // (same storage; rt_ is never resized while running)
  r2.last = s;
  r2.stamp = tick_;
  if (s == Status::Running) r2.active = true; else clear(r2);
  return s;
}

Status Runner::run(uint32_t id, Rt& r, const Node& n, TickContext& ctx) {
  Blackboard& bb = *ctx.bb;
  const auto& ch = n.children;
  switch (n.kind) {
    case Kind::Sequence:
    case Kind::Selector: {
      const bool seq = n.kind == Kind::Sequence;
      const Status stop = seq ? Status::Failure : Status::Success;   // result that ends the node
      if (!r.active) { r.child = 0; r.child_running = false; }
      const uint32_t start = n.reactive ? 0 : r.child;
      for (uint32_t i = start; i < ch.size(); ++i) {
        const Status s = exec(ch[i], ctx);
        if (s == Status::Running) {
          if (r.child_running && r.child != i) abort(ch[r.child], ctx);
          r.child = i; r.child_running = true;
          return Status::Running;
        }
        if (s == stop) {
          if (r.child_running && r.child > i) abort(ch[r.child], ctx);   // a reactive check that now fails drops the branch that was running
          return stop;
        }
        r.child_running = false;
      }
      return seq ? Status::Success : Status::Failure;
    }
    case Kind::Parallel: {
      if (!r.active) { r.done_mask = 0; r.ok_mask = 0; }
      uint32_t ok = 0, bad = 0, run_n = 0;
      for (uint32_t i = 0; i < ch.size(); ++i) {
        const uint32_t bit = 1u << i;
        if (r.done_mask & bit) { if (r.ok_mask & bit) ++ok; else ++bad; continue; }
        const Status s = exec(ch[i], ctx);
        if (s == Status::Running) { ++run_n; continue; }
        r.done_mask |= bit;
        if (s == Status::Success) { r.ok_mask |= bit; ++ok; } else ++bad;
      }
      Status res = Status::Running;
      if (n.any) { if (ok > 0) res = Status::Success; else if (bad == ch.size()) res = Status::Failure; }
      else { if (bad > 0) res = Status::Failure; else if (ok == ch.size()) res = Status::Success; }
      if (res != Status::Running && run_n > 0) for (uint32_t i = 0; i < ch.size(); ++i) if (!(r.done_mask & (1u << i))) abort(ch[i], ctx);
      return res;
    }
    case Kind::Random: {
      if (!r.active) {
        float total = 0;
        for (size_t i = 0; i < ch.size(); ++i) total += n.weights.empty() ? 1.f : n.weights[i];
        float pick = rand01() * total;
        r.child = static_cast<uint32_t>(ch.size() - 1);
        for (size_t i = 0; i < ch.size(); ++i) { pick -= n.weights.empty() ? 1.f : n.weights[i]; if (pick < 0) { r.child = static_cast<uint32_t>(i); break; } }
      }
      return exec(ch[r.child], ctx);
    }
    case Kind::Inverter: {
      const Status s = exec(ch[0], ctx);
      return s == Status::Running ? s : s == Status::Success ? Status::Failure : Status::Success;
    }
    case Kind::Succeeder: { const Status s = exec(ch[0], ctx); return s == Status::Running ? s : Status::Success; }
    case Kind::Failer: { const Status s = exec(ch[0], ctx); return s == Status::Running ? s : Status::Failure; }
    case Kind::Repeat: {
      if (!r.active) r.n = 0;
      const Status s = exec(ch[0], ctx);
      if (s == Status::Running) return s;
      if (s == Status::Failure) return Status::Failure;
      ++r.n;
      if (n.count > 0 && r.n >= n.count) return Status::Success;
      return Status::Running;     // run the child again next tick
    }
    case Kind::Retry: {
      if (!r.active) r.n = 0;
      const Status s = exec(ch[0], ctx);
      if (s == Status::Running) return s;
      if (s == Status::Success) return Status::Success;
      ++r.n;
      if (n.count > 0 && r.n >= n.count) return Status::Failure;
      return Status::Running;
    }
    case Kind::Cooldown: {
      if (!r.active && ctx.time < r.until) return Status::Failure;
      const Status s = exec(ch[0], ctx);
      if (s != Status::Running) { rt_[id].until = ctx.time + n.seconds; }
      return s;
    }
    case Kind::Timeout: {
      if (!r.active) r.t = 0;
      r.t += ctx.dt;
      if (r.t > n.seconds) { abort(ch[0], ctx); return Status::Failure; }
      return exec(ch[0], ctx);
    }
    case Kind::If: {
      const bool ok = evaluate_all(n.checks, bb);
      if (!r.active) { if (!ok) return Status::Failure; }
      else if (n.reactive && !ok) { abort(ch[0], ctx); return Status::Failure; }
      return exec(ch[0], ctx);
    }
    case Kind::Wait: {
      if (!r.active) { r.t = 0; r.limit = n.seconds + n.extra * rand01(); }
      r.t += ctx.dt;
      return r.t >= r.limit ? Status::Success : Status::Running;
    }
    case Kind::Condition: return evaluate_all(n.checks, bb) ? Status::Success : Status::Failure;
    case Kind::Set: {
      if (n.op == "erase") { bb.erase(n.key); return Status::Success; }
      Value v = n.value;
      if (!n.from.empty()) { const Value* f = bb.get(n.from); if (!f) return Status::Failure; v = *f; }
      if (n.op == "add") { v = Value::number(bb.number(n.key, 0) + v.n); }
      bb.set(n.key, v);
      return Status::Success;
    }
    case Kind::Action: {
      ActionCall c{n.action, n.args, bb, ctx.agent, ctx.dt, ctx.time, !r.active, Phase::Update};
      if (!ctx.actions) return Status::Failure;
      return ctx.actions->call(c);
    }
    case Kind::StateMachine: {
      if (!r.active) { r.state = n.initial; r.t = 0; r.finished = 0; if (!n.state_key.empty()) bb.set_text(n.state_key, n.states[r.state].name); }
      r.t += ctx.dt;
      auto fire = [&](const Transition& t) {
        if (t.after >= 0 && r.t < t.after) return false;
        if (t.on_finish && !(r.finished && (t.on_finish == 3 || t.on_finish == r.finished))) return false;
        return evaluate_all(t.checks, bb);
      };
      const Transition* hit = nullptr;
      for (const Transition& t : n.any_transitions) if (t.to != r.state && fire(t)) { hit = &t; break; }
      if (!hit) for (const Transition& t : n.states[r.state].transitions) if (fire(t)) { hit = &t; break; }
      if (hit) {
        abort(n.states[r.state].node, ctx);
        r.state = hit->to; r.t = 0; r.finished = 0;
        if (!n.state_key.empty()) bb.set_text(n.state_key, n.states[r.state].name);
      }
      const Status s = exec(n.states[r.state].node, ctx);
      if (s != Status::Running) r.finished = s == Status::Success ? 1 : 2; else r.finished = 0;
      if (s != Status::Running && n.states[r.state].final) return s;
      return Status::Running;
    }
  }
  return Status::Failure;
}

}  // namespace ignis::ai
