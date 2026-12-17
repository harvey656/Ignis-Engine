// FBX and OBJ/MTL import through ufbx (engine/asset/fbx_obj.h) on the samples in samples/assets/import
// (tools/make_import_samples.py): units and axes, hierarchy, skin, blend shape, animation, materials and textures.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "asset/fbx_obj.h"
#include "asset/import_settings.h"

using namespace ignis;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

const std::string kDir = std::string(IGNIS_SAMPLE_ASSETS) + "/import";

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

int find_node(const gltf::Asset& a, const std::string& name) {
  for (size_t i = 0; i < a.nodes.size(); ++i)
    if (a.nodes[i].name == name) return int(i);
  return -1;
}

void bounds(const gltf::Asset& a, const float* world, int node, float lo[3], float hi[3]) {
  for (int k = 0; k < 3; ++k) { lo[k] = 1e30f; hi[k] = -1e30f; }
  const gltf::Mesh& m = a.meshes[size_t(a.nodes[size_t(node)].mesh)];
  const float* w = world + size_t(node) * 16;
  for (const auto& p : m.primitives)
    for (size_t i = 0; i + 2 < p.positions.size(); i += 3)
      for (int k = 0; k < 3; ++k) {
        const float v = w[k] * p.positions[i] + w[4 + k] * p.positions[i + 1] + w[8 + k] * p.positions[i + 2] + w[12 + k];
        lo[k] = std::min(lo[k], v);
        hi[k] = std::max(hi[k], v);
      }
}

void mul(const float* a, const float* b, float* o) {
  for (int c = 0; c < 4; ++c)
    for (int r = 0; r < 4; ++r) {
      float s = 0.f;
      for (int k = 0; k < 4; ++k) s += a[k * 4 + r] * b[c * 4 + k];
      o[c * 4 + r] = s;
    }
}

