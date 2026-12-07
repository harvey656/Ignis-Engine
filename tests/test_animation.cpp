// glTF animations and skins: loader parsing + validation, sampling (LINEAR / STEP / CUBICSPLINE), and the Animator driving entities.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "asset/animation.h"
#include "asset/gltf.h"
#include "asset/instantiate.h"
#include "check.h"
#include "scene/transform.h"
using namespace ignis;

static std::string b64(const std::vector<uint8_t>& d) {
  static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  for (size_t i = 0; i < d.size(); i += 3) {
    uint32_t v = uint32_t(d[i]) << 16 | (i + 1 < d.size() ? uint32_t(d[i + 1]) << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
    o += t[v >> 18 & 63];
    o += t[v >> 12 & 63];
    o += i + 1 < d.size() ? t[v >> 6 & 63] : '=';
    o += i + 2 < d.size() ? t[v & 63] : '=';
  }
  return o;
}
template <class T>
static void put(std::vector<uint8_t>& b, T v) { const uint8_t* p = reinterpret_cast<const uint8_t*>(&v); b.insert(b.end(), p, p + sizeof v); }
static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }

// Two-bone "arm": node 0 = root joint, node 1 = child joint 1 m up (+Y), node 2 = the skinned mesh (a triangle).
// Animation 0 moves the root along +X (translation, LINEAR, 0..1 s) and rotates the child 90 degrees about Z (rotation, 0..1 s).
// Animation 1 is a STEP scale on the child. Animation 2 is a CUBICSPLINE translation on the root.
static std::string arm_doc(bool break_times = false) {
  std::vector<uint8_t> b;
  std::vector<std::string> views, accs;
  auto add_view = [&](size_t from) {
    while (b.size() % 4) b.push_back(0);
    views.push_back(R"({"buffer":0,"byteOffset":)" + std::to_string(from) + R"(,"byteLength":)" + std::to_string(b.size() - from) + "}");
    return int(views.size()) - 1;
  };
  auto add_acc = [&](int view, const char* ctype, int count, const char* type, bool norm = false) {
    accs.push_back(R"({"bufferView":)" + std::to_string(view) + R"(,"componentType":)" + ctype + R"(,"count":)" + std::to_string(count) + R"(,"type":")" + type + "\"" + (norm ? R"(,"normalized":true)" : "") + "}");
    return int(accs.size()) - 1;
  };
  size_t s = b.size();
  for (float f : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 2.f, 0.f}) put(b, f);       // positions: (0,0,0) (1,0,0) (0,2,0)
  const int a_pos = add_acc(add_view(s), "5126", 3, "VEC3");
  s = b.size();
  for (uint16_t i : {0, 1, 2}) put(b, i);
  const int a_idx = add_acc(add_view(s), "5123", 3, "SCALAR");
  s = b.size();
  for (uint8_t j : {0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0}) put(b, j);               // joints: v0 -> 0, v1 -> 1, v2 -> 0/1
  const int a_joints = add_acc(add_view(s), "5121", 3, "VEC4");
  s = b.size();
  for (float f : {1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 2.f, 2.f, 0.f, 0.f}) put(b, f);  // weights (v2 is un-normalised on purpose)
  const int a_weights = add_acc(add_view(s), "5126", 3, "VEC4");
  s = b.size();
  for (float f : {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,  1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1}) put(b, f);  // inverse binds
  const int a_ibm = add_acc(add_view(s), "5126", 2, "MAT4");
  s = b.size();
  for (float f : {0.f, break_times ? 0.f : 1.f}) put(b, f);
  const int a_t01 = add_acc(add_view(s), "5126", 2, "SCALAR");
  s = b.size();
  for (float f : {0.f, 0.f, 0.f, 2.f, 0.f, 0.f}) put(b, f);
  const int a_trans = add_acc(add_view(s), "5126", 2, "VEC3");
  s = b.size();
  const float h = std::sqrt(0.5f);
  for (float f : {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, h, h}) put(b, f);                // identity -> 90 degrees about Z
  const int a_rot = add_acc(add_view(s), "5126", 2, "VEC4");
  s = b.size();
  for (float f : {1.f, 1.f, 1.f, 3.f, 3.f, 3.f}) put(b, f);
  const int a_scale = add_acc(add_view(s), "5126", 2, "VEC3");
  s = b.size();
  // cubic translation: keys at t = 0 and 1; (in, value, out) triples: value 0 -> 4 with zero tangents => smoothstep
  for (float f : {0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f,  0.f, 0.f, 0.f, 4.f, 0.f, 0.f, 0.f, 0.f, 0.f}) put(b, f);
  const int a_cubic = add_acc(add_view(s), "5126", 4, "VEC3");
  (void)a_cubic;
  std::string out = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,2]}],)";
  out += R"("nodes":[{"name":"root","children":[1]},{"name":"tip","translation":[0,1,0]},{"name":"skinned","mesh":0,"skin":0}],)";
  out += R"("meshes":[{"primitives":[{"attributes":{"POSITION":)" + std::to_string(a_pos) + R"(,"JOINTS_0":)" + std::to_string(a_joints) + R"(,"WEIGHTS_0":)" + std::to_string(a_weights) + R"(},"indices":)" + std::to_string(a_idx) + "}]}],";
  out += R"("skins":[{"joints":[0,1],"inverseBindMatrices":)" + std::to_string(a_ibm) + "}],";
  const std::string t01 = std::to_string(a_t01), trans = std::to_string(a_trans), rot = std::to_string(a_rot), scl = std::to_string(a_scale);
  out += R"J("animations":[
    {"name":"move","samplers":[{"input":)J" + t01 + R"J(,"output":)J" + trans + R"J(},{"input":)J" + t01 + R"J(,"output":)J" + rot + R"J(}],
     "channels":[{"sampler":0,"target":{"node":0,"path":"translation"}},{"sampler":1,"target":{"node":1,"path":"rotation"}}]},
    {"name":"pop","samplers":[{"input":)J" + t01 + R"J(,"output":)J" + scl + R"J(,"interpolation":"STEP"}],"channels":[{"sampler":0,"target":{"node":1,"path":"scale"}}]}],)J";
  std::string acc_s, view_s;
  for (size_t i = 0; i < accs.size(); ++i) acc_s += (i ? "," : "") + accs[i];
  for (size_t i = 0; i < views.size(); ++i) view_s += (i ? "," : "") + views[i];
  out += R"("accessors":[)" + acc_s + R"(],"bufferViews":[)" + view_s + R"(],"buffers":[{"byteLength":)" + std::to_string(b.size()) + R"(,"uri":"data:application/octet-stream;base64,)" + b64(b) + "\"}]}";
  return out;
}

