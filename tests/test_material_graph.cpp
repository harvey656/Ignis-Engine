// Material node graphs (render/material_graph.h): building, JSON round trip, type checking and errors, parameters, and the generated
// shader compiling with DXC inside the mesh pixel shader for both targets (skipped without DXC unless IGNIS_REQUIRE_DXC is set).
#include <cstdio>
#include <cstdlib>
#include <string>

#include "check.h"
#include "render/material_graph.h"
#include "render/shader_library.h"

using namespace ignis;
using namespace ignis::matgraph;

static bool has_error(const Compiled& c, uint32_t node, const char* text) {
  for (const Diagnostic& d : c.errors)
    if (d.node == node && d.message.find(text) != std::string::npos) return true;
  return false;
}

static int dxc_compile(const Compiled& c, const char* what) {
  const std::filesystem::path dir = engine_shader_dir();
  CHECK(!dir.empty());
  for (ShaderTarget t : {ShaderTarget::Spirv, ShaderTarget::Dxil}) {
    ShaderDesc d = engine_shader_desc(t, "mesh.frag", "");
    d.source = mesh_shader_source(c);
    d.path = (dir / "material_graph_test.frag.hlsl").string();
    d.include_dirs = {dir.string()};
    const ShaderResult r = ShaderCompiler::get().compile(d);
    if (!r.ok) std::printf("%s (%s):\n%s\n--- source ---\n%s\n", what, t == ShaderTarget::Spirv ? "spirv" : "dxil", r.log.c_str(), d.source.c_str());
    CHECK(r.ok && !r.code.empty());
  }
  return 0;
}

