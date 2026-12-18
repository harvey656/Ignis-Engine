// Visual scripting (docs/VISUAL_SCRIPTING.md): node graphs with execution pins (what runs, in which order) and data pins (values), saved
// as .igscript files, compiled to a Program and run by an Instance (one per entity that uses the graph).
//
// Events (Start, Update, custom events, and the engine's in later stages) start chains of impure nodes that follow exec links; pure nodes
// (math, comparisons, getters) have no exec pins and are evaluated whenever an input needs them. Delay suspends a chain; loops and Sequence
// resume themselves when the chain they started ends. A step limit stops runaway loops. Hosts add their own nodes with register_node().
#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "scene/json.h"

namespace ignis::sg {

// Pin types. Exec pins carry control flow; Any pins take their type from what is connected (math works on Int, Float and Vec3 alike).
enum class Type : uint8_t { Exec, Any, Bool, Int, Float, Vec3, Entity, String };
const char* type_name(Type t);
bool type_from_name(const std::string& s, Type* out);

struct Value {
  Type type = Type::Float;
  bool b = false;
  int64_t i = 0;
  float f = 0.f;
  std::array<float, 3> v{0, 0, 0};
  uint64_t e = 0;          // Entity: a host handle (0: none)
  std::string s;

  static Value boolean(bool x) { Value r; r.type = Type::Bool; r.b = x; return r; }
  static Value integer(int64_t x) { Value r; r.type = Type::Int; r.i = x; return r; }
  static Value number(float x) { Value r; r.type = Type::Float; r.f = x; return r; }
  static Value vec3(float x, float y, float z) { Value r; r.type = Type::Vec3; r.v = {x, y, z}; return r; }
  static Value entity(uint64_t x) { Value r; r.type = Type::Entity; r.e = x; return r; }
  static Value string(std::string x) { Value r; r.type = Type::String; r.s = std::move(x); return r; }
  static Value zero(Type t);   // the default of a type

  // Conversions (Int <-> Float, Bool -> Int/Float, anything -> String); `as` returns the value converted to `t`.
  Value as(Type t) const;
  float to_float() const;
  int64_t to_int() const;
  bool to_bool() const;
  std::string to_string() const;
  bool operator==(const Value& o) const;
};
bool can_convert(Type from, Type to);

struct PinDef {
  std::string name;
  Type type;
  Value def;   // an unconnected input's value
};

struct NodeDef;
class Instance;

// What a node implementation sees while it runs.
struct Ctx {
  Instance& inst;
  uint32_t node;        // index in the Program
  int entry = 0;        // impure nodes: which exec input started it
  bool resume = false;  // true when a chain it started (push_resume) ended and it runs again
  Value in(int input);                  // evaluates an input (its link, or its literal value)
  void out(int output, Value v);        // sets an output (pure: for this evaluation; impure: until it runs again)
  std::vector<Value>& state();          // per-node storage of this instance (loop counters, flags)
  const Value& prop(int i) const;
  void push_resume();                   // run this node again (resume = true) when the chain about to start ends
  void delay(float seconds);            // continue from exec output 0 after `seconds` (latent; the chain ends now)
  void error(const std::string& msg);   // a runtime error on this node (logged; the chain stops)
  void* host() const;                   // Instance::set_host
};

// A node implementation: impure nodes return the exec output to follow (-1: the chain ends here); pure nodes return 0.
using NodeFn = int (*)(Ctx&);

struct NodeDef {
  std::string type;       // "Branch"
  std::string category;   // "Flow"
  std::string help;
  std::vector<PinDef> inputs, outputs;   // exec pins included (type Exec)
  std::vector<PinDef> props;             // settings that are not pins (an event's name, a variable's name, a constant)
  bool event = false;     // starts chains (one exec output, no exec input); fired by name (its type, or its Name property for CustomEvent)
  NodeFn fn = nullptr;
  bool pure() const;      // no exec pins
};

// Every node type, in menu order; hosts add theirs (before compiling graphs that use them). Re-registering a type replaces it.
const std::vector<NodeDef>& node_library();
const NodeDef* find_def(const std::string& type);
void register_node(NodeDef def);

struct Node {
  uint32_t id = 0;
  std::string type;
  float x = 0, y = 0;
  std::vector<Value> inputs;   // literal values of data inputs (exec pins: unused), one per NodeDef input
  std::vector<Value> props;
};

struct Link {
  uint32_t from = 0, from_pin = 0;   // a node's output
  uint32_t to = 0, to_pin = 0;       // a node's input
  bool operator==(const Link& o) const { return from == o.from && from_pin == o.from_pin && to == o.to && to_pin == o.to_pin; }
};

struct Variable {
  std::string name;
  Type type = Type::Float;
  Value value;   // starting value
};

// A function of a graph: a chain that starts at its FunctionEntry node (whose outputs are the parameters) and ends at a FunctionReturn
// (whose inputs are the results); CallFunction nodes run it and give the results. Their pins follow the signature.
struct Function {
  std::string name;
  std::vector<PinDef> inputs, outputs;   // parameters and results (data types only)
};

struct Graph {
  std::vector<Node> nodes;
  std::vector<Link> links;
  std::vector<Variable> variables;
  std::vector<Function> functions;
  uint32_t next_id = 1;

