#include "render/material_graph.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>

namespace ignis::matgraph {

const char* type_name(Type t) {
  switch (t) {
    case Type::Float: return "float";
    case Type::Float2: return "float2";
    case Type::Float3: return "float3";
    case Type::Float4: return "float4";
    default: return "any";
  }
}

namespace {

constexpr Type A = Type::Any, F = Type::Float, F2 = Type::Float2, F3 = Type::Float3, F4 = Type::Float4;
using V = std::array<float, 4>;

std::vector<NodeDef> make_library() {
  std::vector<NodeDef> L;
  auto add = [&](NodeDef d) { L.push_back(std::move(d)); };
  // output
  add({"Output", "Output", "The material: unconnected pins keep the material's own values (colour, maps, factors).",
       {{"BaseColor", F3, {1, 1, 1, 0}}, {"Opacity", F, {1, 0, 0, 0}}, {"Metallic", F}, {"Roughness", F, {0.8f, 0, 0, 0}},
        {"Normal", F3, {0, 0, 1, 0}}, {"AO", F, {1, 0, 0, 0}}, {"Emissive", F3}},
       {}, {}});
  // inputs
  add({"TexCoord", "Inputs", "The mesh's texture coordinates, times Tiling.", {}, {{"UV", F2}}, {{"Tiling", PropKind::Float4, {1, 1, 0, 0}}}});
  add({"WorldPosition", "Inputs", "The pixel's position in the world (metres).", {}, {{"Position", F3}}, {}});
  add({"WorldNormal", "Inputs", "The surface normal in the world (before normal maps).", {}, {{"Normal", F3}}, {}});
  add({"ViewDirection", "Inputs", "Unit vector from the pixel towards the camera.", {}, {{"Direction", F3}}, {}});
  add({"Time", "Inputs", "Seconds since the game started, times Speed.", {}, {{"Time", F}}, {{"Speed", PropKind::Float4, {1, 0, 0, 0}}}});
  // constants
  add({"Constant", "Constants", "A number.", {}, {{"Value", F}}, {{"Value", PropKind::Float4}}});
  add({"Constant2", "Constants", "Two numbers.", {}, {{"Value", F2}}, {{"Value", PropKind::Float4}}});
  add({"Constant3", "Constants", "Three numbers.", {}, {{"Value", F3}}, {{"Value", PropKind::Float4}}});
  add({"Color", "Constants", "A colour (linear).", {}, {{"RGB", F3}, {"A", F}, {"RGBA", F4}}, {{"Value", PropKind::Float4, {1, 1, 1, 1}}}});
  // parameters
  add({"ScalarParameter", "Parameters", "A number that material instances and scripts can change without recompiling.", {}, {{"Value", F}},
       {{"Name", PropKind::String, {}, "Scalar"}, {"Value", PropKind::Float4}}});
  add({"VectorParameter", "Parameters", "A colour or vector that material instances and scripts can change.", {}, {{"RGB", F3}, {"A", F}, {"RGBA", F4}},
       {{"Name", PropKind::String, {}, "Color"}, {"Value", PropKind::Float4, {1, 1, 1, 1}}}});
  add({"TextureSample", "Parameters", "Samples a texture parameter (UV: the mesh's when unconnected). Normal map: unpacks a tangent-space normal.",
       {{"UV", F2}}, {{"RGB", F3}, {"R", F}, {"G", F}, {"B", F}, {"A", F}, {"RGBA", F4}},
       {{"Name", PropKind::String, {}, "Texture"}, {"Texture", PropKind::String}, {"NormalMap", PropKind::Bool}, {"Color", PropKind::Bool, {1, 0, 0, 0}}}});
  // math
  auto bin = [&](const char* t, const char* help, V a, V b) { add({t, "Math", help, {{"A", A, a}, {"B", A, b}}, {{"Result", A}}, {}}); };
  bin("Add", "A + B", {0, 0, 0, 0}, {0, 0, 0, 0});
  bin("Subtract", "A - B", {0, 0, 0, 0}, {0, 0, 0, 0});
  bin("Multiply", "A * B", {1, 0, 0, 0}, {1, 0, 0, 0});
  bin("Divide", "A / B", {1, 0, 0, 0}, {1, 0, 0, 0});
  bin("Min", "The smaller of A and B", {0, 0, 0, 0}, {0, 0, 0, 0});
  bin("Max", "The larger of A and B", {0, 0, 0, 0}, {0, 0, 0, 0});
  add({"Power", "Math", "Base raised to Exponent", {{"Base", A, {1, 0, 0, 0}}, {"Exponent", A, {2, 0, 0, 0}}}, {{"Result", A}}, {}});
  add({"Lerp", "Math", "Blend from A to B by Alpha", {{"A", A}, {"B", A, {1, 0, 0, 0}}, {"Alpha", A, {0.5f, 0, 0, 0}}}, {{"Result", A}}, {}});
  add({"Clamp", "Math", "X kept between Min and Max", {{"X", A}, {"Min", A}, {"Max", A, {1, 0, 0, 0}}}, {{"Result", A}}, {}});
  add({"Step", "Math", "1 where X >= Edge, else 0", {{"Edge", A, {0.5f, 0, 0, 0}}, {"X", A}}, {{"Result", A}}, {}});
  add({"SmoothStep", "Math", "Smooth 0..1 as X goes from Edge0 to Edge1", {{"Edge0", A}, {"Edge1", A, {1, 0, 0, 0}}, {"X", A}}, {{"Result", A}}, {}});
  add({"Remap", "Math", "X mapped from [InMin, InMax] to [OutMin, OutMax]",
       {{"X", A}, {"InMin", F}, {"InMax", F, {1, 0, 0, 0}}, {"OutMin", F}, {"OutMax", F, {1, 0, 0, 0}}}, {{"Result", A}}, {}});
  auto un = [&](const char* t, const char* help, V d = {0, 0, 0, 0}) { add({t, "Math", help, {{"X", A, d}}, {{"Result", A}}, {}}); };
  un("OneMinus", "1 - X");
  un("Saturate", "X clamped to 0..1");
  un("Abs", "|X|");
  un("Negate", "-X");
  un("Sin", "sin(X), radians");
  un("Cos", "cos(X), radians");
  un("Frac", "The fractional part of X");
  un("Floor", "X rounded down");
  un("Sqrt", "Square root of X", {1, 0, 0, 0});
  add({"Normalize", "Vector", "X scaled to length 1", {{"X", A, {0, 0, 1, 0}}}, {{"Result", A}}, {}});
  add({"Length", "Vector", "The length of X", {{"X", A}}, {{"Result", F}}, {}});
  add({"Distance", "Vector", "The distance between A and B", {{"A", A}, {"B", A}}, {{"Result", F}}, {}});
  add({"Dot", "Vector", "Dot product of A and B", {{"A", A}, {"B", A}}, {{"Result", F}}, {}});
  add({"Cross", "Vector", "Cross product of A and B", {{"A", F3, {1, 0, 0, 0}}, {"B", F3, {0, 1, 0, 0}}}, {{"Result", F3}}, {}});
  add({"Append", "Vector", "A followed by B (at most 4 components)", {{"A", A}, {"B", A}}, {{"Result", A}}, {}});
  add({"Mask", "Vector", "Picks components of X: Channels is a swizzle such as \"xy\" or \"rgb\"", {{"X", A}}, {{"Result", A}},
       {{"Channels", PropKind::String, {}, "x"}}});
  add({"Split", "Vector", "The components of X", {{"X", A}}, {{"X", F}, {"Y", F}, {"Z", F}, {"W", F}}, {}});
  add({"Combine", "Vector", "Builds a vector from four numbers", {{"X", F}, {"Y", F}, {"Z", F}, {"W", F, {1, 0, 0, 0}}}, {{"XYZW", F4}, {"XYZ", F3}, {"XY", F2}}, {}});
  // utility
  add({"Panner", "Utility", "UV moving at Speed per second (UV: the mesh's when unconnected)", {{"UV", F2}, {"Speed", F2, {0.1f, 0, 0, 0}}}, {{"UV", F2}}, {}});
  add({"TilingOffset", "Utility", "UV * Tiling + Offset (UV: the mesh's when unconnected)", {{"UV", F2}, {"Tiling", F2, {1, 1, 0, 0}}, {"Offset", F2}}, {{"UV", F2}}, {}});
  add({"Fresnel", "Utility", "Rim term: (1 - N.V)^Exponent (Normal: the surface's when unconnected)", {{"Exponent", F, {5, 0, 0, 0}}, {"Normal", F3}}, {{"Result", F}}, {}});
  add({"Noise", "Utility", "Smooth value noise in 0..1 (Position: world position when unconnected), summed over Octaves",
       {{"Position", F3}, {"Scale", F, {1, 0, 0, 0}}}, {{"Result", F}}, {{"Octaves", PropKind::Float4, {1, 0, 0, 0}}}});
  add({"Desaturate", "Utility", "Colour towards grey by Amount", {{"Color", F3, {1, 1, 1, 0}}, {"Amount", F, {1, 0, 0, 0}}}, {{"Result", F3}}, {}});
  add({"NormalStrength", "Utility", "Scales a tangent-space normal's slope", {{"Normal", F3, {0, 0, 1, 0}}, {"Strength", F, {1, 0, 0, 0}}}, {{"Result", F3}}, {}});
  add({"BlendNormals", "Utility", "Combines two tangent-space normals (detail normal B over A)", {{"A", F3, {0, 0, 1, 0}}, {"B", F3, {0, 0, 1, 0}}}, {{"Result", F3}}, {}});
  return L;
}

uint64_t fnv(const std::string& s) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
  return h;
}

std::string num(float f) {
  char b[32];
  std::snprintf(b, sizeof b, "%.9g", double(f));
  std::string s = b;
  if (s.find_first_of(".eEn") == std::string::npos) s += ".0";   // keep it a float literal ("inf"/"nan" are not produced by the UI)
  return s;
}
std::string vec(Type t, const V& v) {
  const int n = int(t);
  if (n <= 1) return num(v[0]);
  std::string s = std::string(type_name(t)) + "(";
  for (int k = 0; k < n; ++k) s += (k ? ", " : "") + num(v[size_t(k)]);
  return s + ")";
}

}  // namespace

