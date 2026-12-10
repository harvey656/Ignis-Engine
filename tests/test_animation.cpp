// glTF animations and skins: loader parsing + validation, sampling (LINEAR / STEP / CUBICSPLINE), and the Animator driving entities.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "asset/animation.h"
#include "asset/animation_graph.h"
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
  // ---- blending + state machine ----
  {
    auto make_clip = [](const char* name, std::vector<std::pair<int, std::pair<gltf::AnimPath, std::vector<float>>>> chans) {  // (node, (path, constant value))
      auto c = std::make_shared<gltf::Animation>();
      c->name = name;
      c->duration = 1.f;
      for (auto& [node, pv] : chans) {
        gltf::AnimSampler sm;
        sm.comps = pv.first == gltf::AnimPath::Rotation ? 4 : 3;
        sm.times = {0.f, 1.f};
        sm.values = pv.second;
        sm.values.insert(sm.values.end(), pv.second.begin(), pv.second.end());  // constant over the clip
        c->samplers.push_back(sm);
        c->channels.push_back({node, pv.first, int(c->samplers.size()) - 1});
      }
      return std::shared_ptr<const gltf::Animation>(c);
    };
    using P = gltf::AnimPath;
    auto A = make_clip("A", {{0, {P::Translation, {0, 0, 0}}}, {1, {P::Rotation, {0, 0, 0, 1}}}});
    auto B = make_clip("B", {{0, {P::Translation, {10, 0, 0}}}});                     // does not touch node 1
    auto Bneg = make_clip("Bneg", {{1, {P::Rotation, {0, 0, 0, -1}}}});               // same rotation as identity, opposite sign
    PoseBlender pb(2);
    pb.add(*A, 0.3f, 0.25f);
    pb.add(*B, 0.3f, 0.75f);
    pb.add(*A, 0.f, 0.f);  // zero weight: ignored
    std::vector<Transform> pose;
    std::vector<uint8_t> mask;
    pb.resolve(&pose, &mask);
    CHECK(near(pose[0].position[0], 7.5f) && mask[0] == kPoseTranslation);
    CHECK(mask[1] == kPoseRotation && near(pose[1].rotation[3], 1.f));   // only A animates node 1: it wins regardless of B's weight
    PoseBlender pr(2);
    pr.add(*A, 0.f, 0.5f);
    pr.add(*Bneg, 0.f, 0.5f);
    pr.resolve(&pose, &mask);
    CHECK(near(std::fabs(pose[1].rotation[3]), 1.f) && near(pose[1].rotation[0], 0.f));  // no cancellation to a zero quaternion

    World w;
    Entity n0 = w.create(Transform{}), n1 = w.create(Transform{});
    Rig rig;
    rig.nodes = {n0, n1};
    rig.rest.assign(2, Transform{});
    AnimationController ctl(rig, {A, B});
    const int idle = ctl.add_state("idle", 0), run = ctl.add_state("run", 1);
    AnimTransition up;
    up.from = idle; up.to = run; up.duration = 0.5f;
    up.conditions.push_back({"speed", CondOp::Greater, 0.5f});
    ctl.add_transition(up);
    AnimTransition down;
    down.from = run; down.to = idle; down.duration = 0.f;
    down.conditions.push_back({"stop", CondOp::Trigger, 0.f});
    ctl.add_transition(down);
    CHECK(ctl.state_index("run") == run && ctl.state_index("nope") == -1 && ctl.clip_index("B") == 1);
    ctl.update(w, 0.1f);
    CHECK(ctl.current_state() == idle && ctl.next_state() == -1 && near(w.get<Transform>(n0)->position[0], 0.f));
    ctl.set_float("speed", 1.f);
    ctl.update(w, 0.1f);   // transition fires; the fade starts at progress 0
    CHECK(ctl.next_state() == run && near(ctl.fade_progress(), 0.f));
    ctl.update(w, 0.25f);  // halfway
    CHECK(near(ctl.fade_progress(), 0.5f) && near(w.get<Transform>(n0)->position[0], 5.f));
    CHECK(near(w.get<Transform>(n1)->rotation[3], 1.f));   // node 1 is animated by the idle clip only
    ctl.update(w, 0.3f);   // fade complete
    CHECK(ctl.current_state() == run && ctl.next_state() == -1 && near(w.get<Transform>(n0)->position[0], 10.f));
    ctl.update(w, 0.1f);
    CHECK(ctl.current_state() == run);                       // the trigger has not been raised yet
    ctl.trigger("stop");
    ctl.update(w, 0.1f);   // duration 0: switches at once and the trigger is consumed
    CHECK(ctl.current_state() == idle && ctl.get_float("stop") == 0.f && near(w.get<Transform>(n0)->position[0], 0.f));
    CHECK(ctl.crossfade(run, 1.f) && ctl.next_state() == run && !ctl.crossfade(9, 1.f));
    ctl.update(w, 0.5f);
    CHECK(ctl.crossfade(idle, 1.f) && ctl.current_state() == run && ctl.next_state() == idle);  // ongoing fade completed first
    ctl.enabled = false;
    w.get<Transform>(n0)->position[0] = 123.f;
    ctl.update(w, 1.f);
    CHECK(near(w.get<Transform>(n0)->position[0], 123.f));  // disabled: leaves the world alone

    // exit time: a one-shot state leaves for the next after its clip has played once
    AnimationController ex(rig, {A, B});
    const int intro = ex.add_state("intro", 0, false), loopb = ex.add_state("loop", 1);
    AnimTransition leave;
    leave.from = intro; leave.to = loopb; leave.duration = 0.f; leave.has_exit_time = true; leave.exit_time = 1.f;
    ex.add_transition(leave);
    ex.update(w, 0.6f);
    CHECK(ex.current_state() == intro);
    ex.update(w, 0.5f);
    CHECK(ex.current_state() == loopb);

    // JSON graphs
    AnimationController jg(rig, {A, B});
    const char* good = R"({"parameters":{"speed":0,"grounded":true},
      "states":[{"name":"idle","clip":"A"},{"name":"run","clip":1,"speed":2,"loop":false}],
      "default":"run",
      "transitions":[{"from":"*","to":"idle","duration":0.1,"conditions":[{"param":"grounded","is":false},{"param":"hit","trigger":true}]},
                     {"from":"idle","to":"run","exit_time":0.5,"conditions":[{"param":"speed","greater_equal":1}]}]})";
    load_animation_graph(jg, good);
    CHECK(jg.state_count() == 2 && jg.current_state() == 1 && jg.state(1).speed == 2.f && !jg.state(1).loop && jg.get_float("grounded") == 1.f);
    auto rejects = [&](const char* text) {
      AnimationController c(rig, {A, B});
      try { load_animation_graph(c, text); } catch (const std::runtime_error&) { return true; }
      return false;
    };
    CHECK(rejects("not json"));
    CHECK(rejects(R"({"states":[]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":"missing"}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":0},{"name":"a","clip":1}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":0}],"transitions":[{"to":"b"}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":0}],"transitions":[{"to":"a","conditions":[{"param":"p"}]}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":0}],"transitions":[{"to":"a","conditions":[{"param":"p","greater":1,"less":2}]}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":5}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","clip":0}],"default":"zzz"})"));
  }
  // ---- blend trees ----
  {
    // ramp(L, D): node 0 translates x from 0 to L over D seconds; const(v): x stays v for 1 s
    auto ramp = [](const char* name, float L, float D) {
      auto c = std::make_shared<gltf::Animation>();
      c->name = name; c->duration = D;
      gltf::AnimSampler sm; sm.comps = 3; sm.times = {0.f, D}; sm.values = {0, 0, 0, L, 0, 0};
      c->samplers.push_back(sm);
      c->channels.push_back({0, gltf::AnimPath::Translation, 0});
      return std::shared_ptr<const gltf::Animation>(c);
    };
    auto fixed = [](const char* name, float x) {
      auto c = std::make_shared<gltf::Animation>();
      c->name = name; c->duration = 1.f;
      gltf::AnimSampler sm; sm.comps = 3; sm.times = {0.f, 1.f}; sm.values = {x, 0, 0, x, 0, 0};
      c->samplers.push_back(sm);
      c->channels.push_back({0, gltf::AnimPath::Translation, 0});
      return std::shared_ptr<const gltf::Animation>(c);
    };
    // weights
    {
      std::vector<BlendPoint> pts = {{0, {0.f, 0.f}}, {1, {1.f, 0.f}}, {2, {4.f, 0.f}}};
      auto w1 = [&](float x) { const float v[2] = {x, 0.f}; return blend_tree_weights(1, pts, v); };
      auto sum = [](const std::vector<float>& w) { float s = 0; for (float f : w) s += f; return s; };
      CHECK(near(w1(0.f)[0], 1.f) && near(w1(-3.f)[0], 1.f) && near(w1(9.f)[2], 1.f));            // clamped at the ends
      CHECK(near(w1(0.5f)[0], 0.5f) && near(w1(0.5f)[1], 0.5f) && near(w1(0.5f)[2], 0.f));
      CHECK(near(w1(1.f)[1], 1.f) && near(w1(2.5f)[1], 0.5f) && near(w1(2.5f)[2], 0.5f) && near(sum(w1(3.f)), 1.f));
      std::vector<BlendPoint> unsorted = {{2, {4.f, 0.f}}, {0, {0.f, 0.f}}, {1, {1.f, 0.f}}};
      const float v[2] = {0.5f, 0.f};
      const std::vector<float> wu = blend_tree_weights(1, unsorted, v);
      CHECK(near(wu[1], 0.5f) && near(wu[2], 0.5f) && near(wu[0], 0.f));
      std::vector<BlendPoint> p2 = {{0, {0.f, 1.f}}, {1, {-1.f, 0.f}}, {2, {1.f, 0.f}}, {3, {0.f, -1.f}}};
      const float a[2] = {0.f, 1.f}, b[2] = {0.f, 0.f}, c[2] = {0.3f, 0.6f};
      CHECK(near(blend_tree_weights(2, p2, a)[0], 1.f));                                            // on a point
      const std::vector<float> wb = blend_tree_weights(2, p2, b);
      CHECK(near(wb[0], 0.25f) && near(wb[1], 0.25f) && near(wb[2], 0.25f) && near(wb[3], 0.25f));  // the centre: all equal
      const std::vector<float> wc = blend_tree_weights(2, p2, c);
      CHECK(near(sum(wc), 1.f) && wc[0] > wc[2] && wc[2] > wc[1] && wc[3] < wc[2]);                 // nearer points count more
      CHECK(blend_tree_weights(1, {}, a).empty());
    }
    World w;
    Entity n0 = w.create(Transform{});
    Rig rig;
    rig.nodes = {n0};
    rig.rest.assign(1, Transform{});
    // 1D tree over speed: constant x 0 (idle), 10 (walk), 30 (run)
    AnimationController c(rig, {fixed("idle", 0.f), fixed("walk", 10.f), fixed("run", 30.f)});
    CHECK(c.add_blend_state("move", 1, "speed", "", {{0, {0.f, 0.f}}, {1, {1.f, 0.f}}, {2, {3.f, 0.f}}}) == 0);
    CHECK(c.add_blend_state("bad", 1, "speed", "", {}) == -1 && c.add_blend_state("bad", 1, "speed", "", {{7, {0.f, 0.f}}}) == -1 && c.add_blend_state("bad", 3, "s", "", {{0, {0.f, 0.f}}}) == -1);
    c.update(w, 0.1f);
    CHECK(near(w.get<Transform>(n0)->position[0], 0.f));
    c.set_float("speed", 0.5f);
    c.update(w, 0.1f);
    CHECK(near(w.get<Transform>(n0)->position[0], 5.f));
    c.set_float("speed", 2.f);
    c.update(w, 0.1f);
    CHECK(near(w.get<Transform>(n0)->position[0], 20.f));
    c.set_float("speed", 99.f);
    c.update(w, 0.1f);
    CHECK(near(w.get<Transform>(n0)->position[0], 30.f));

    // phase lock: a 1 s clip and a 2 s clip share a phase, so at speed 0.5 (equal weights) the state lasts 1.5 s and the blend of two ramps tracks the phase
    AnimationController pl(rig, {ramp("short", 10.f, 1.f), ramp("long", 20.f, 2.f)});
    pl.add_blend_state("m", 1, "s", "", {{0, {0.f, 0.f}}, {1, {1.f, 0.f}}});
    pl.set_float("s", 0.5f);
    pl.update(w, 0.f);
    CHECK(near(w.get<Transform>(n0)->position[0], 0.f));
    pl.update(w, 0.75f);                       // half of the 1.5 s duration: phase 0.5 -> (5 + 10) / 2
    CHECK(near(w.get<Transform>(n0)->position[0], 7.5f) && near(pl.state_time(), 0.75f));
    pl.set_float("s", 1.f);                    // only the long clip now: the phase must not jump when the averaged length changes
    pl.update(w, 0.f);
    CHECK(near(w.get<Transform>(n0)->position[0], 10.f));   // phase 0.5 of the 20 m / 2 s ramp
    pl.update(w, 1.0f);                        // 1 s of a 2 s clip: phase 1.0 wraps to 0
    CHECK(near(w.get<Transform>(n0)->position[0], 0.f, 1e-3f) || near(w.get<Transform>(n0)->position[0], 20.f, 1e-3f));

    // 2D tree + transitions in and out of a blend state
    AnimationController d2(rig, {fixed("a", 1.f), fixed("b", 2.f), fixed("c", 3.f), fixed("other", 100.f)});
    d2.add_blend_state("walk", 2, "x", "z", {{0, {0.f, 1.f}}, {1, {-1.f, 0.f}}, {2, {1.f, 0.f}}});
    d2.add_state("other", 3);
    AnimTransition t;
    t.from = 0; t.to = 1; t.duration = 0.5f;
    t.conditions.push_back({"go", CondOp::IsTrue, 0.f});
    d2.add_transition(t);
    d2.set_float("z", 1.f);
    d2.update(w, 0.1f);
    CHECK(near(w.get<Transform>(n0)->position[0], 1.f));
    d2.set_float("go", 1.f);
    d2.update(w, 0.1f);                        // fade starts
    d2.update(w, 0.25f);                       // halfway: (1 + 100) / 2
    CHECK(near(w.get<Transform>(n0)->position[0], 50.5f));
    d2.update(w, 0.3f);
    CHECK(d2.current_state() == 1 && near(w.get<Transform>(n0)->position[0], 100.f));

    // JSON
    AnimationController jg(rig, {fixed("idle", 0.f), fixed("walk", 10.f), fixed("run", 30.f)});
    load_animation_graph(jg, R"({"parameters":{"speed":2},"states":[
      {"name":"move","blend":{"param":"speed","points":[{"clip":"idle","at":0},{"clip":"walk","at":1},{"clip":2,"at":3}]},"speed":1.5},
      {"name":"free","blend":{"params":["x","z"],"points":[{"clip":0,"at":[0,0]},{"clip":1,"at":[1,0]}]},"loop":false}],"default":"move"})");
    CHECK(jg.state_count() == 2 && jg.state(0).blend_dims == 1 && jg.state(0).blend.size() == 3 && jg.state(0).speed == 1.5f && jg.state(1).blend_dims == 2 && !jg.state(1).loop);
    jg.update(w, 0.1f);
    CHECK(near(w.get<Transform>(n0)->position[0], 20.f));
    auto rejects = [&](const char* text) {
      AnimationController b(rig, {fixed("idle", 0.f), fixed("walk", 10.f)});
      try { load_animation_graph(b, text); } catch (const std::runtime_error&) { return true; }
      return false;
    };
    CHECK(rejects(R"({"states":[{"name":"a","blend":{"points":[{"clip":0,"at":0}]}}]})"));                                    // no parameter
    CHECK(rejects(R"({"states":[{"name":"a","blend":{"param":"p","points":[]}}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","blend":{"param":"p","points":[{"clip":"nope","at":0}]}}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","blend":{"param":"p","points":[{"clip":0}]}}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","blend":{"params":["x","y"],"points":[{"clip":0,"at":1}]}}]})"));                // 2D needs [x, y]
    CHECK(rejects(R"({"states":[{"name":"a","blend":{"params":[1,2],"points":[{"clip":0,"at":[0,0]}]}}]})"));
    CHECK(rejects(R"({"states":[{"name":"a","blend":"x"}]})"));
  }
  std::puts("animation ok");
  return 0;
}