void test_tentacle() {
  const gltf::Asset a = load_fbx_obj_file(kDir + "/tentacle.fbx");
  for (const auto& w : a.warnings) std::printf("  warning: %s\n", w.c_str());
  const int mesh_node = find_node(a, "Tentacle"), root = find_node(a, "Root"), mid = find_node(a, "Middle"), tip = find_node(a, "Tip");
  CHECK(mesh_node >= 0 && root >= 0 && mid >= 0 && tip >= 0);
  if (mesh_node < 0 || root < 0 || mid < 0 || tip < 0) return;
  CHECK(a.nodes[size_t(mid)].parent == root);
  CHECK(a.nodes[size_t(tip)].parent == mid);
  CHECK(a.nodes[size_t(mesh_node)].mesh >= 0);
  CHECK(a.meshes.size() == 1);
  CHECK(a.scenes.size() == 1 && a.default_scene == 0);
  const std::vector<float> world = a.world_matrices(0);

  // Z-up centimetres -> Y-up metres: the 200 cm tube stands 2 m tall along +Y, 0.3 m across
  float lo[3], hi[3];
  bounds(a, world.data(), mesh_node, lo, hi);
  std::printf("  tentacle bounds %.3f..%.3f  %.3f..%.3f  %.3f..%.3f\n", lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]);
  CHECK(near(lo[1], 0.f, 0.01f) && near(hi[1], 2.f, 0.01f));
  CHECK(near(hi[0] - lo[0], 0.3f, 0.01f) && near(hi[2] - lo[2], 0.3f, 0.02f));
  // the bones follow: Tip's bind position is 1.333 m up
  CHECK(near(world[size_t(tip) * 16 + 13], 4.f / 3.f, 0.01f));
  CHECK(near(world[size_t(tip) * 16 + 12], 0.f, 0.01f) && near(world[size_t(tip) * 16 + 14], 0.f, 0.01f));

  const gltf::Primitive& p = a.meshes[0].primitives[0];
  CHECK(a.meshes[0].primitives.size() == 1);
  CHECK(!p.indices.empty() && p.indices.size() % 3 == 0);
  CHECK(p.indices.size() == size_t(8 * 8 * 2 * 3));   // 8 rings of 8 quads
  CHECK(p.positions.size() / 3 == size_t(9 * 9));     // welded back to the control points (9 per ring with the seam)
  CHECK(p.normals.size() == p.positions.size());
  CHECK(!p.uv0.empty());
  // in world space (the axis change can stay on the node): outward normals point away from the Y axis and lie flat
  const float* mw = &world[size_t(mesh_node) * 16];
  auto to_world = [&](const float* v, float w, float out[3]) {
    for (int r = 0; r < 3; ++r) out[r] = mw[r] * v[0] + mw[4 + r] * v[1] + mw[8 + r] * v[2] + mw[12 + r] * w;
  };
  bool normals_ok = true, uv_ok = true;
  for (size_t v = 0; v * 3 < p.positions.size(); ++v) {
    float pw[3], nw[3];
    to_world(&p.positions[v * 3], 1.f, pw);
    to_world(&p.normals[v * 3], 0.f, nw);
    if (pw[0] * nw[0] + pw[2] * nw[2] <= 0.f || std::fabs(nw[1]) > 1e-3f) normals_ok = false;
    if (!near(p.uv0[v * 2 + 1], 1.f - pw[1] / 2.f, 0.01f)) uv_ok = false;   // v flipped: bottom ring v = 1, top v = 0
  }
  CHECK(normals_ok);
  CHECK(uv_ok);
  // winding: counter-clockwise from outside (face normal agrees with the vertex normals)
  {
    const uint32_t i0 = p.indices[0], i1 = p.indices[1], i2 = p.indices[2];
    float e1[3], e2[3], n[3];
    for (int k = 0; k < 3; ++k) { e1[k] = p.positions[i1 * 3 + k] - p.positions[i0 * 3 + k]; e2[k] = p.positions[i2 * 3 + k] - p.positions[i0 * 3 + k]; }
    n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
    CHECK(n[0] * p.normals[i0 * 3] + n[1] * p.normals[i0 * 3 + 1] + n[2] * p.normals[i0 * 3 + 2] > 0.f);
  }

  // skin: three joints, four weights per vertex summing to 1, and the bind pose reproduces the mesh
  CHECK(a.skins.size() == 1);
  CHECK(a.nodes[size_t(mesh_node)].skin == 0);
  if (a.skins.size() == 1) {
    const gltf::Skin& s = a.skins[0];
    CHECK(s.joints.size() == 3 && s.inverse_bind.size() == 3 * 16);
    CHECK(p.joints.size() == p.positions.size() / 3 * 4 && p.weights.size() == p.joints.size());
    bool weights_ok = true, bind_ok = true;
    for (size_t v = 0; v * 4 < p.weights.size(); ++v) {
      float sum = 0.f, out[3] = {0, 0, 0};
      for (int k = 0; k < 4; ++k) {
        const float w = p.weights[v * 4 + size_t(k)];
        sum += w;
        if (w <= 0.f) continue;
        const uint16_t j = p.joints[v * 4 + size_t(k)];
        if (j >= s.joints.size()) { weights_ok = false; continue; }
        float m[16];
        mul(&world[size_t(s.joints[j]) * 16], &s.inverse_bind[size_t(j) * 16], m);
        for (int r = 0; r < 3; ++r)
          out[r] += w * (m[r] * p.positions[v * 3] + m[4 + r] * p.positions[v * 3 + 1] + m[8 + r] * p.positions[v * 3 + 2] + m[12 + r]);
      }
      if (!near(sum, 1.f)) weights_ok = false;
      for (int r = 0; r < 3; ++r) {
        const float want = mw[r] * p.positions[v * 3] + mw[4 + r] * p.positions[v * 3 + 1] + mw[8 + r] * p.positions[v * 3 + 2] + mw[12 + r];
        if (!near(out[r], want, 2e-3f)) bind_ok = false;
      }
    }
    CHECK(weights_ok);
    CHECK(bind_ok);
  }

  // blend shape: one target, default weight 0, pushes the middle outwards by up to 0.1 m
  CHECK(p.targets.size() == 1);
  CHECK(a.meshes[0].weights.size() == 1 && near(a.meshes[0].weights[0], 0.f));
  if (p.targets.size() == 1) {
    float most = 0.f;
    for (size_t i = 0; i + 2 < p.targets[0].positions.size(); i += 3)
      most = std::max(most, std::hypot(p.targets[0].positions[i], p.targets[0].positions[i + 2]));
    CHECK(near(most, 0.1f, 0.005f));
  }

  // material: Phong diffuse with a texture found next to the file (the absolute path in it does not exist)
  CHECK(a.materials.size() == 1);
  CHECK(p.material == 0);
  if (!a.materials.empty()) {
    const gltf::Material& m = a.materials[0];
    CHECK(m.name == "TentacleSkin");
    CHECK(m.base_color_tex.texture == 0);
    CHECK(near(m.base_color[0], 1.f) && near(m.base_color[3], 1.f));
    CHECK(m.alpha_mode == gltf::AlphaMode::Opaque);
  }
  CHECK(a.textures.size() == 1 && a.images.size() == 1);
  if (!a.images.empty()) CHECK(a.images[0].mime == "image/png" && a.images[0].data.size() > 50);

  // light (intensity 250 / 100) and camera (50 degree vertical field of view, looking at the tentacle along -Z in Y-up)
  CHECK(a.lights.size() == 1 && a.cameras.size() == 1);
  if (a.lights.size() == 1) {
    CHECK(a.lights[0].type == 1);
    CHECK(near(a.lights[0].intensity, 2.5f, 0.01f));
    CHECK(near(a.lights[0].color[1], 0.85f));
  }
  const int cam = find_node(a, "View");
  CHECK(cam >= 0);
  if (a.cameras.size() == 1 && cam >= 0) {
    CHECK(a.cameras[0].perspective);
    CHECK(near(a.cameras[0].znear, 0.1f, 1e-3f));
    CHECK(near(a.cameras[0].yfov, 50.f * 3.14159265f / 180.f, 0.01f));
    CHECK(near(a.cameras[0].aspect, 16.f / 9.f, 0.01f));
    const float* w = &world[size_t(cam) * 16];
    std::printf("  camera at %.2f %.2f %.2f, forward %.2f %.2f %.2f, up %.2f %.2f %.2f, yfov %.3f\n", w[12], w[13], w[14], -w[8], -w[9], -w[10], w[4],
                w[5], w[6], a.cameras[0].yfov);
    CHECK(near(w[12], 0.f, 0.01f) && near(w[13], 1.f, 0.01f) && near(w[14], 4.f, 0.01f));   // (0,-400,100) cm Z-up
    CHECK(near(-w[10], -1.f, 0.01f));   // looks towards the origin (-Z)
    CHECK(near(w[5], 1.f, 0.01f));      // up is +Y
  }
  const int lamp = find_node(a, "Lamp");
  CHECK(lamp >= 0 && a.nodes[size_t(lamp)].light == 0);

  // animation: "Bend", 2 s, rotations on Middle and Tip that peak at 35 degrees at 1 s
  CHECK(a.animations.size() == 1);
  if (a.animations.size() == 1) {
    const gltf::Animation& an = a.animations[0];
    CHECK(an.name == "Bend");
    CHECK(near(an.duration, 2.f, 0.02f));
    int rot_channels = 0;
    for (const auto& ch : an.channels) {
      if (ch.path != gltf::AnimPath::Rotation) continue;
      if (ch.node != mid && ch.node != tip) continue;
      ++rot_channels;
      const gltf::AnimSampler& s = an.samplers[size_t(ch.sampler)];
      CHECK(s.comps == 4 && s.values.size() == s.times.size() * 4);
      CHECK(std::is_sorted(s.times.begin(), s.times.end()));
      float peak = 0.f;
      for (size_t k = 0; k < s.times.size(); ++k) peak = std::max(peak, 2.f * std::acos(std::min(1.f, std::fabs(s.values[k * 4 + 3]))));
      CHECK(near(peak * 180.f / 3.14159265f, 35.f, 0.5f));
    }
    CHECK(rot_channels == 2);
  }
}