const std::vector<NodeDef>& node_library() {
  static const std::vector<NodeDef> lib = make_library();
  return lib;
}

const NodeDef* find_def(const std::string& type) {
  for (const NodeDef& d : node_library())
    if (type == d.type) return &d;
  return nullptr;
}

// ---- Graph ----------------------------------------------------------------------------------------------------------------

uint32_t Graph::add(const std::string& type, float x, float y) {
  const NodeDef* d = find_def(type);
  if (!d) return 0;
  Node n;
  n.id = next_id++;
  n.type = type;
  n.x = x;
  n.y = y;
  for (const PinDef& p : d->inputs) { Input in; in.value = p.def; n.inputs.push_back(in); }
  for (const PropDef& p : d->props) { Prop pr; pr.v = p.def; pr.s = p.sdef; pr.b = p.def[0] != 0.f; n.props.push_back(pr); }
  nodes.push_back(std::move(n));
  return nodes.back().id;
}

Node* Graph::find(uint32_t id) {
  for (Node& n : nodes)
    if (n.id == id) return &n;
  return nullptr;
}
const Node* Graph::find(uint32_t id) const { return const_cast<Graph*>(this)->find(id); }

bool Graph::would_cycle(uint32_t from, uint32_t to) const {
  // a link to -> ... is fine unless `from` depends on `to` already (or is it)
  std::vector<uint32_t> stack{from}, seen;
  while (!stack.empty()) {
    const uint32_t id = stack.back();
    stack.pop_back();
    if (id == to) return true;
    if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
    seen.push_back(id);
    if (const Node* n = find(id))
      for (const Input& in : n->inputs)
        if (in.linked()) stack.push_back(in.node);
  }
  return false;
}

