#pragma once
// Material node graphs (docs/MATERIALS.md): a graph of nodes (texture samples, parameters, math, inputs such as UV or time) wired into
// one Output node whose pins replace a material's base colour, opacity, metallic, roughness, normal, ambient occlusion and emissive.
// A graph compiles to an HLSL function, ig_material(), that a variant of the mesh pixel shader calls (shaders/material_graph.hlsli);
// its parameters (scalars, vectors, textures) live in a per-material block so instances can change them without recompiling.
//
// Files are JSON (.igmat): {"version":1, "nodes":[{"id":1,"type":"Multiply","x":..,"y":..,"inputs":{"A":{"node":2,"pin":0},"B":{"value":[..]}},
// "props":{...}}, ...]}. Pins are named; links point from an input to another node's output (by index).
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "scene/json.h"

namespace ignis::matgraph {

// Value types of pins. Float..Float4 are 1..4 components; Any (inputs of generic nodes) takes whatever is connected.
enum class Type : uint8_t { Any = 0, Float = 1, Float2 = 2, Float3 = 3, Float4 = 4 };
const char* type_name(Type t);

struct PinDef {
  const char* name;
  Type type;
  std::array<float, 4> def{0, 0, 0, 0};   // value of an unconnected input
};

// Properties a node keeps besides its inputs (parameter names, constant values, the channel mask, ...).
enum class PropKind : uint8_t { Float4, String, Bool };
struct PropDef {
  const char* name;
  PropKind kind;
  std::array<float, 4> def{0, 0, 0, 0};
  const char* sdef = "";
};

struct NodeDef {
  const char* type;      // "Multiply"
  const char* category;  // "Math"
  const char* help;
  std::vector<PinDef> inputs, outputs;
  std::vector<PropDef> props;
};
// Every node type, in menu order. The Output node is "Output".
const std::vector<NodeDef>& node_library();
const NodeDef* find_def(const std::string& type);

struct Input {
  uint32_t node = 0;    // the node it is connected to (0: not connected)
  uint32_t pin = 0;     // that node's output index
  std::array<float, 4> value{0, 0, 0, 0};   // used when not connected
  bool linked() const { return node != 0; }
};

struct Prop {
  std::array<float, 4> v{0, 0, 0, 0};
  std::string s;
  bool b = false;
};

struct Node {
  uint32_t id = 0;       // unique in the graph, > 0
  std::string type;
  float x = 0, y = 0;    // editor position
  std::vector<Input> inputs;   // one per NodeDef input
  std::vector<Prop> props;     // one per NodeDef prop
};

struct Graph {
  std::vector<Node> nodes;
  uint32_t next_id = 1;

  // Adds a node with the default inputs and properties of its type; returns its id (0 for an unknown type).
  uint32_t add(const std::string& type, float x = 0, float y = 0);
  Node* find(uint32_t id);
  const Node* find(uint32_t id) const;
  // Connects `to`'s input `in_pin` to `from`'s output `out_pin`. False if a node or pin does not exist or the link would make a cycle.
  bool connect(uint32_t from, uint32_t out_pin, uint32_t to, uint32_t in_pin);
  void disconnect(uint32_t to, uint32_t in_pin);
  void remove(uint32_t id);   // also drops the links to it
  // Pin / property lookup by name (-1 if there is none).
  int input_index(const Node& n, const std::string& pin) const;
  int prop_index(const Node& n, const std::string& prop) const;
  Prop* prop(uint32_t id, const std::string& name);
  bool set_input_value(uint32_t id, const std::string& pin, std::array<float, 4> v);
  uint32_t output_node() const;   // the first Output node, 0 if none
  bool would_cycle(uint32_t from, uint32_t to) const;   // is `to` reachable from `from` going upstream?
};

// A graph with one Output node: what a new material starts from.
Graph default_graph();

json::Value to_json(const Graph& g);
// Unknown node types and pins are dropped with a note in `warnings`; false (and `err`) on malformed files.
bool from_json(const json::Value& v, Graph* g, std::string* err, std::string* warnings = nullptr);
bool load(const std::string& path, Graph* g, std::string* err);
bool save(const std::string& path, const Graph& g, std::string* err);

// ---- compilation ----------------------------------------------------------------------------------------------------------

enum class ParamKind : uint8_t { Scalar, Vector, Texture };
struct Param {
  std::string name;
  ParamKind kind = ParamKind::Scalar;
  std::array<float, 4> value{0, 0, 0, 0};   // default (scalar: x)
  std::string texture;                       // Texture: the default texture (a path, may be empty: white)
  bool normal_map = false;                   // Texture: holds a tangent-space normal map
  bool srgb = true;                          // Texture: colour data (false for masks / normals)
  uint32_t slot = 0;                         // float4 index inside the material's parameter block
};

struct Diagnostic {
  uint32_t node = 0;   // 0: the graph as a whole
  std::string message;
};

// Which mesh-shader inputs the generated code reads (so later stages can skip work it does not need).
struct Usage {
  bool normal = false;      // writes the Normal pin
  bool time = false;
  bool opacity = false;     // writes the Opacity pin
  bool textures = false;
};

struct Compiled {
  bool ok = false;
  std::string function;              // "void ig_material(IgMatIn i, inout IgMatOut o) {...}" plus the #defines it needs
  std::vector<Param> params;         // in slot order
  uint32_t param_vec4s = 0;          // size of the parameter block (float4s)
  std::vector<Diagnostic> errors, warnings;
  Usage usage;
  uint64_t hash = 0;                 // of `function` (names a compiled shader)
};
Compiled compile(const Graph& g);

// The complete pixel shader source for a compiled graph: the mesh pixel shader (shaders/mesh.frag.hlsl) with ig_material() plugged in.
// Compile it as a pixel shader with the engine's shader folder on the include path.
std::string mesh_shader_source(const Compiled& c);
// The same for another pass's pixel shader file ("shadow.frag.hlsl", "prepass.frag.hlsl": depth passes, which use only Opacity).
std::string pass_shader_source(const Compiled& c, const std::string& file);

// The parameter block with every parameter at its default; texture slots are filled by `texture_slot(param)` (the renderer's bindless index).
template <class SlotFn>
std::vector<float> default_param_block(const Compiled& c, SlotFn texture_slot) {
  std::vector<float> b(size_t(c.param_vec4s) * 4, 0.f);
  for (const Param& p : c.params) {
    float* d = b.data() + size_t(p.slot) * 4;
    if (p.kind == ParamKind::Texture) {
      const uint32_t s = texture_slot(p);
      std::memcpy(d, &s, 4);
    } else {
      for (int k = 0; k < 4; ++k) d[k] = p.value[size_t(k)];
    }
  }
  return b;
}

}  // namespace ignis::matgraph
