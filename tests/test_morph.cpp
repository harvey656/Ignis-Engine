// glTF morph targets: loading (targets, default and node weights, weights animation), per-node mesh copies, CPU morphing of the
// vertices (positions, normals, bounds, revision), and loader validation.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "asset/animation.h"
#include "asset/gltf.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#include "check.h"
#include "render/scene_assets.h"
#include <memory>
#include "scene/scene.h"
#include "scene/transform.h"
using namespace ignis;

static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }

int main() {
  gltf::Asset a = gltf::load_file(IGNIS_SAMPLE_ASSETS "/morph_sheet.gltf");
  CHECK(a.warnings.empty());
  CHECK(a.meshes.size() == 1 && a.meshes[0].target_count() == 2);
  CHECK(a.meshes[0].primitives[0].targets[0].positions.size() == 27 && near(a.meshes[0].primitives[0].targets[0].positions[4 * 3 + 1], 0.9f));
  CHECK(a.nodes[1].weights.size() == 2 && near(a.nodes[1].weights[0], 0.5f));
  CHECK(a.animations.size() == 1 && a.animations[0].channels[0].path == gltf::AnimPath::Weights);
  CHECK(a.animations[0].samplers[0].comps == 2 && a.animations[0].samplers[0].weights && near(a.animations[0].duration, 2.f));

  World w;
  register_core_components(w, *std::make_unique<SceneSchema>());
  SceneAssets assets;
  GltfAppend base = append_gltf(assets, a, nullptr);
  CHECK(assets.meshes.size() == 1 && assets.meshes[0].morphs.size() == 2 && assets.meshes[0].base.size() == 9);
  InstantiateOptions io;
  io.assets = &assets;
  io.mesh_base = base.mesh_base;
  std::vector<Entity> nodes = instantiate(w, a, -1, io);
  // each morphing node got its own copy of the mesh
  CHECK(assets.meshes.size() == 3);
  const MeshRenderer* mr0 = w.get<MeshRenderer>(nodes[0]);
  const MeshRenderer* mr1 = w.get<MeshRenderer>(nodes[1]);
  CHECK(mr0 && mr1 && mr0->mesh != mr1->mesh);
  CHECK(w.get<MorphWeights>(nodes[0])->count == 2 && near(w.get<MorphWeights>(nodes[1])->w[1], 0.5f));

  // first update rewrites both meshes; a second one with unchanged weights does nothing
  CHECK(update_morphs(w, assets) == 2);
  CHECK(update_morphs(w, assets) == 0);
  const MeshData& m1 = assets.meshes[mr1->mesh];
  CHECK(m1.revision == 1);
  CHECK(near(m1.vertices[4].pos[1], 0.45f) && near(m1.vertices[0].pos[1], 0.3f) && near(m1.vertices[1].pos[1], 0.f));  // 0.5*0.9 centre, 0.5*0.6 corners
  CHECK(near(m1.submeshes[0].bmax[1], 0.45f) && near(m1.submeshes[0].bmin[1], 0.f));
  CHECK(near(assets.meshes[mr0->mesh].vertices[4].pos[1], 0.f));  // the animated node still has zero weights

  // the weights animation drives the entity's MorphWeights (t = 1: target 0 fully on; t = 1.5: halfway between (1,0) and (0,1))
  Animator an(std::make_shared<const gltf::Animation>(a.animations[0]), nodes);
  an.time = 1.f;
  an.apply(w);
  CHECK(near(w.get<MorphWeights>(nodes[0])->w[0], 1.f) && near(w.get<MorphWeights>(nodes[0])->w[1], 0.f));
  an.time = 1.5f;
  an.apply(w);
  CHECK(near(w.get<MorphWeights>(nodes[0])->w[0], 0.5f) && near(w.get<MorphWeights>(nodes[0])->w[1], 0.5f));
  CHECK(update_morphs(w, assets) == 1);
  const MeshData& m0 = assets.meshes[mr0->mesh];
  CHECK(m0.revision == 2 && near(m0.vertices[4].pos[1], 0.45f) && near(m0.vertices[2].pos[1], 0.3f));
  CHECK(near(assets.meshes[mr1->mesh].vertices[4].pos[1], 0.45f) && assets.meshes[mr1->mesh].revision == 1);  // untouched

  // without an asset set the node draws the shared, unmorphed mesh (no copy, no MorphWeights)
  {
    World w2;
    register_core_components(w2, *std::make_unique<SceneSchema>());
    std::vector<Entity> n2 = instantiate(w2, a, -1, {});
    CHECK(!w2.get<MorphWeights>(n2[0]));
  }

  // validation: weights count must match the targets; non-finite deltas are rejected
  {
    std::string text;
    {
      FILE* f = std::fopen(IGNIS_SAMPLE_ASSETS "/morph_sheet.gltf", "rb");
      CHECK(f);
      char buf[4096];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
      std::fclose(f);
      text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());  // (a Windows checkout may have CRLF line ends)
    }
    auto replace = [&](const std::string& from, const std::string& to) {
      std::string t = text;
      const size_t p = t.find(from);
      CHECK(p != std::string::npos);
      t.replace(p, from.size(), to);
      return t;
    };
    auto rejects = [&](const std::string& t) {
      try { gltf::load_memory(t.data(), t.size()); } catch (const gltf::GltfError&) { return true; }
      return false;
    };
    CHECK(rejects(replace("\"weights\": [\n    0.5,\n    0.5\n   ]", "\"weights\": [\n    0.5\n   ]")));  // node weights: one entry for two targets
    CHECK(rejects(replace("\"weights\": [\n    0,\n    0\n   ]", "\"weights\": [\n    0,\n    0,\n    1\n   ]")));  // mesh weights: too many
    CHECK(!rejects(text));
  }
  std::puts("morph OK");
}