bool Graph::connect(uint32_t from, uint32_t out_pin, uint32_t to, uint32_t in_pin) {
  const Node* f = find(from);
  Node* t = find(to);
  if (!f || !t || from == to) return false;
  const NodeDef* fd = find_def(f->type);
  if (!fd || out_pin >= fd->outputs.size() || in_pin >= t->inputs.size()) return false;
  if (would_cycle(from, to)) return false;
  t->inputs[in_pin].node = from;
  t->inputs[in_pin].pin = out_pin;
  return true;
}

void Graph::disconnect(uint32_t to, uint32_t in_pin) {
  if (Node* t = find(to); t && in_pin < t->inputs.size()) t->inputs[in_pin].node = 0;
}

void Graph::remove(uint32_t id) {
  nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; }), nodes.end());
  for (Node& n : nodes)
    for (Input& in : n.inputs)
      if (in.node == id) in.node = 0;
}

int Graph::input_index(const Node& n, const std::string& pin) const {
  if (const NodeDef* d = find_def(n.type))
    for (size_t i = 0; i < d->inputs.size(); ++i)
      if (pin == d->inputs[i].name) return int(i);
  return -1;
}

int Graph::prop_index(const Node& n, const std::string& prop) const {
  if (const NodeDef* d = find_def(n.type))
    for (size_t i = 0; i < d->props.size(); ++i)
      if (prop == d->props[i].name) return int(i);
  return -1;
}

Prop* Graph::prop(uint32_t id, const std::string& name) {
  Node* n = find(id);
  if (!n) return nullptr;
  const int i = prop_index(*n, name);
  return i < 0 ? nullptr : &n->props[size_t(i)];
}

bool Graph::set_input_value(uint32_t id, const std::string& pin, std::array<float, 4> v) {
  Node* n = find(id);
  if (!n) return false;
  const int i = input_index(*n, pin);
  if (i < 0) return false;
  n->inputs[size_t(i)].value = v;
  return true;
}

uint32_t Graph::output_node() const {
  for (const Node& n : nodes)
    if (n.type == "Output") return n.id;
  return 0;
}

Graph default_graph() {
  Graph g;
  g.add("Output", 400, 0);
  return g;
}

// ---- JSON -----------------------------------------------------------------------------------------------------------------

