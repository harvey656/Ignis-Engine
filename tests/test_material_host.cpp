// Material graphs through the script host ABI (IgnisHost::material_graph_load / material_set_graph / material_set_param / material_get_param /
// material_set_texture): two materials made by a script become instances of one graph with their own values, and a texture parameter loads an
// image once.
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "asset/image.h"
#include "check.h"
#include "script/script_host.h"
using namespace ignis;
namespace fs = std::filesystem;

int main() {
  const fs::path dir = fs::temp_directory_path() / "ignis_material_host";
  fs::create_directories(dir);
  // a graph: Gloss -> Roughness, Tint -> Emissive, Albedo texture -> BaseColor
  matgraph::Graph g = matgraph::default_graph();
  const uint32_t out = g.output_node();
  const uint32_t sp = g.add("ScalarParameter"), vp = g.add("VectorParameter"), tx = g.add("TextureSample");
  g.prop(sp, "Name")->s = "Gloss";
  g.prop(sp, "Value")->v = {0.25f, 0, 0, 0};
  g.prop(vp, "Name")->s = "Tint";
  g.prop(tx, "Name")->s = "Albedo";
  g.prop(tx, "Texture")->s = "rock.png";   // the default, relative to the base folder
  CHECK(g.connect(sp, 0, out, uint32_t(g.input_index(*g.find(out), "Roughness"))));
  CHECK(g.connect(vp, 0, out, uint32_t(g.input_index(*g.find(out), "Emissive"))));
  CHECK(g.connect(tx, 0, out, uint32_t(g.input_index(*g.find(out), "BaseColor"))));
  std::string err;
  const std::string gpath = (dir / "rock.igmat").string();
  CHECK(matgraph::save(gpath, g, &err));
  const uint8_t px[16] = {200, 100, 50, 255, 200, 100, 50, 255, 200, 100, 50, 255, 200, 100, 50, 255};
  for (const char* name : {"rock.png", "moss.png"}) {
    const std::vector<uint8_t> png = encode_png(px, 2, 2);
    std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
  }
  fs::current_path(dir);

  IgnisWorld* cworld = ignis_world_create();
  IgnisCore core{};
  CHECK(ignis_world_register_core(cworld, &core) == IGNIS_OK);
  SceneAssets assets;
  assets.materials.push_back(MaterialData{});
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost h{};
  fill_host(h, hs);
  CHECK(h.size >= offsetof(IgnisHost, material_set_texture) + sizeof(void*));

  CHECK(h.material_graph_load(h.user, "missing.igmat") == IGNIS_NO_ASSET);
  const uint32_t gi = h.material_graph_load(h.user, "rock.igmat");
  CHECK(gi == 0 && assets.material_graphs.size() == 1 && assets.material_graphs[0].compiled.ok);
  CHECK(h.material_graph_load(h.user, gpath.c_str()) == gi);   // the same file: the same graph
  CHECK(assets.textures.size() == 1 && assets.material_graphs[0].textures.size() == 3);   // the default texture loaded once

  IgnisMaterialDesc d{};
  d.base_color[0] = d.base_color[1] = d.base_color[2] = d.base_color[3] = 1.f;
  d.roughness = 0.5f;
  const uint32_t a = h.create_material(h.user, &d), b = h.create_material(h.user, &d);
  CHECK(h.material_set_graph(h.user, a, gi) == IGNIS_OK && h.material_set_graph(h.user, b, gi) == IGNIS_OK);
  CHECK(h.material_set_graph(h.user, a, 7) == IGNIS_ERR_INVALID_ARG && h.material_set_graph(h.user, 99, gi) == IGNIS_ERR_INVALID_ARG);
  float v[4] = {0.8f, 0, 0, 0}, got[4] = {};
  CHECK(h.material_set_param(h.user, a, "Gloss", v) == IGNIS_OK);
  CHECK(h.material_get_param(h.user, a, "Gloss", got) == 1 && got[0] == 0.8f);
  CHECK(h.material_get_param(h.user, b, "Gloss", got) == 1 && got[0] == 0.25f);   // b keeps the default
  CHECK(h.material_set_param(h.user, a, "Nope", v) == IGNIS_ERR_INVALID_ARG && h.material_set_param(h.user, a, "Albedo", v) == IGNIS_ERR_INVALID_ARG);
  CHECK(h.material_get_param(h.user, a, "Nope", got) == 0 && h.material_get_param(h.user, 0, "Gloss", got) == 0);
  // textures: a's default, b's own file
  CHECK(h.material_get_param(h.user, a, "Albedo", got) == 1 && int(got[0]) == 0);
  CHECK(h.material_set_texture(h.user, b, "Albedo", "moss.png") == IGNIS_OK && assets.textures.size() == 2);
  CHECK(h.material_get_param(h.user, b, "Albedo", got) == 1 && int(got[0]) == 1);
  CHECK(h.material_set_texture(h.user, b, "Gloss", "moss.png") == IGNIS_ERR_INVALID_ARG);
  CHECK(h.material_set_texture(h.user, b, "Albedo", nullptr) == IGNIS_OK);
  CHECK(h.material_get_param(h.user, b, "Albedo", got) == 1 && int(got[0]) == 0 && assets.textures.size() == 2);   // back to the default, nothing reloaded
  // no graph again: the instance values go
  CHECK(h.material_set_graph(h.user, a, IGNIS_NO_ASSET) == IGNIS_OK && assets.materials[a].graph == -1 && assets.materials[a].graph_params.empty());
#ifdef IGNIS_SAMPLE_ASSETS
  {   // the sample graph (bindings/rust/examples/glow) compiles cleanly
    const uint32_t sg = h.material_graph_load(h.user, IGNIS_SAMPLE_ASSETS "/materials/glow.igmat");
    CHECK(sg != IGNIS_NO_ASSET && assets.material_graphs[sg].compiled.ok && assets.material_graphs[sg].compiled.warnings.empty());
    CHECK(assets.material_graphs[sg].compiled.params.size() == 3 && assets.material_graphs[sg].compiled.usage.time == false);
  }
#endif
  ignis_world_destroy(cworld);
  std::printf("material host OK\n");
  return 0;
}
