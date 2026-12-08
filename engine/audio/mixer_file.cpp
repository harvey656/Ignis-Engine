#include "audio/mixer_file.h"

#include <fstream>
#include <sstream>

namespace ignis::audio {
namespace {

// Builds the document's nodes and edges into `g` (which must be empty of nodes) and compiles it.
bool build(Graph& g, uint32_t default_channels, const json::Value& doc, std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = "mixer: " + m; return false; };
  if (!doc.is_object()) return fail("the document must be an object");
  if (const auto* f = doc.find("format"); f && (!f->is_string() || f->as_string() != "ignis-mixer")) return fail("format must be \"ignis-mixer\"");
  const auto* nodes = doc.find("nodes");
  if (!nodes || !nodes->is_array() || nodes->as_array().empty()) return fail("'nodes' must be a non-empty array");
  for (const auto& n : nodes->as_array()) {
    const auto* name = n.is_object() ? n.find("name") : nullptr;
    const auto* type = n.is_object() ? n.find("type") : nullptr;
    if (!name || !name->is_string() || name->as_string().empty() || !type || !type->is_string()) return fail("every node needs a string 'name' and 'type'");
    uint32_t ch = default_channels;
    if (const auto* c = n.find("channels")) {
      if (!c->is_number() || c->as_number() < 1 || c->as_number() > double(kMaxChannels)) return fail("node '" + name->as_string() + "': bad 'channels'");
      ch = uint32_t(c->as_number());
    }
    std::string e;
    const int id = g.add_node(name->as_string(), type->as_string(), ch, &e);
    if (id < 0) return fail("node '" + name->as_string() + "': " + e);
    if (const auto* ps = n.find("params")) {
      if (!ps->is_object()) return fail("node '" + name->as_string() + "': 'params' must be an object");
      for (const auto& [k, v] : ps->as_object()) {
        if (!v.is_number()) return fail("node '" + name->as_string() + "': parameter '" + k + "' must be a number");
        if (!g.node(id)->set_param(k, float(v.as_number()))) return fail("node '" + name->as_string() + "' (" + type->as_string() + ") has no parameter '" + k + "'");
      }
    }
  }
  if (const auto* edges = doc.find("edges")) {
    if (!edges->is_array()) return fail("'edges' must be an array");
    for (const auto& e : edges->as_array()) {
      const auto* from = e.is_object() ? e.find("from") : nullptr;
      const auto* to = e.is_object() ? e.find("to") : nullptr;
      if (!from || !from->is_string() || !to || !to->is_string()) return fail("every edge needs string 'from' and 'to'");
      const int a = g.find(from->as_string()), b = g.find(to->as_string());
      if (a < 0) return fail("edge from unknown node '" + from->as_string() + "'");
      if (b < 0) return fail("edge to unknown node '" + to->as_string() + "'");
      float gain = 1.f;
      if (const auto* x = e.find("gain")) { if (!x->is_number()) return fail("edge gain must be a number"); gain = float(x->as_number()); }
      bool side = false;
      if (const auto* x = e.find("sidechain")) { if (!x->is_bool()) return fail("edge 'sidechain' must be true or false"); side = x->as_bool(); }
      if (!g.connect(a, b, gain, side)) return fail("cannot connect '" + from->as_string() + "' -> '" + to->as_string() + "' (duplicate edge" + (side ? ", or the target has no side-chain port)" : ")"));
    }
  }
  std::string e;
  if (!g.compile(&e)) return fail(e);
  return true;
}

}  // namespace

bool apply_mixer(Engine& engine, const json::Value& doc, std::string* err) {
  Graph scratch(engine.sample_rate());
  if (!build(scratch, engine.channels(), doc, err)) return false;  // validated: now the real one cannot fail for structural reasons
  Graph& g = engine.graph();
  for (int id : g.ids()) g.remove_node(id);
  if (!build(g, engine.channels(), doc, err)) return false;
  return true;
}

bool load_mixer_file(Engine& engine, const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (err) *err = path + ": cannot open mixer file"; return false; }
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    return apply_mixer(engine, json::Value::parse(ss.str()), err);
  } catch (const std::exception& ex) {
    if (err) *err = path + ": " + ex.what();
    return false;
  }
}

json::Value mixer_to_json(const Graph& g) {
  json::Value doc = json::Value::object();
  doc.set("format", "ignis-mixer");
  doc.set("version", 1);
  json::Value nodes = json::Value::array();
  for (int id : g.ids()) {
    const Node* n = g.node(id);
    json::Value o = json::Value::object();
    o.set("name", g.name_of(id));
    o.set("type", n->type());
    json::Value ps = json::Value::object();
    for (const auto& d : n->param_defs()) {
      const float v = n->param(d.name);
      if (v != d.def) ps.set(d.name, double(v));  // only what differs from the default
    }
    if (!ps.as_object().empty()) o.set("params", ps);
    nodes.push(o);
  }
  doc.set("nodes", nodes);
  json::Value edges = json::Value::array();
  for (const auto& e : g.edges()) {
    json::Value o = json::Value::object();
    o.set("from", g.name_of(e.from));
    o.set("to", g.name_of(e.to));
    if (e.gain != 1.f) o.set("gain", double(e.gain));
    if (e.side) o.set("sidechain", true);
    edges.push(o);
  }
  doc.set("edges", edges);
  return doc;
}

bool save_mixer_file(const Graph& g, const std::string& path, std::string* err) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) { if (err) *err = path + ": cannot write"; return false; }
  f << mixer_to_json(g).dump(2) << "\n";
  return bool(f);
}

}  // namespace ignis::audio