json::Value to_json(const Graph& g) {
  json::Value root = json::Value::object();
  root.set("version", 1);
  json::Value arr = json::Value::array();
  for (const Node& n : g.nodes) {
    const NodeDef* d = find_def(n.type);
    if (!d) continue;
    json::Value o = json::Value::object();
    o.set("id", double(n.id));
    o.set("type", n.type);
    o.set("x", double(n.x));
    o.set("y", double(n.y));
    json::Value ins = json::Value::object();
    for (size_t i = 0; i < n.inputs.size() && i < d->inputs.size(); ++i) {
      const Input& in = n.inputs[i];
      json::Value iv = json::Value::object();
      if (in.linked()) { iv.set("node", double(in.node)); iv.set("pin", double(in.pin)); }
      else {
        json::Value a = json::Value::array();
        for (float f : in.value) a.push(double(f));
        iv.set("value", std::move(a));
      }
      ins.set(d->inputs[i].name, std::move(iv));
    }
    if (!n.inputs.empty()) o.set("inputs", std::move(ins));
    json::Value props = json::Value::object();
    for (size_t i = 0; i < n.props.size() && i < d->props.size(); ++i) {
      const Prop& p = n.props[i];
      switch (d->props[i].kind) {
        case PropKind::String: props.set(d->props[i].name, p.s); break;
        case PropKind::Bool: props.set(d->props[i].name, p.b); break;
        default: {
          json::Value a = json::Value::array();
          for (float f : p.v) a.push(double(f));
          props.set(d->props[i].name, std::move(a));
        }
      }
    }
    if (!n.props.empty()) o.set("props", std::move(props));
    arr.push(std::move(o));
  }
  root.set("nodes", std::move(arr));
  return root;
}

bool from_json(const json::Value& v, Graph* out, std::string* err, std::string* warnings) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
  if (!v.is_object()) return fail("not a material graph (expected an object)");
  const json::Value* nodes = v.find("nodes");
  if (!nodes || !nodes->is_array()) return fail("no \"nodes\" array");
  auto vec4 = [](const json::Value* a, V* d) {
    if (!a || !a->is_array()) return;
    for (size_t k = 0; k < 4 && k < a->as_array().size(); ++k)
      if (a->as_array()[k].is_number()) (*d)[k] = float(a->as_array()[k].as_number());
  };
  Graph g;
  for (const json::Value& nv : nodes->as_array()) {
    if (!nv.is_object()) return fail("a node is not an object");
    const json::Value* id = nv.find("id");
    const json::Value* type = nv.find("type");
    if (!id || !id->is_number() || !type || !type->is_string()) return fail("a node without id or type");
    const uint32_t nid = uint32_t(id->as_number());
    if (nid == 0 || g.find(nid)) return fail("node id " + std::to_string(nid) + " is not unique");
    const NodeDef* d = find_def(type->as_string());
    if (!d) {
      if (warnings) *warnings += "unknown node type \"" + type->as_string() + "\" dropped\n";
      continue;
    }
    g.next_id = nid;
    g.add(d->type);
    Node& n = g.nodes.back();
    if (const json::Value* x = nv.find("x"); x && x->is_number()) n.x = float(x->as_number());
    if (const json::Value* y = nv.find("y"); y && y->is_number()) n.y = float(y->as_number());
    if (const json::Value* ins = nv.find("inputs"); ins && ins->is_object())
      for (const auto& [name, iv] : ins->as_object()) {
        const int i = g.input_index(n, name);
        if (i < 0) { if (warnings) *warnings += n.type + ": unknown input \"" + name + "\" dropped\n"; continue; }
        Input& in = n.inputs[size_t(i)];
        if (const json::Value* ln = iv.find("node"); ln && ln->is_number()) {
          in.node = uint32_t(ln->as_number());
          if (const json::Value* lp = iv.find("pin"); lp && lp->is_number()) in.pin = uint32_t(lp->as_number());
        }
        vec4(iv.find("value"), &in.value);
      }
    if (const json::Value* props = nv.find("props"); props && props->is_object())
      for (const auto& [name, pv] : props->as_object()) {
        const int i = g.prop_index(n, name);
        if (i < 0) { if (warnings) *warnings += n.type + ": unknown property \"" + name + "\" dropped\n"; continue; }
        Prop& p = n.props[size_t(i)];
        if (pv.is_string()) p.s = pv.as_string();
        else if (pv.is_bool()) p.b = pv.as_bool();
        else vec4(&pv, &p.v);
      }
  }
  // links to nodes that are gone, or to outputs they do not have, or that make cycles, are dropped
  uint32_t max_id = 0;
  for (const Node& n : g.nodes) max_id = std::max(max_id, n.id);
  g.next_id = max_id + 1;
  for (Node& n : g.nodes)
    for (Input& in : n.inputs) {
      if (!in.linked()) continue;
      const Node* src = g.find(in.node);
      const NodeDef* sd = src ? find_def(src->type) : nullptr;
      if (!sd || in.pin >= sd->outputs.size()) {
        if (warnings) *warnings += n.type + ": link to a missing node or pin dropped\n";
        in.node = 0;
      }
    }
  for (Node& n : g.nodes)
    for (Input& in : n.inputs)
      if (in.linked()) {
        const uint32_t from = in.node;
        in.node = 0;
        if (!g.would_cycle(from, n.id)) in.node = from;
        else if (warnings) *warnings += n.type + ": link that made a cycle dropped\n";
      }
  *out = std::move(g);
  return true;
}

bool load(const std::string& path, Graph* g, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (err) *err = "cannot open " + path; return false; }
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    return from_json(json::Value::parse(ss.str()), g, err);
  } catch (const std::exception& e) {
    if (err) *err = path + ": " + e.what();
    return false;
  }
}