  // A node's definition: the library's, or for FunctionEntry / FunctionReturn / CallFunction naming one of `functions`, one built from its
  // signature (valid until that signature changes). Use it (not find_def) for a graph's nodes.
  const NodeDef* def(const Node& n) const;
  std::shared_ptr<const NodeDef> def_shared(const Node& n) const;   // the built ones (null for library nodes)
  Function* function(const std::string& name);
  const Function* function(const std::string& name) const;
  // After changing a function's signature (or a node's function): every node gets the inputs its definition has, links to pins that
  // went away or no longer fit are dropped.
  void fit_pins();
  void fit(Node& n);

  uint32_t add(const std::string& type, float x = 0, float y = 0);   // 0 for an unknown type
  Node* find(uint32_t id);
  const Node* find(uint32_t id) const;
  void remove(uint32_t id);   // and its links
  // Connects an output to an input. Exec pins only to exec pins; an exec output and a data input take one link (a new one replaces it).
  // False for missing nodes / pins, wrong directions, exec-to-data, types that do not convert, or a loop through pure nodes.
  bool connect(uint32_t from, uint32_t from_pin, uint32_t to, uint32_t to_pin);
  bool connect(uint32_t from, const std::string& out, uint32_t to, const std::string& in);   // by pin name
  void disconnect(uint32_t to, uint32_t to_pin);                  // the link into an input (data) / every link into it (exec)
  void disconnect_output(uint32_t from, uint32_t from_pin);
  int input_index(uint32_t node, const std::string& name) const;   // -1 if none
  int output_index(uint32_t node, const std::string& name) const;
  int prop_index(uint32_t node, const std::string& name) const;
  bool set_input(uint32_t node, const std::string& name, Value v);
  bool set_prop(uint32_t node, const std::string& name, Value v);
  const Link* link_into(uint32_t to, uint32_t to_pin) const;      // a data input's link
  Variable* variable(const std::string& name);
  const Variable* variable(const std::string& name) const;

  mutable std::map<std::string, std::shared_ptr<NodeDef>> sig_defs_;   // the built definitions (a cache)
};

json::Value to_json(const Graph& g);
// Unknown node types, pins and properties are dropped with a note in `warnings`; false (and *err) on malformed files.
bool from_json(const json::Value& v, Graph* g, std::string* err, std::string* warnings = nullptr);
bool load(const std::string& path, Graph* g, std::string* err, std::string* warnings = nullptr);
bool save(const std::string& path, const Graph& g, std::string* err);

// ---- compiling -------------------------------------------------------------------------------------------------------------------------
struct Diagnostic {
  uint32_t node = 0;   // 0: the graph as a whole
  std::string message;
};

struct Program {
  struct Src {
    int32_t node = -1;   // index of the node producing it (-1: the literal `value`)
    uint32_t pin = 0;
    Value value;
  };
  struct Next {
    int32_t node = -1;   // -1: nothing linked
    uint32_t pin = 0;    // which exec input of that node
  };
  struct CNode {
    uint32_t id = 0;                  // the graph node it came from
    const NodeDef* def = nullptr;
    std::vector<Src> inputs;          // per NodeDef input (exec inputs: unused)
    std::vector<Next> next;           // per NodeDef output (data outputs: unused)
    std::vector<Type> out_types;      // resolved output types
    std::vector<Type> in_types;       // resolved input types (what in() converts to)
    std::vector<Value> props;
    int32_t var = -1;                 // GetVariable / SetVariable: the variable's slot
  };
  std::vector<CNode> nodes;
  std::map<std::string, std::vector<uint32_t>> events;   // event name -> nodes
  std::map<std::string, uint32_t> functions;              // function name -> its FunctionEntry node
  std::vector<std::shared_ptr<const NodeDef>> owned;      // the function nodes' definitions
  std::vector<Variable> variables;
  bool ok = false;
  std::vector<Diagnostic> errors, warnings;
};

// Type checks and resolves the graph. A Program with errors does not run (Instance::fire does nothing).
std::shared_ptr<const Program> compile(const Graph& g);

// ---- running ------------------------------------------------------------------------------------------------------------------------------
class Instance {
 public:
  explicit Instance(std::shared_ptr<const Program> p, uint64_t self = 0, uint64_t seed = 0x9E3779B97F4A7C15ull);
  const Program& program() const { return *prog_; }