int main() {
  // ---- loader: skins + animations parsed ----
  const std::string doc = arm_doc();
  gltf::Asset a = gltf::load_memory(doc.data(), doc.size());
  CHECK(a.warnings.empty());
  CHECK(a.animations.size() == 2 && a.skins.size() == 1);
  CHECK(a.skins[0].joints == (std::vector<int>{0, 1}));
  CHECK(near(a.skins[0].inverse_bind[16 + 13], -1.f) && near(a.skins[0].inverse_bind[0], 1.f));
  CHECK(a.nodes[2].skin == 0 && a.nodes[2].mesh == 0);
  const gltf::Primitive& p = a.meshes[0].primitives[0];
  CHECK(p.joints.size() == 12 && p.weights.size() == 12);
  CHECK(p.joints[0] == 0 && p.joints[4] == 1 && p.joints[8] == 0 && p.joints[9] == 1);
  CHECK(near(p.weights[8], 0.5f) && near(p.weights[9], 0.5f));  // 2,2 renormalised
  const gltf::Animation& move = a.animations[0];
  CHECK(move.name == "move" && move.channels.size() == 2 && move.samplers.size() == 2 && near(move.duration, 1.f));
  CHECK(move.channels[0].path == gltf::AnimPath::Translation && move.samplers[1].comps == 4);
  CHECK(a.animations[1].samplers[0].interp == gltf::AnimInterp::Step);

  // ---- loader rejects malformed animations ----
  {
    const std::string bad = arm_doc(true);  // times 0, 0: not strictly increasing
    bool threw = false;
    try { gltf::load_memory(bad.data(), bad.size()); } catch (const gltf::GltfError&) { threw = true; }
    CHECK(threw);
    std::string bad2 = doc;
    const size_t at = bad2.find("\"skins\":[{\"joints\":[0,1]");
    CHECK(at != std::string::npos);
    bad2.replace(at + 20, 5, "[0,9]");  // joint node 9 does not exist
    threw = false;
    try { gltf::load_memory(bad2.data(), bad2.size()); } catch (const gltf::GltfError&) { threw = true; }
    CHECK(threw);
  }

  // ---- sampling ----
  {
    float v[4];
    sample_animation(move.samplers[0], 0.5f, v);
    CHECK(near(v[0], 1.f) && near(v[1], 0.f));
    sample_animation(move.samplers[0], -3.f, v);   // clamps
    CHECK(near(v[0], 0.f));
    sample_animation(move.samplers[0], 7.f, v);
    CHECK(near(v[0], 2.f));
    sample_animation(move.samplers[1], 0.5f, v);   // slerp midpoint: 45 degrees about Z
    CHECK(near(v[2], std::sin(0.3926991f)) && near(v[3], std::cos(0.3926991f)));
    CHECK(near(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3], 1.f));
    sample_animation(a.animations[1].samplers[0], 0.99f, v);  // STEP holds the first key
    CHECK(near(v[0], 1.f));
    sample_animation(a.animations[1].samplers[0], 1.f, v);
    CHECK(near(v[0], 3.f));
    gltf::AnimSampler cubic;  // smoothstep: value 0 -> 4, zero tangents
    cubic.interp = gltf::AnimInterp::CubicSpline;
    cubic.comps = 3;
    cubic.times = {0.f, 1.f};
    cubic.values = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0};
    sample_animation(cubic, 0.5f, v);
    CHECK(near(v[0], 2.f));
    sample_animation(cubic, 0.25f, v);
    CHECK(near(v[0], 4.f * (3 * 0.0625f - 2 * 0.015625f)));
  }

  // ---- Animator: drives the entities from instantiate() ----
  {
    World w;
    std::vector<Entity> nodes = instantiate(w, a);
    CHECK(nodes.size() == 3 && nodes[0].valid() && nodes[1].valid());
    AnimationSet set;
    CHECK(set.add_asset(a, nodes) == 0 && set.size() == 2);
    Animator* an = set.get(0);
    CHECK(an && !an->playing);
    set.update(w, 0.5f);  // not playing: nothing moves
    CHECK(near(w.get<Transform>(nodes[0])->position[0], 0.f));
    an->playing = true;
    set.update(w, 0.5f);
    CHECK(near(w.get<Transform>(nodes[0])->position[0], 1.f));
    CHECK(near(w.get<Transform>(nodes[1])->rotation[2], std::sin(0.3926991f)));
    CHECK(near(w.get<Transform>(nodes[1])->position[1], 1.f));  // untouched channel target keeps its rest value
    set.update(w, 0.75f);  // loops: 1.25 -> 0.25
    CHECK(near(w.get<Transform>(nodes[0])->position[0], 0.5f) && an->playing);
    an->loop = false;
    set.update(w, 5.f);
    CHECK(!an->playing && near(an->time, 1.f) && near(w.get<Transform>(nodes[0])->position[0], 2.f));
    an->time = 1.f; an->speed = -1.f; an->playing = true;  // backwards
    set.update(w, 0.25f);
    CHECK(near(w.get<Transform>(nodes[0])->position[0], 1.5f));
    CHECK(set.get(9) == nullptr);
    w.destroy(nodes[1]);  // a destroyed target is skipped, not a crash
    an->apply(w);
  }
  std::puts("animation ok");
  return 0;
}