bool save(const std::string& path, const Graph& g, std::string* err) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!f) { if (err) *err = "cannot write " + path; return false; }
    f << to_json(g).dump() << "\n";
    if (!f) { if (err) *err = "cannot write " + path; return false; }
  }
  std::remove(path.c_str());
  if (std::rename(tmp.c_str(), path.c_str()) != 0) { if (err) *err = "cannot replace " + path; return false; }
  return true;
}

// ---- compiler -------------------------------------------------------------------------------------------------------------

namespace {

struct Expr {
  std::string code;
  Type type = Type::Float;
  bool ok = true;
};

class Compiler {
 public:
  explicit Compiler(const Graph& g) : g_(g) {}

  Compiled run() {
    Compiled c;
    const uint32_t out_id = g_.output_node();
    if (!out_id) { c.errors.push_back({0, "the graph has no Output node"}); return c; }
    for (const Node& n : g_.nodes)
      if (n.type == "Output" && n.id != out_id) c.warnings.push_back({n.id, "only the first Output node is used"});
    const Node& out = *g_.find(out_id);
    const NodeDef& od = *find_def("Output");
    static const char* fields[] = {"base_color", "opacity", "metallic", "roughness", "normal", "ao", "emissive"};
    std::string writes;
    for (size_t i = 0; i < od.inputs.size(); ++i) {
      if (!out.inputs[i].linked()) continue;
      const Expr e = input(out, i, od.inputs[i].type);
      if (!e.ok) continue;
      writes += std::string("  o.") + fields[i] + " = " + e.code + ";\n";
      if (i == 1) usage_.opacity = true;
      if (i == 4) usage_.normal = true;
    }
    c.errors = std::move(errors_);
    for (Diagnostic& w : warnings_) c.warnings.push_back(std::move(w));
    if (!c.errors.empty()) return c;
    std::string f = "// generated by the Ignis material graph compiler (render/material_graph.h)\n";
    if (usage_.normal) f += "#define IG_MAT_NORMAL 1\n";
    if (usage_.opacity) f += "#define IG_MAT_OPACITY 1\n";
    f += "void ig_material(IgMatIn i, inout IgMatOut o) {\n" + body_ + writes + "}\n";
    c.function = std::move(f);
    c.params = std::move(params_);
    c.param_vec4s = uint32_t(c.params.size());
    c.usage = usage_;
    c.hash = fnv(c.function);
    c.ok = true;
    return c;
  }

 private:
  const Graph& g_;
  std::string body_;
  std::vector<Diagnostic> errors_, warnings_;
  std::vector<Param> params_;
  Usage usage_;
  std::map<uint32_t, std::vector<Expr>> done_;   // node id -> its output expressions (variable names)
  std::vector<uint32_t> visiting_;

  Expr error(uint32_t node, const std::string& msg) {
    errors_.push_back({node, msg});
    Expr e;
    e.ok = false;
    return e;
  }

  // Converts `e` to `want` (Any: unchanged). A scalar widens to any size; a wider vector is truncated; anything else is an error.
  Expr convert(const Expr& e, Type want, uint32_t node, const std::string& pin) {
    if (!e.ok || want == Type::Any || e.type == want) return e;
    Expr r;
    r.type = want;
    if (e.type == Type::Float) { r.code = "((" + std::string(type_name(want)) + ")(" + e.code + "))"; return r; }
    if (int(e.type) > int(want)) { r.code = "(" + e.code + ")." + std::string("xyzw").substr(0, size_t(want)); return r; }
    return error(node, std::string("input ") + pin + " needs a " + type_name(want) + ", got a " + type_name(e.type));
  }

  // The parameter `name` (made on first use, `created` then true); nullptr after an error.
  Param* param(uint32_t node, const std::string& name, ParamKind kind, bool* created) {
    *created = false;
    if (name.empty()) { error(node, "a parameter needs a name"); return nullptr; }
    for (Param& p : params_)
      if (p.name == name) {
        if (p.kind != kind) { error(node, "parameter \"" + name + "\" is used with two different kinds"); return nullptr; }
        return &p;
      }
    Param p;
    p.name = name;
    p.kind = kind;
    p.slot = uint32_t(params_.size());
    params_.push_back(std::move(p));
    *created = true;
    return &params_.back();
  }

  Expr input(const Node& n, size_t i, Type want) {
    const NodeDef& d = *find_def(n.type);
    const Input& in = n.inputs[i];
    Expr e;
    if (in.linked()) {
      const Node* src = g_.find(in.node);
      if (!src) return error(n.id, std::string("input ") + d.inputs[i].name + " is linked to a missing node");
      const std::vector<Expr>& outs = node(*src);
      if (in.pin >= outs.size()) return error(n.id, std::string("input ") + d.inputs[i].name + " is linked to a missing output");
      e = outs[in.pin];
      if (!e.ok) return e;
    } else {
      // unconnected: the stored value, as the pin's own type (generic pins: a scalar)
      const Type t = d.inputs[i].type == Type::Any ? Type::Float : d.inputs[i].type;
      e.code = vec(t, in.value);
      e.type = t;
    }
    return convert(e, want, n.id, d.inputs[i].name);
  }
  bool linked(const Node& n, size_t i) const { return n.inputs[i].linked(); }