  // Runs every node of event `name` (Start, Update, a custom event's name, an engine event) with `args` as its data outputs, then
  // returns. False if the program has errors or no such event.
  bool fire(const std::string& name, const std::vector<Value>& args = {});
  void start() { fire("Start"); }
  // Runs function `name` with `args` (its parameters) and writes its results (as many as it has) to *results. False if there is none.
  bool call(const std::string& name, const std::vector<Value>& args, std::vector<Value>* results);
  void return_from(uint32_t node);   // FunctionReturn: the results of the innermost call, and that call ends
  // Advances the clock (Time, Delay) by dt, resumes Delays that are due, then fires Update(dt).
  void update(float dt);

  Value get(const std::string& variable) const;            // Float 0 if there is no such variable
  bool set(const std::string& variable, const Value& v);   // converted to the variable's type; false if none / no conversion
  float time() const { return time_; }
  uint64_t self() const { return self_; }
  void set_host(void* h) { host_ = h; }
  void* host() const { return host_; }

  using LogFn = std::function<void(const std::string&)>;
  void set_log(LogFn f) { log_ = std::move(f); }   // Print and runtime errors (default: stderr)
  void log(const std::string& line);
  const std::vector<std::string>& runtime_errors() const { return rt_errors_; }   // the last 32
  size_t pending_delays() const { return delays_.size(); }
  uint64_t steps() const { return steps_total_; }   // nodes run so far
  static constexpr uint32_t kMaxSteps = 100000;      // per fire / resumed delay: more is a runaway loop
  float random01();
  // Debugging: the instance time at which program node `k` last ran (impure) or was evaluated (pure); negative if never. And the
  // variables' current values, in Program::variables order.
  float last_run(uint32_t k) const { return k < ran_.size() ? ran_[k] : -1.f; }
  const std::vector<Value>& variable_values() const { return vars_; }

 private:
  friend struct Ctx;
  struct Frame { uint32_t node; int entry; };
  struct Pending { float at; uint32_t node; };
  void run(uint32_t node, int entry);                // a chain from `node`'s exec input `entry`, with loops and resumes
  int exec_node(uint32_t node, int entry, bool resume);   // the exec output to follow (-1: none)
  Value eval(uint32_t node, int input);                 // evaluates an input of `node`
  Value pull(uint32_t node, uint32_t pin);              // an output of `node`: pure nodes run now, impure ones give their last value
  void runtime_error(uint32_t node, const std::string& msg);

  std::shared_ptr<const Program> prog_;
  uint64_t self_ = 0;
  uint64_t rng_;
  void* host_ = nullptr;
  float time_ = 0.f;
  std::vector<Value> vars_;
  std::vector<std::vector<Value>> outs_;    // per node: last outputs (impure) / scratch (pure)
  std::vector<std::vector<Value>> state_;   // per node: Ctx::state()
  std::vector<Pending> delays_;
  std::vector<Frame>* stack_ = nullptr;     // of the chain running now (push_resume)
  bool abort_ = false;
  uint32_t steps_ = 0;
  uint64_t steps_total_ = 0;
  int depth_ = 0;                           // nested fires (CallEvent)
  int pull_depth_ = 0;                      // nested pure evaluations
  int delayed_out_ = -2;                    // set by Ctx::delay
  float delay_for_ = 0.f;
  LogFn log_;
  std::vector<std::string> rt_errors_;
  std::vector<float> ran_;
  std::vector<std::vector<Value>*> ret_stack_;
  bool returning_ = false;
};

}  // namespace ignis::sg
