// Game AI core: a blackboard, behaviour trees and state machines (JSON assets), no ECS or physics dependency.
//
// A tree document is JSON:
//   {"format": "ignis-ai", "version": 1, "trees": {"guard": {"blackboard": {"speed": 3}, "root": { ...node... }}}}
// Node kinds ("type"):
//   sequence / selector   children left to right; "reactive": true re-checks earlier children every tick (and aborts a running later one)
//   parallel              all children every tick; "policy": "all" (default: success when all succeed, fail on the first failure) or "any"
//   random                runs one randomly chosen child per activation ("weights": [..] optional)
//   inverter / succeeder / failer      decorators over "child"
//   repeat                "count" times (0 = forever), fails if the child fails;  retry: until the child succeeds, at most "count" times (0 = forever)
//   cooldown / timeout    "seconds"; cooldown fails while cooling down after the child ran, timeout aborts the child and fails when it runs too long
//   if                    "checks": [...]; runs "child" while they hold (reactive unless "reactive": false: aborts the child and fails when they stop holding)
//   wait                  "seconds" (+ optional "random" extra seconds)
//   condition             "checks": [...] all must hold
//   set                   "key" + "value" (number / bool / text / [x,y,z]) or "from": other key; "op": "add" adds the number
//   action                "name" + any other fields as arguments, run by an ActionFn the host registers
//   subtree               "tree": name of another tree of the document, inlined at load
//   state_machine         "states": [{"name", "node": {...}, "transitions": [{"to", "checks", "after", "on": "success|failure|finish"}], "final"}], "any": [transitions
//                         tried from every state], "initial": name, "state_key": blackboard key that receives the current state's name
// Any node may carry a "name" ("label" on action nodes, whose "name" is the action to run) shown in editor views.
// A check is {"key": k, "op": "==|!=|<|<=|>|>=|set|unset|true|false", "value": v | "other": key} or the shorthand "key" / "!key".
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "scene/json.h"

namespace ignis::ai {

enum class Status : uint8_t { Failure = 0, Success = 1, Running = 2 };
const char* status_name(Status s);

struct Value {
  enum class Type : uint8_t { None, Bool, Number, Vec3, Entity, Text };
  Type type = Type::None;
  double n = 0;
  float v[3] = {0, 0, 0};
  uint64_t entity = 0;
  std::string s;
  static Value boolean(bool b) { Value x; x.type = Type::Bool; x.n = b ? 1 : 0; return x; }
  static Value number(double d) { Value x; x.type = Type::Number; x.n = d; return x; }
  static Value vec3(float a, float b, float c) { Value x; x.type = Type::Vec3; x.v[0] = a; x.v[1] = b; x.v[2] = c; return x; }
  static Value ent(uint64_t e) { Value x; x.type = Type::Entity; x.entity = e; return x; }
  static Value text(std::string t) { Value x; x.type = Type::Text; x.s = std::move(t); return x; }
  bool truthy() const;
  bool operator==(const Value& o) const;
  std::string describe() const;
};

class Blackboard {
 public:
  void set(const std::string& key, Value v);
  const Value* get(const std::string& key) const;
  bool has(const std::string& key) const { return get(key) != nullptr; }
  bool erase(const std::string& key);
  void clear();
  void set_number(const std::string& k, double d) { set(k, Value::number(d)); }
  void set_bool(const std::string& k, bool b) { set(k, Value::boolean(b)); }
  void set_vec3(const std::string& k, const float p[3]) { set(k, Value::vec3(p[0], p[1], p[2])); }
  void set_entity(const std::string& k, uint64_t e) { set(k, Value::ent(e)); }
  void set_text(const std::string& k, const std::string& t) { set(k, Value::text(t)); }
  double number(const std::string& k, double def = 0) const;
  bool boolean(const std::string& k, bool def = false) const;
  bool vec3(const std::string& k, float out[3]) const;
  uint64_t entity(const std::string& k, uint64_t def = 0) const;
  std::string text(const std::string& k, const std::string& def = {}) const;
  const std::map<std::string, Value>& all() const { return values_; }
  uint32_t revision() const { return revision_; }   // bumped on every change (for debug views)