void test_crate() {
  const gltf::Asset a = load_fbx_obj_file(kDir + "/crate.obj");
  for (const auto& w : a.warnings) std::printf("  warning: %s\n", w.c_str());
  CHECK(a.meshes.size() == 1);
  CHECK(a.materials.size() == 2);
  if (a.meshes.size() != 1 || a.materials.size() != 2) return;
  const gltf::Mesh& m = a.meshes[0];
  CHECK(m.primitives.size() == 2);   // one per material
  size_t tris = 0;
  for (const auto& p : m.primitives) tris += p.indices.size() / 3;
  CHECK(tris == 12);
  int wood = -1, metal = -1;
  for (size_t i = 0; i < a.materials.size(); ++i) {
    if (a.materials[i].name == "wood") wood = int(i);
    if (a.materials[i].name == "metal") metal = int(i);
  }
  CHECK(wood >= 0 && metal >= 0);
  if (wood < 0 || metal < 0) return;
  CHECK(a.materials[size_t(wood)].base_color_tex.texture >= 0);
  CHECK(a.materials[size_t(metal)].base_color_tex.texture < 0);
  CHECK(near(a.materials[size_t(metal)].base_color[0], 0.35f) && near(a.materials[size_t(metal)].base_color[2], 0.4f));
  CHECK(near(a.materials[size_t(metal)].metallic, 1.f));
  CHECK(near(a.materials[size_t(metal)].roughness, 0.3f));
  for (const auto& p : m.primitives) CHECK(p.indices.size() / 3 == (p.material == wood ? 8u : 4u));
  CHECK(a.images.size() == 1);
  // OBJ has no units: taken as metres, Y up; the crate is 1 m on each side and stands on the origin
  int node = -1;
  for (size_t i = 0; i < a.nodes.size(); ++i)
    if (a.nodes[i].mesh == 0) node = int(i);
  CHECK(node >= 0);
  if (node < 0) return;
  const std::vector<float> world = a.world_matrices(0);
  float lo[3], hi[3];
  bounds(a, world.data(), node, lo, hi);
  CHECK(near(lo[1], 0.f) && near(hi[1], 1.f) && near(lo[0], -0.5f) && near(hi[2], 0.5f));
  // the UVs: v flipped like every other import (OBJ's v counts up from the bottom)
  bool uv_ok = false;
  for (const auto& p : m.primitives)
    if (p.material == wood)
      for (size_t v = 0; v * 3 < p.positions.size(); ++v)
        if (near(p.positions[v * 3 + 1], 0.f) && near(p.uv0[v * 2 + 1], 1.f)) uv_ok = true;
  CHECK(uv_ok);
}