  // The result type of a generic node: the widest input, where scalars combine with anything and two different vector sizes do not.
  bool unify(const Node& n, const std::vector<Expr>& es, Type* t) {
    Type r = Type::Float;
    for (const Expr& e : es) {
      if (!e.ok) return false;
      if (e.type == Type::Float) continue;
      if (r != Type::Float && r != e.type) {
        error(n.id, std::string("cannot combine a ") + type_name(r) + " with a " + type_name(e.type) + " (use Mask or Append)");
        return false;
      }
      r = e.type;
    }
    *t = r;
    return true;
  }

  std::string var(const Node& n, size_t k) { return "n" + std::to_string(n.id) + "_" + std::to_string(k); }
  // emits `type name = code;` and returns the variable as an expression
  Expr let(const Node& n, size_t k, Type t, const std::string& code) {
    const std::string v = var(n, k);
    body_ += std::string("  ") + type_name(t) + " " + v + " = " + code + ";\n";
    Expr e;
    e.code = v;
    e.type = t;
    return e;
  }

  const std::vector<Expr>& node(const Node& n) {
    if (auto it = done_.find(n.id); it != done_.end()) return it->second;
    static const std::vector<Expr> bad{Expr{"", Type::Float, false}, Expr{"", Type::Float, false}, Expr{"", Type::Float, false},
                                       Expr{"", Type::Float, false}, Expr{"", Type::Float, false}, Expr{"", Type::Float, false}};
    if (std::find(visiting_.begin(), visiting_.end(), n.id) != visiting_.end()) { error(n.id, "the graph has a cycle through this node"); return bad; }
    visiting_.push_back(n.id);
    std::vector<Expr> outs = emit(n);
    visiting_.pop_back();
    if (outs.empty()) outs = bad;
    return done_[n.id] = std::move(outs);
  }

  std::string prop_s(const Node& n, const char* name) { const int i = g_.prop_index(n, name); return i < 0 ? std::string() : n.props[size_t(i)].s; }
  V prop_v(const Node& n, const char* name) { const int i = g_.prop_index(n, name); return i < 0 ? V{} : n.props[size_t(i)].v; }
  bool prop_b(const Node& n, const char* name) { const int i = g_.prop_index(n, name); return i >= 0 && n.props[size_t(i)].b; }