 private:
  std::map<std::string, Value> values_;
  uint32_t revision_ = 0;
};

struct Check {
  enum class Op : uint8_t { Eq, Ne, Lt, Le, Gt, Ge, Set, Unset, True, False };
  std::string key;
  Op op = Op::True;
  Value value;
  std::string other;   // compare with this blackboard key instead of `value`
};
bool evaluate(const Check& c, const Blackboard& bb);
bool evaluate_all(const std::vector<Check>& checks, const Blackboard& bb);

enum class Kind : uint8_t { Sequence, Selector, Parallel, Random, Inverter, Succeeder, Failer, Repeat, Retry, Cooldown, Timeout, If, Wait, Condition, Set, Action, StateMachine };
const char* kind_name(Kind k);

struct Transition {
  uint32_t to = 0;
  std::vector<Check> checks;
  float after = -1;        // seconds in the state
  int on_finish = 0;       // 0 none, 1 child succeeded, 2 child failed, 3 either
};
struct StateInfo {
  std::string name;
  uint32_t node = 0;
  std::vector<Transition> transitions;
  bool final = false;
};

struct Node {
  Kind kind = Kind::Sequence;
  std::string name;                  // label for debug views (optional)
  std::vector<uint32_t> children;
  uint32_t parent = UINT32_MAX;
  float seconds = 0, extra = 0;
  int count = 0;
  bool reactive = false, any = false;
  std::vector<float> weights;
  std::vector<Check> checks;
  std::string key, from, op;         // set
  Value value;
  std::string action;                // action name
  json::Value args;                  // action node: the whole JSON object
  std::vector<StateInfo> states;
  std::vector<Transition> any_transitions;
  uint32_t initial = 0;
  std::string state_key;
};

struct Tree {
  std::string name;
  std::vector<Node> nodes;
  uint32_t root = 0;
  Blackboard defaults;
  json::Value source;                // the JSON the tree came from (editing it and re-loading is how the editor saves)
};

class Document {
 public:
  // Replaces the contents; false with an explanation when anything is invalid (nothing changes then).
  bool load(const json::Value& doc, std::string* error);
  bool load_text(const std::string& text, std::string* error);
  bool load_file(const std::string& path, std::string* error);
  json::Value to_json() const;       // {"format": ..., "trees": {...}} from the sources
  const Tree* find(const std::string& name) const;
  std::vector<std::string> names() const;
  // Add / replace one tree from its JSON ({"root": ...}); false + error if invalid.
  bool set_tree(const std::string& name, const json::Value& tree, std::string* error);
  void remove_tree(const std::string& name) { trees_.erase(name); }
  const std::map<std::string, Tree>& trees() const { return trees_; }
 private:
  std::map<std::string, Tree> trees_;
};

enum class Phase : uint8_t { Update, Abort };
struct ActionCall {
  const std::string& name;
  const json::Value& args;           // the action node's JSON object
  Blackboard& bb;
  uint64_t agent = 0;
  float dt = 0;
  double time = 0;
  bool first = false;                // the first call of this run of the action
  Phase phase = Phase::Update;       // Abort: the tree dropped the action while it was Running; the return value is ignored
};
using ActionFn = std::function<Status(ActionCall&)>;

// Name -> function table; a fallback gets every name that has no entry (the script bridge). Unknown names fail and are remembered in `missing`.
class ActionRegistry {
 public:
  void add(const std::string& name, ActionFn fn) { fns_[name] = std::move(fn); }
  void set_fallback(ActionFn fn) { fallback_ = std::move(fn); }
  Status call(ActionCall& c);
  bool has(const std::string& name) const { return fns_.count(name) != 0; }
  std::set<std::string> missing;
 private:
  std::map<std::string, ActionFn> fns_;
  ActionFn fallback_;
};

struct TickContext {
  Blackboard* bb = nullptr;
  ActionRegistry* actions = nullptr;
  uint64_t agent = 0;
  float dt = 0;
  double time = 0;
};

// One running instance of a tree. The tree must outlive the runner (a reloaded document invalidates it: call set_tree again).
class Runner {
 public:
  Runner() = default;
  explicit Runner(const Tree* t, uint32_t seed = 1) { set_tree(t, seed); }
  void set_tree(const Tree* t, uint32_t seed = 1);
  const Tree* tree() const { return tree_; }
  // Runs the tree once. A finished tree (Success / Failure) starts again on the next call.
  Status tick(TickContext& ctx);
  // Aborts whatever is running (actions get Phase::Abort) and forgets all progress.
  void reset(TickContext* ctx);

  struct NodeInfo { Status last = Status::Failure; bool active = false; uint32_t stamp = 0; uint32_t state = 0; float timer = 0; };
  NodeInfo info(uint32_t node) const;
  uint32_t ticks() const { return tick_; }
  Status last_status() const { return last_; }
  // Name of the active state of a state machine node.
  std::string state_name(uint32_t node) const;

 private:
  struct Rt {
    bool active = false;
    bool child_running = false;
    uint32_t child = 0;
    float t = 0, limit = 0;
    int n = 0;
    uint32_t done_mask = 0, ok_mask = 0;
    uint32_t state = 0;
    int finished = 0;               // state machines: how the state's child last ended (0 none, 1 success, 2 failure)
    bool first = true;
    double until = 0;               // cooldown
    Status last = Status::Failure;
    uint32_t stamp = 0;
  };
  const Tree* tree_ = nullptr;
  std::vector<Rt> rt_;
  uint32_t tick_ = 0, rng_ = 1;
  Status last_ = Status::Failure;

  Status exec(uint32_t id, TickContext& ctx);
  Status run(uint32_t id, Rt& r, const Node& n, TickContext& ctx);
  void abort(uint32_t id, TickContext& ctx);
  void clear(Rt& r);
  float rand01();
};

}  // namespace ignis::ai