void test_load_model_and_memory() {
  // load_model() dispatches on the extension and applies the sidecar settings like for glTF
  ImportSettings used;
  std::string warning;
  const gltf::Asset a = load_model(kDir + "/crate.obj", &used, &warning);
  CHECK(a.meshes.size() == 1);
  CHECK(is_model_file("x/Y.FBX") && is_model_file("a.obj") && is_model_file("a.glb") && !is_model_file("a.png"));
  CHECK(is_ufbx_model("a.Obj") && !is_ufbx_model("a.gltf"));

  // from memory, without a directory: the OBJ loads without its .mtl (no materials), no crash
  std::ifstream f(kDir + "/crate.obj", std::ios::binary);
  const std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  const gltf::Asset b = load_fbx_obj_memory(bytes.data(), bytes.size(), "crate.obj");
  CHECK(b.meshes.size() == 1);
  CHECK(b.textures.empty());
  // with the directory the .mtl and texture are found
  const gltf::Asset c = load_fbx_obj_memory(bytes.data(), bytes.size(), "crate.obj", kDir);
  CHECK(c.materials.size() == 2 && c.textures.size() == 1);

  // broken input throws GltfError with the file name
  bool threw = false;
  const char junk[] = "Kaydara FBX Binary  \0\x1a\0garbage";
  try { load_fbx_obj_memory(junk, sizeof junk, "junk.fbx"); } catch (const gltf::GltfError& e) { threw = std::string(e.what()).find("junk.fbx") != std::string::npos; }
  CHECK(threw);
  threw = false;
  try { load_fbx_obj_file(kDir + "/missing.fbx"); } catch (const gltf::GltfError&) { threw = true; }
  CHECK(threw);
}


// corrupt FBX / OBJ input (bit flips, truncation, random bytes) must throw GltfError or give a consistent asset, never crash
void fuzz_models() {
  for (const char* name : {"tentacle.fbx", "crate.obj"}) {
    std::ifstream f(kDir + "/" + name, std::ios::binary);
    const std::vector<uint8_t> good((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::mt19937 rng(7);
    int loaded = 0;
    const int iters = 600;
    for (int i = 0; i < iters; ++i) {
      std::vector<uint8_t> b = good;
      auto r = [&](size_t n) { return n ? size_t(rng() % n) : size_t(0); };
      switch (rng() % 4) {
        case 0: for (int k = 0, n = 1 + int(rng() % 8); k < n && !b.empty(); ++k) b[r(b.size())] ^= uint8_t(1u << (rng() % 8)); break;
        case 1: b.resize(r(b.size() + 1)); break;
        case 2: for (size_t k = 0, n = 1 + r(32); k < n && !b.empty(); ++k) b[r(b.size())] = uint8_t("0123456789-.,e:*{}\n "[rng() % 21]); break;
        default: for (size_t k = 0, n = 1 + r(32); k < n && !b.empty(); ++k) b[r(b.size())] = uint8_t(rng()); break;
      }
      try {
        const gltf::Asset a = load_fbx_obj_memory(b.data(), b.size(), name, kDir);
        ++loaded;
        bool ok = true;
        for (const auto& m : a.meshes)
          for (const auto& p : m.primitives) {
            const size_t nv = p.positions.size() / 3;
            for (uint32_t ix : p.indices) ok = ok && ix < nv;
            ok = ok && (p.material < 0 || size_t(p.material) < a.materials.size());
            for (const auto& t : p.targets) ok = ok && t.positions.size() == p.positions.size();
          }
        for (const auto& n : a.nodes) ok = ok && n.mesh < int(a.meshes.size()) && n.skin < int(a.skins.size()) && n.parent < int(a.nodes.size());
        for (const auto& s : a.skins)
          for (int j : s.joints) ok = ok && j >= 0 && j < int(a.nodes.size());
        for (const auto& an : a.animations)
          for (const auto& sm : an.samplers) ok = ok && sm.values.size() == sm.times.size() * size_t(sm.comps);
        CHECK(ok);
      } catch (const gltf::GltfError&) {
      }
    }
    std::printf("  fuzz %s: %d/%d mutated files loaded\n", name, loaded, iters);
  }
}

}  // namespace

int main() {
  test_tentacle();
  test_crate();
  test_load_model_and_memory();
  fuzz_models();
  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("fbx_obj: ok\n");
  return 0;
}