  std::vector<Expr> emit(const Node& n) {
    const std::string& t = n.type;
    auto in = [&](size_t i, Type want = Type::Any) { return input(n, i, want); };
    auto uv_in = [&](size_t i) { return linked(n, i) ? in(i, F2) : Expr{"i.uv", F2, true}; };
    auto one = [&](Type ty, const std::string& code) { return std::vector<Expr>{let(n, 0, ty, code)}; };
    auto generic = [&](std::initializer_list<size_t> pins, const std::function<std::string(const std::vector<Expr>&)>& f) -> std::vector<Expr> {
      std::vector<Expr> es;
      for (size_t p : pins) es.push_back(in(p));
      Type r;
      if (!unify(n, es, &r)) return {};
      for (Expr& e : es) e = convert(e, r, n.id, "");
      return one(r, f(es));
    };
    // -- inputs
    if (t == "TexCoord") { const V tl = prop_v(n, "Tiling"); return one(F2, "i.uv * " + vec(F2, tl)); }
    if (t == "WorldPosition") return one(F3, "i.world");
    if (t == "WorldNormal") return one(F3, "i.normal");
    if (t == "ViewDirection") return one(F3, "i.view");
    if (t == "Time") { usage_.time = true; return one(F, "i.time * " + num(prop_v(n, "Speed")[0])); }
    // -- constants
    if (t == "Constant") return one(F, vec(F, prop_v(n, "Value")));
    if (t == "Constant2") return one(F2, vec(F2, prop_v(n, "Value")));
    if (t == "Constant3") return one(F3, vec(F3, prop_v(n, "Value")));
    if (t == "Color") {
      Expr c = let(n, 2, F4, vec(F4, prop_v(n, "Value")));
      return {Expr{c.code + ".rgb", F3, true}, Expr{c.code + ".a", F, true}, c};
    }
    // -- parameters
    if (t == "ScalarParameter" || t == "VectorParameter") {
      const bool sc = t == "ScalarParameter";
      bool created;
      Param* p = param(n.id, prop_s(n, "Name"), sc ? ParamKind::Scalar : ParamKind::Vector, &created);
      if (!p) return {};
      if (created) p->value = prop_v(n, "Value");
      const std::string load = "IG_PARAM(i, " + std::to_string(p->slot) + ")";
      if (sc) return one(F, load + ".x");
      Expr c = let(n, 2, F4, load);
      return {Expr{c.code + ".rgb", F3, true}, Expr{c.code + ".a", F, true}, c};
    }
    if (t == "TextureSample") {
      bool created;
      Param* p = param(n.id, prop_s(n, "Name"), ParamKind::Texture, &created);
      if (!p) return {};
      usage_.textures = true;
      const bool nm = prop_b(n, "NormalMap");
      if (created) {
        p->texture = prop_s(n, "Texture");
        p->normal_map = nm;
        p->srgb = !nm && prop_b(n, "Color");
      }
      const Expr uv = uv_in(0);
      if (!uv.ok) return {};
      std::string s = "tex_wrap(IG_TEX(i, " + std::to_string(p->slot) + "), " + uv.code + ", i.wrap)";
      if (nm) s = "float4(ig_unpack_normal(" + s + "), 1.0)";
      Expr c = let(n, 5, F4, s);
      return {Expr{c.code + ".rgb", F3, true}, Expr{c.code + ".r", F, true}, Expr{c.code + ".g", F, true},
              Expr{c.code + ".b", F, true},   Expr{c.code + ".a", F, true}, c};
    }
    // -- math
    if (t == "Add") return generic({0, 1}, [](auto& e) { return e[0].code + " + " + e[1].code; });
    if (t == "Subtract") return generic({0, 1}, [](auto& e) { return e[0].code + " - " + e[1].code; });
    if (t == "Multiply") return generic({0, 1}, [](auto& e) { return e[0].code + " * " + e[1].code; });
    if (t == "Divide") return generic({0, 1}, [](auto& e) { return e[0].code + " / " + e[1].code; });
    if (t == "Min") return generic({0, 1}, [](auto& e) { return "min(" + e[0].code + ", " + e[1].code + ")"; });
    if (t == "Max") return generic({0, 1}, [](auto& e) { return "max(" + e[0].code + ", " + e[1].code + ")"; });
    if (t == "Power") return generic({0, 1}, [](auto& e) { return "pow(max(" + e[0].code + ", 0.0), " + e[1].code + ")"; });
    if (t == "Lerp") return generic({0, 1, 2}, [](auto& e) { return "lerp(" + e[0].code + ", " + e[1].code + ", " + e[2].code + ")"; });
    if (t == "Clamp") return generic({0, 1, 2}, [](auto& e) { return "clamp(" + e[0].code + ", " + e[1].code + ", " + e[2].code + ")"; });
    if (t == "Step") return generic({0, 1}, [](auto& e) { return "step(" + e[0].code + ", " + e[1].code + ")"; });
    if (t == "SmoothStep") return generic({0, 1, 2}, [](auto& e) { return "smoothstep(" + e[0].code + ", " + e[1].code + ", " + e[2].code + ")"; });
    if (t == "Remap") {
      const Expr x = in(0);
      const Expr a = in(1, F), b = in(2, F), c = in(3, F), d = in(4, F);
      if (!x.ok || !a.ok || !b.ok || !c.ok || !d.ok) return {};
      return one(x.type, "lerp(" + c.code + ", " + d.code + ", (" + x.code + " - " + a.code + ") / max(" + b.code + " - " + a.code + ", 1e-6))");
    }
    static const std::map<std::string, std::string> unary = {{"OneMinus", "1.0 - %"}, {"Saturate", "saturate(%)"}, {"Abs", "abs(%)"},
                                                              {"Negate", "-(%)"},      {"Sin", "sin(%)"},           {"Cos", "cos(%)"},
                                                              {"Frac", "frac(%)"},     {"Floor", "floor(%)"},       {"Sqrt", "sqrt(max(%, 0.0))"},
                                                              {"Normalize", "normalize(%)"}};
    if (auto it = unary.find(t); it != unary.end()) {
      const Expr x = in(0);
      if (!x.ok) return {};
      std::string s = it->second;
      s.replace(s.find('%'), 1, x.code);
      if (t == "Normalize" && x.type == Type::Float) s = "sign(" + x.code + ")";
      return one(x.type, s);
    }
    if (t == "Length") { const Expr x = in(0); if (!x.ok) return {}; return one(F, "length(" + x.code + ")"); }
    if (t == "Distance") return dist_dot(n, "distance");
    if (t == "Dot") return dist_dot(n, "dot");
    if (t == "Cross") { const Expr a = in(0, F3), b = in(1, F3); if (!a.ok || !b.ok) return {}; return one(F3, "cross(" + a.code + ", " + b.code + ")"); }
    if (t == "Append") {
      const Expr a = in(0), b = in(1);
      if (!a.ok || !b.ok) return {};
      const int k = int(a.type) + int(b.type);
      if (k > 4) { error(n.id, "Append makes more than 4 components"); return {}; }
      return one(Type(k), std::string(type_name(Type(k))) + "(" + a.code + ", " + b.code + ")");
    }
    if (t == "Mask") {
      const Expr x = in(0);
      if (!x.ok) return {};
      std::string ch = prop_s(n, "Channels"), sw;
      for (char c : ch) {
        const std::string xyzw = "xyzw", rgba = "rgba";
        size_t k = xyzw.find(c);
        if (k == std::string::npos) k = rgba.find(c);
        if (k == std::string::npos || int(k) >= int(x.type)) { error(n.id, "Mask: channel '" + std::string(1, c) + "' is not in a " + type_name(x.type)); return {}; }
        sw += xyzw[k];
      }
      if (sw.empty() || sw.size() > 4) { error(n.id, "Mask needs 1 to 4 channels"); return {}; }
      if (x.type == Type::Float) return one(Type(sw.size()), "((" + std::string(type_name(Type(sw.size()))) + ")(" + x.code + "))");
      return one(Type(sw.size()), "(" + x.code + ")." + sw);
    }
    if (t == "Split") {
      const Expr x = in(0);
      if (!x.ok) return {};
      Expr v = let(n, 4, F4, x.type == Type::Float ? "float4(" + x.code + ", 0.0, 0.0, 0.0)"
                             : x.type == Type::Float2 ? "float4(" + x.code + ", 0.0, 0.0)"
                             : x.type == Type::Float3 ? "float4(" + x.code + ", 0.0)" : x.code);
      return {Expr{v.code + ".x", F, true}, Expr{v.code + ".y", F, true}, Expr{v.code + ".z", F, true}, Expr{v.code + ".w", F, true}};
    }
    if (t == "Combine") {
      const Expr x = in(0, F), y = in(1, F), z = in(2, F), w = in(3, F);
      if (!x.ok || !y.ok || !z.ok || !w.ok) return {};
      Expr v = let(n, 0, F4, "float4(" + x.code + ", " + y.code + ", " + z.code + ", " + w.code + ")");
      return {v, Expr{v.code + ".xyz", F3, true}, Expr{v.code + ".xy", F2, true}};
    }
    // -- utility
    if (t == "Panner") {
      usage_.time = true;
      const Expr uv = uv_in(0), sp = in(1, F2);
      if (!uv.ok || !sp.ok) return {};
      return one(F2, uv.code + " + " + sp.code + " * i.time");
    }
    if (t == "TilingOffset") {
      const Expr uv = uv_in(0), tl = in(1, F2), of = in(2, F2);
      if (!uv.ok || !tl.ok || !of.ok) return {};
      return one(F2, uv.code + " * " + tl.code + " + " + of.code);
    }
    if (t == "Fresnel") {
      const Expr e = in(0, F);
      const Expr nn = linked(n, 1) ? in(1, F3) : Expr{"i.normal", F3, true};
      if (!e.ok || !nn.ok) return {};
      return one(F, "ig_fresnel(" + nn.code + ", i.view, " + e.code + ")");
    }
    if (t == "Noise") {
      const Expr p = linked(n, 0) ? in(0, F3) : Expr{"i.world", F3, true};
      const Expr s = in(1, F);
      if (!p.ok || !s.ok) return {};
      const int oct = std::clamp(int(prop_v(n, "Octaves")[0] + 0.5f), 1, 8);
      return one(F, "ig_fbm(" + p.code + " * " + s.code + ", " + std::to_string(oct) + ")");
    }
    if (t == "Desaturate") {
      const Expr c = in(0, F3), a = in(1, F);
      if (!c.ok || !a.ok) return {};
      return one(F3, "lerp(" + c.code + ", ((float3)(dot(" + c.code + ", float3(0.2126, 0.7152, 0.0722)))), " + a.code + ")");
    }
    if (t == "NormalStrength") {
      const Expr nn = in(0, F3), s = in(1, F);
      if (!nn.ok || !s.ok) return {};
      Expr v = let(n, 1, F3, nn.code);
      return one(F3, "normalize(float3(" + v.code + ".xy * " + s.code + ", " + v.code + ".z))");
    }
    if (t == "BlendNormals") {
      const Expr a = in(0, F3), b = in(1, F3);
      if (!a.ok || !b.ok) return {};
      return one(F3, "ig_blend_normals(" + a.code + ", " + b.code + ")");
    }
    error(n.id, "node type " + t + " cannot be used here");
    return {};
  }

  std::vector<Expr> dist_dot(const Node& n, const char* fn) {
    std::vector<Expr> es{input(n, 0, Type::Any), input(n, 1, Type::Any)};
    Type r;
    if (!unify(n, es, &r)) return {};
    for (Expr& e : es) e = convert(e, r, n.id, "");
    if (!es[0].ok || !es[1].ok) return {};
    const std::string code = r == Type::Float ? (std::string(fn) == "dot" ? es[0].code + " * " + es[1].code : "abs(" + es[0].code + " - " + es[1].code + ")")
                                              : std::string(fn) + "(" + es[0].code + ", " + es[1].code + ")";
    return {let(n, 0, Type::Float, code)};
  }
};

}  // namespace

Compiled compile(const Graph& g) { return Compiler(g).run(); }

std::string pass_shader_source(const Compiled& c, const std::string& file) {
  return "// material graph " + std::to_string(c.hash) + "\n#define IG_MATERIAL_GRAPH 1\n#include \"material_graph.hlsli\"\n" + c.function +
         "#include \"" + file + "\"\n";
}
std::string mesh_shader_source(const Compiled& c) { return pass_shader_source(c, "mesh.frag.hlsl"); }

}  // namespace ignis::matgraph