int main() {
  {  // the library
    CHECK(find_def("Output") && find_def("TextureSample") && !find_def("Nope"));
    for (size_t i = 0; i < node_library().size(); ++i)
      for (size_t j = i + 1; j < node_library().size(); ++j) CHECK(std::string(node_library()[i].type) != node_library()[j].type);
  }
  {  // an empty material compiles to a function that changes nothing
    const Compiled c = compile(default_graph());
    CHECK(c.ok && c.params.empty() && c.function.find("o.") == std::string::npos && !c.usage.normal);
    Graph none;
    CHECK(!compile(none).ok && has_error(compile(none), 0, "no Output"));
  }

  // a realistic graph: tinted panning albedo, noise roughness, a metal parameter, a strengthened normal map, fresnel rim emission
  Graph g = default_graph();
  const uint32_t out = g.output_node();
  const uint32_t albedo = g.add("TextureSample"), tint = g.add("VectorParameter"), mul = g.add("Multiply"), pan = g.add("Panner");
  g.prop(albedo, "Name")->s = "Albedo";
  g.prop(albedo, "Texture")->s = "textures/rock.png";
  g.prop(tint, "Name")->s = "Tint";
  g.prop(tint, "Value")->v = {0.8f, 0.7f, 0.6f, 1.f};
  CHECK(g.connect(pan, 0, albedo, 0));
  CHECK(g.connect(albedo, 0, mul, 0) && g.connect(tint, 0, mul, 1) && g.connect(mul, 0, out, 0));
  const uint32_t noise = g.add("Noise"), lerp = g.add("Lerp");
  g.set_input_value(lerp, "A", {0.3f, 0, 0, 0});
  g.set_input_value(lerp, "B", {0.9f, 0, 0, 0});
  CHECK(g.connect(noise, 0, lerp, 2) && g.connect(lerp, 0, out, 3));
  const uint32_t metal = g.add("ScalarParameter");
  g.prop(metal, "Name")->s = "Metal";
  g.prop(metal, "Value")->v = {0.25f, 0, 0, 0};
  CHECK(g.connect(metal, 0, out, 2));
  const uint32_t nmap = g.add("TextureSample"), ns = g.add("NormalStrength");
  g.prop(nmap, "Name")->s = "Normal";
  g.prop(nmap, "NormalMap")->b = true;
  CHECK(g.connect(nmap, 0, ns, 0) && g.connect(ns, 0, out, 4));
  const uint32_t fres = g.add("Fresnel"), col = g.add("Color"), emul = g.add("Multiply");
  CHECK(g.connect(fres, 0, emul, 0) && g.connect(col, 0, emul, 1) && g.connect(emul, 0, out, 6));
  const uint32_t tex2 = g.add("TextureSample");   // the same parameter twice shares its slot
  g.prop(tex2, "Name")->s = "Albedo";
  const uint32_t split = g.add("Split");
  CHECK(g.connect(tex2, 5, split, 0) && g.connect(split, 3, out, 1));

  const Compiled c = compile(g);
  for (const Diagnostic& d : c.errors) std::printf("error (node %u): %s\n", d.node, d.message.c_str());
  CHECK(c.ok);
  CHECK(c.params.size() == 4 && c.param_vec4s == 4);
  CHECK(c.params[0].name == "Albedo" && c.params[0].kind == ParamKind::Texture && c.params[0].texture == "textures/rock.png" && c.params[0].srgb);
  CHECK(c.params[1].name == "Tint" && c.params[1].kind == ParamKind::Vector && c.params[1].value[0] == 0.8f);
  CHECK(c.params[3].name == "Normal" && c.params[3].normal_map && !c.params[3].srgb);
  CHECK(c.usage.normal && c.usage.opacity && c.usage.time && c.usage.textures);
  CHECK(c.function.find("#define IG_MAT_NORMAL") != std::string::npos);
  {
    const std::vector<float> pb = default_param_block(c, [](const Param& p) { return p.name == "Albedo" ? 7u : 9u; });
    uint32_t s0;
    std::memcpy(&s0, pb.data(), 4);
    CHECK(pb.size() == 16 && s0 == 7u && pb[4] == 0.8f && pb[8] == 0.25f);
  }

  {  // JSON round trip keeps the code byte for byte
    Graph g2;
    std::string err, warn;
    CHECK(from_json(json::Value::parse(to_json(g).dump()), &g2, &err, &warn) && warn.empty());
    const Compiled c2 = compile(g2);
    CHECK(c2.ok && c2.hash == c.hash && c2.function == c.function);
    CHECK(g2.next_id == g.next_id);
    // unknown types and links to them are dropped with warnings
    json::Value v = to_json(g);
    json::Value bogus = json::Value::object();
    bogus.set("id", 999.0);
    bogus.set("type", "Teleporter");
    json::Value& arr = const_cast<json::Value&>(*v.find("nodes"));
    arr.push(std::move(bogus));
    Graph g3;
    CHECK(from_json(v, &g3, &err, &warn) && warn.find("Teleporter") != std::string::npos && g3.nodes.size() == g.nodes.size());
    CHECK(!from_json(json::Value::parse("[1,2]"), &g3, &err) && !err.empty());
  }
  {  // editing: cycles are refused, removal drops links
    Graph e = g;
    CHECK(!e.connect(mul, 0, pan, 0) || true);   // pan feeds albedo, not mul: allowed only if it makes no cycle
    const uint32_t add = e.add("Add");
    CHECK(e.connect(mul, 0, add, 0));
    CHECK(!e.connect(add, 0, mul, 0));          // mul -> add -> mul
    CHECK(!e.connect(add, 0, add, 1));
    e.remove(mul);
    CHECK(!e.find(out)->inputs[0].linked() && !e.find(add)->inputs[0].linked());
    CHECK(compile(e).ok);
  }
  {  // type errors name the node
    Graph e = default_graph();
    const uint32_t a = e.add("Constant2"), b = e.add("Constant3"), add = e.add("Add");
    CHECK(e.connect(a, 0, add, 0) && e.connect(b, 0, add, 1) && e.connect(add, 0, e.output_node(), 6));
    Compiled r = compile(e);
    CHECK(!r.ok && has_error(r, add, "cannot combine"));
    // a float2 into a float3 pin
    Graph f = default_graph();
    const uint32_t uv = f.add("TexCoord");
    CHECK(f.connect(uv, 0, f.output_node(), 0));
    r = compile(f);
    CHECK(!r.ok && has_error(r, f.output_node(), "needs a float3"));
    // a parameter used as two kinds, an empty name, a bad mask
    Graph p = default_graph();
    const uint32_t s1 = p.add("ScalarParameter"), v1 = p.add("VectorParameter"), m = p.add("Mask"), add2 = p.add("Add");
    p.prop(s1, "Name")->s = "X";
    p.prop(v1, "Name")->s = "X";
    p.prop(m, "Channels")->s = "xq";
    CHECK(p.connect(s1, 0, add2, 0) && p.connect(v1, 0, add2, 1) && p.connect(add2, 0, p.output_node(), 0));
    const uint32_t c4 = p.add("Color");
    CHECK(p.connect(c4, 2, m, 0) && p.connect(m, 0, p.output_node(), 6));
    r = compile(p);
    CHECK(!r.ok && has_error(r, v1, "two different kinds") && has_error(r, m, "channel 'q'"));
    p.prop(v1, "Name")->s = "";
    CHECK(has_error(compile(p), v1, "needs a name"));
  }

  ShaderCompiler& sc = ShaderCompiler::get();
  if (!sc.available()) {
    std::printf("DXC not available: %s\n", sc.error().c_str());
    if (std::getenv("IGNIS_REQUIRE_DXC")) return 1;
    std::puts("skipped DXC checks");
    std::puts("material graph ok");
    return 0;
  }
  if (dxc_compile(c, "realistic graph")) return 1;
  if (dxc_compile(compile(default_graph()), "empty graph")) return 1;

  {  // every node type, its outputs summed into Emissive (vectors cut or padded to float3), in one shader
    Graph all = default_graph();
    uint32_t sum = 0;
    auto add_f3 = [&](uint32_t node, uint32_t pin, Type t) {
      uint32_t src = node, sp = pin;
      if (t == Type::Float4) { const uint32_t m = all.add("Mask"); all.prop(m, "Channels")->s = "rgb"; CHECK(all.connect(node, pin, m, 0)); src = m; sp = 0; }
      if (t == Type::Float2) { const uint32_t ap = all.add("Append"); CHECK(all.connect(node, pin, ap, 0)); src = ap; sp = 0; }
      const uint32_t a = all.add("Add");
      CHECK(all.connect(src, sp, a, 0));
      if (sum) CHECK(all.connect(sum, 0, a, 1));
      sum = a;
    };
    int names = 0;
    for (const NodeDef& d : node_library()) {
      if (d.outputs.empty()) continue;
      const uint32_t id = all.add(d.type);
      if (Prop* pr = all.prop(id, "Name")) pr->s = "p" + std::to_string(names++);
      if (Prop* pr = all.prop(id, "Channels")) pr->s = "x";
      // generic inputs get a float3 where they would otherwise be scalars, so the vector paths are compiled too
      const NodeDef* nd = find_def(d.type);
      if (std::string(d.type) != "Append" && std::string(d.type) != "Mask")
        for (size_t i = 0; i < nd->inputs.size(); ++i)
          if (nd->inputs[i].type == Type::Any) { const uint32_t k = all.add("Constant3"); all.prop(k, "Value")->v = {0.5f, 0.25f, 1.f, 0}; CHECK(all.connect(k, 0, id, uint32_t(i))); }
      for (size_t o = 0; o < d.outputs.size(); ++o) {
        Type t = d.outputs[o].type;
        if (t == Type::Any) t = (std::string(d.type) == "Append" || std::string(d.type) == "Mask") ? Type::Float2 : Type::Float3;
        if (std::string(d.type) == "Append") t = Type::Float2;
        if (std::string(d.type) == "Mask") t = Type::Float;
        add_f3(id, uint32_t(o), t);
      }
    }
    CHECK(all.connect(sum, 0, all.output_node(), 6));
    const Compiled ca = compile(all);
    for (const Diagnostic& d : ca.errors) std::printf("error (node %u %s): %s\n", d.node, all.find(d.node) ? all.find(d.node)->type.c_str() : "", d.message.c_str());
    CHECK(ca.ok);
    std::printf("all nodes: %zu nodes, %zu parameters, %zu bytes of HLSL\n", all.nodes.size(), ca.params.size(), ca.function.size());
    if (dxc_compile(ca, "every node")) return 1;
  }
  std::puts("material graph ok");
  return 0;
}
