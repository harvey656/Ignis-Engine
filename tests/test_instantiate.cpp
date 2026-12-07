#include <cmath>
#include <cstdio>
#include <string>

#include "asset/instantiate.h"
#include "check.h"
using namespace ignis;

static bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main() {
  // node 0 (root, matrix translate 5,0,0 + uniform scale 2) -> node 1 (mesh, TRS) ; node 2 camera root; node 3 unreachable
  const std::string doc = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,2]}],
    "cameras":[{"type":"perspective","perspective":{"yfov":0.6,"znear":0.2,"zfar":90}},
               {"type":"orthographic","orthographic":{"xmag":3,"ymag":2,"znear":0.1,"zfar":10}}],
    "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}],
    "accessors":[{"componentType":5126,"count":0,"type":"VEC3"}],
    "nodes":[{"matrix":[2,0,0,0,0,2,0,0,0,0,2,0,5,0,0,1],"children":[1]},
             {"mesh":0,"translation":[1,0,0],"rotation":[0,0,0.7071068,0.7071068]},
             {"camera":1},
             {"mesh":0}]})";
  gltf::Asset a;
  try { a = gltf::load_memory(doc.data(), doc.size()); } catch (const gltf::GltfError& e) { std::fprintf(stderr, "%s\n", e.what()); return 1; }

  World w;
  InstantiateOptions opt; opt.mesh_base = 10;
  auto es = instantiate(w, a, -1, opt);
  CHECK(es.size() == 4 && es[0].valid() && es[1].valid() && es[2].valid() && !es[3].valid());
  CHECK(w.entity_count() == 3);
  CHECK(!w.has<Parent>(es[0]) && w.get<Parent>(es[1])->entity == es[0]);
  CHECK(w.get<MeshRenderer>(es[1])->mesh == 10 && !w.has<MeshRenderer>(es[0]));
  CHECK(near(w.get<Transform>(es[0])->scale[0], 2) && near(w.get<Transform>(es[0])->position[0], 5));
  const Camera* c = w.get<Camera>(es[2]);
  CHECK(c && c->projection == uint32_t(Projection::Orthographic) && near(c->ortho_height, 4) && near(c->near_plane, 0.1f));

  propagate_transforms(w);
  // child translation (1,0,0) goes through the parent (scale 2, translate 5): world x = 7
  const Mat4& m = w.get<WorldMatrix>(es[1])->m;
  CHECK(near(m.at(0, 3), 7) && near(m.at(1, 3), 0));
  CHECK(near(m.at(1, 0), 2) && near(m.at(0, 1), -2));  // 90deg about Z with uniform scale 2
  // check against the loader's own world matrices
  auto ref = a.world_matrices(0);
  for (int i = 0; i < 3; ++i) {
    const Mat4& wm = w.get<WorldMatrix>(es[size_t(i)])->m;
    for (int k = 0; k < 16; ++k) CHECK(near(wm.m[k], ref[size_t(i) * 16 + size_t(k)]));
  }
  std::puts("instantiate OK");
}
