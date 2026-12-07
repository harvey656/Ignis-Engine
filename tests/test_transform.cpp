#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

#include "check.h"
#include "scene/fly_camera.h"
#include "scene/transform.h"
using namespace ignis;

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) < eps; }
static bool mat_near(const Mat4& a, const Mat4& b, float eps = 1e-4f) {
  for (int i = 0; i < 16; ++i) if (!near(a.m[i], b.m[i], eps)) return false;
  return true;
}
static Transform rot_z(float angle, float x = 0, float y = 0, float z = 0) {
  Transform t;
  t.rotation[2] = std::sin(angle / 2); t.rotation[3] = std::cos(angle / 2);
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  return t;
}

int main() {
  // ---- math ----
  {
    Transform t = rot_z(1.5707963f, 1, 2, 3);
    t.scale[0] = 2; t.scale[1] = 3; t.scale[2] = 4;
    Mat4 m = compose(t);
    // +X axis scaled by 2 and rotated 90deg about Z -> (0,2,0)
    CHECK(near(m.at(0, 0), 0) && near(m.at(1, 0), 2) && near(m.at(2, 0), 0));
    CHECK(near(m.at(0, 3), 1) && near(m.at(1, 3), 2) && near(m.at(2, 3), 3));
    CHECK(mat_near(m * affine_inverse(m), Mat4{}));
    Transform d = decompose(m);
    CHECK(mat_near(compose(d), m));
    Transform mirrored; mirrored.scale[0] = -1;
    CHECK(mat_near(compose(decompose(compose(mirrored))), compose(mirrored)));
    // random round trips
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1, 1);
    for (int i = 0; i < 500; ++i) {
      Transform r;
      for (float& v : r.rotation) v = u(rng);
      if (r.rotation[0] == 0 && r.rotation[1] == 0 && r.rotation[2] == 0 && r.rotation[3] == 0) r.rotation[3] = 1;
      for (float& v : r.position) v = u(rng) * 10;
      for (float& v : r.scale) v = 0.2f + std::fabs(u(rng)) * 3;
      Mat4 rm = compose(r);
      CHECK(mat_near(compose(decompose(rm)), rm, 1e-3f));
      CHECK(mat_near(rm * affine_inverse(rm), Mat4{}, 1e-3f));
    }
    Transform zero; zero.rotation[0] = zero.rotation[1] = zero.rotation[2] = zero.rotation[3] = 0;
    CHECK(mat_near(compose(zero), Mat4{}));  // zero quaternion degrades to identity, no NaN
    Mat4 singular; for (float& v : singular.m) v = 0;
    CHECK(mat_near(affine_inverse(singular), Mat4{}));
  }
  // ---- general inverse (also for projections) ----
  {
    Mat4 p = perspective(1.f, 1.5f, 0.1f, 100.f), pi;
    CHECK(invert(p, &pi) && mat_near(p * pi, Mat4{}, 1e-3f));
    Transform t = rot_z(0.7f, 1, 2, 3); t.scale[1] = 2.5f;
    Mat4 m = compose(t), mi;
    CHECK(invert(m, &mi) && mat_near(mi, affine_inverse(m), 1e-4f));
    Mat4 singular; for (float& v : singular.m) v = 0;
    Mat4 untouched; untouched.m[0] = 42;
    CHECK(!invert(singular, &untouched) && untouched.m[0] == 42);
  }
  // ---- projections: near -> depth 0, far -> depth 1, -Z forward ----
  {
    Mat4 p = perspective(1.0f, 2.f, 0.5f, 50.f);
    auto clip = [&](float z) { float zc = p.at(2, 2) * z + p.at(2, 3), wc = p.at(3, 2) * z; return zc / wc; };
    CHECK(near(clip(-0.5f), 0) && near(clip(-50.f), 1, 1e-3f));
    CHECK(near(p.at(1, 1), 1.f / std::tan(0.5f)) && near(p.at(0, 0), p.at(1, 1) / 2.f));
    Mat4 o = orthographic(10, 1.5f, 1, 11);
    CHECK(near(o.at(2, 2) * -1 + o.at(2, 3), 0) && near(o.at(2, 2) * -11 + o.at(2, 3), 1));
    CHECK(near(o.at(1, 1), 0.2f) && near(o.at(0, 0), 2.f / 15.f));
    Camera c; c.projection = uint32_t(Projection::Orthographic); c.ortho_height = 10; c.near_plane = 1; c.far_plane = 11;
    CHECK(mat_near(projection_matrix(c, 1.5f), o));
    // view matrix of a camera at (0,0,5): world origin ends up at z=-5
    WorldMatrix cw; cw.m = compose([] { Transform t; t.position[2] = 5; return t; }());
    Mat4 v = view_matrix(cw);
    CHECK(near(v.at(2, 3), -5));
  }

  World w;
  SceneSchema schema;
  register_core_components(w, schema);
  JobSystem jobs(4);

  // ---- hierarchy, children created before their parents ----
  {
    Entity c = w.create(rot_z(0, 1, 0, 0));            // child local (1,0,0)
    Entity gc = w.create(Transform{});                  // grandchild
    Entity root = w.create(rot_z(1.5707963f, 10, 0, 0));
    w.add(c, Parent{root});
    w.add(gc, Parent{c});
    w.get<Transform>(gc)->position[0] = 1;
    PropagateStats st = propagate_transforms(w);
    CHECK(st.entities == 3 && st.roots == 1 && st.max_depth == 2 && st.orphans == 0 && st.cycles == 0);
    const Mat4& mc = w.get<WorldMatrix>(c)->m;
    const Mat4& mg = w.get<WorldMatrix>(gc)->m;
    CHECK(near(mc.at(0, 3), 10) && near(mc.at(1, 3), 1));      // (1,0,0) rotated 90deg about Z = (0,1,0), + (10,0,0)
    CHECK(near(mg.at(0, 3), 10) && near(mg.at(1, 3), 2));       // c has no rotation of its own, so (1,0,0) is again rotated by the root: +(0,1,0)
    // edit the root and re-propagate: children follow
    w.get<Transform>(root)->position[0] = 20;
    propagate_transforms(w);
    CHECK(near(w.get<WorldMatrix>(c)->m.at(0, 3), 20));
    // reparent: remove Parent from c -> it becomes a root with its local transform
    w.remove<Parent>(c);
    st = propagate_transforms(w);
    CHECK(st.roots == 2 && near(w.get<WorldMatrix>(c)->m.at(0, 3), 1));
  }
  // ---- orphans, dead parents, self parent, cycles ----
  {
    World w2; SceneSchema s2; register_core_components(w2, s2);
    Entity a = w2.create(Transform{}), b = w2.create(Transform{}), c = w2.create(Transform{});
    w2.add(a, Parent{b}); w2.add(b, Parent{c}); w2.add(c, Parent{a});          // 3-cycle
    Entity self = w2.create(Transform{}); w2.add(self, Parent{self});            // self parent
    Entity dead = w2.create(Transform{}); Entity victim = w2.create(Transform{});
    w2.add(dead, Parent{victim}); w2.destroy(victim);                            // dead parent
    Entity nt = w2.create(); Entity child_of_untransformed = w2.create(Transform{});
    w2.add(child_of_untransformed, Parent{nt});                                  // parent has no Transform
    PropagateStats st = propagate_transforms(w2);
    CHECK(st.entities == 6 && st.cycles == 2 && st.orphans == 2);
    CHECK(st.roots >= 3);
    for (Entity e : {a, b, c, self, dead, child_of_untransformed}) {
      const Mat4& m = w2.get<WorldMatrix>(e)->m;
      for (float v : m.m) CHECK(std::isfinite(v));
    }
    // a recycled slot (new generation, and it has a Transform) must not be mistaken for the old parent
    Entity v2 = w2.create(Transform{}); Entity d2 = w2.create(Transform{});
    w2.add(d2, Parent{v2}); w2.destroy(v2);
    Entity reused = w2.create(Transform{});
    CHECK(reused.index == v2.index && reused.generation != v2.generation);
    st = propagate_transforms(w2);
    CHECK(st.orphans == 3);
  }
  // ---- parallel result equals serial on a big random forest ----
  {
    auto build = [](World& world, std::vector<Entity>& es) {
      std::mt19937 rng(99);
      std::uniform_real_distribution<float> u(-1, 1);
      for (int i = 0; i < 20000; ++i) {
        Transform t = rot_z(u(rng), u(rng), u(rng), u(rng));
        t.scale[0] = 1 + std::fabs(u(rng));
        es.push_back(world.create(t));
        if (i > 0 && rng() % 5) world.add(es.back(), Parent{es[rng() % size_t(i)]});
      }
    };
    World a, b; SceneSchema sa, sb; register_core_components(a, sa); register_core_components(b, sb);
    std::vector<Entity> ea, eb;
    build(a, ea); build(b, eb);
    PropagateStats s1 = propagate_transforms(a);
    PropagateStats s2 = propagate_transforms(b, &jobs);
    CHECK(s1.entities == 20000 && s1.max_depth == s2.max_depth && s1.roots == s2.roots);
    for (size_t i = 0; i < ea.size(); ++i) CHECK(mat_near(a.get<WorldMatrix>(ea[i])->m, b.get<WorldMatrix>(eb[i])->m, 1e-9f));
    std::printf("forest: %zu entities, depth %zu, roots %zu\n", s1.entities, s1.max_depth, s1.roots);
  }
  // ---- scene round trip through the schemas ----
  {
    World a; SceneSchema sa; register_core_components(a, sa);
    Entity r = a.create(rot_z(0.5f, 1, 2, 3));
    Entity k = a.create(Transform{}, MeshRenderer{4, kNoAsset});
    a.add(k, Parent{r});
    Camera cam; cam.fov_y = 0.7f; a.add(r, cam);
    std::string text = scene_to_string(a, sa);
    World b; SceneSchema sb; register_core_components(b, sb);
    auto es = scene_from_string(b, sb, text);
    CHECK(es.size() == 2);
    int cams = 0, kids = 0;
    for (Entity e : es) {
      if (b.has<Camera>(e)) { ++cams; CHECK(near(b.get<Camera>(e)->fov_y, 0.7f)); }
      if (b.has<Parent>(e)) { ++kids; CHECK(b.get<MeshRenderer>(e)->mesh == 4 && b.get<MeshRenderer>(e)->material == kNoAsset);
                              Entity p = b.get<Parent>(e)->entity; CHECK(b.alive(p) && b.has<Camera>(p) && near(b.get<Transform>(p)->position[2], 3)); }
    }
    CHECK(cams == 1 && kids == 1);
    // derived data is not serialized
    propagate_transforms(a);
    bool threw = false;
    try { scene_to_string(a, sa); } catch (const SceneError&) { threw = true; }
    CHECK(threw);
    SaveOptions so; so.allow_unschematized = true;
    CHECK(scene_to_string(a, sa, 2, so).find("WorldMatrix") == std::string::npos);
  }
  // ---- euler <-> quaternion ----
  {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1, 1);
    for (int i = 0; i < 500; ++i) {
      const float e[3] = {u(rng) * 1.5f, u(rng) * 3.1f, u(rng) * 3.1f};  // pitch within +-86 degrees
      float q[4], back[3], q2[4];
      euler_to_quat(e, q);
      quat_to_euler(q, back);
      euler_to_quat(back, q2);
      // same rotation (q and -q are the same orientation)
      const float dot = q[0] * q2[0] + q[1] * q2[1] + q[2] * q2[2] + q[3] * q2[3];
      CHECK(std::fabs(std::fabs(dot) - 1.f) < 1e-4f);
      CHECK(near(back[0], e[0], 1e-3f) && near(back[1], e[1], 1e-3f) && near(back[2], e[2], 1e-3f));
    }
    const float up[3] = {1.5707963f, 0.3f, 0.f};  // pitch at the pole still reproduces the orientation
    float q[4], back[3], q2[4];
    euler_to_quat(up, q); quat_to_euler(q, back); euler_to_quat(back, q2);
    CHECK(std::fabs(std::fabs(q[0] * q2[0] + q[1] * q2[1] + q[2] * q2[2] + q[3] * q2[3]) - 1.f) < 1e-3f);
  }
  // ---- Name round trip + string field errors ----
  {
    World a; SceneSchema sa; register_core_components(a, sa);
    Name n; std::snprintf(n.text, sizeof n.text, "Crate \"1\" \xC3\xA9");
    Entity e = a.create(n);
    World b; SceneSchema sb; register_core_components(b, sb);
    auto es = scene_from_string(b, sb, scene_to_string(a, sa));
    CHECK(es.size() == 1 && std::strcmp(b.get<Name>(es[0])->text, n.text) == 0);
    (void)e;
    std::string long_name(70, 'x');
    bool threw = false;
    try { scene_from_string(b, sb, R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Name":{"text":")" + long_name + R"("}}}]})"); }
    catch (const SceneError&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { scene_from_string(b, sb, R"({"format":"ignis-scene","version":1,"entities":[{"components":{"Name":{"text":5}}}]})"); }
    catch (const SceneError&) { threw = true; }
    CHECK(threw);
  }
  // ---- fly camera: the transform's -Z axis is the controller's forward vector, moves follow the view ----
  {
    FlyCamera fc;
    fc.position[0] = 1; fc.position[1] = 2; fc.position[2] = 3;
    FlyCameraInput in;
    in.look_dx = -200; in.look_dy = -100;   // turn left and look up
    fc.apply(0.f, in);
    CHECK(near(fc.yaw, 0.5f) && near(fc.pitch, 0.25f));
    Mat4 m = compose(fc.transform());
    float f[3];
    fc.forward_vector(f);
    CHECK(near(-m.at(0, 2), f[0]) && near(-m.at(1, 2), f[1]) && near(-m.at(2, 2), f[2]));
    float r[3];
    fc.right_vector(r);
    CHECK(near(m.at(0, 0), r[0]) && near(m.at(1, 0), r[1]) && near(m.at(2, 0), r[2]));
    // forward motion advances along the view direction; fast multiplies speed; vertical is world-up
    FlyCamera g;
    FlyCameraInput walk; walk.forward = 1;
    g.apply(0.5f, walk);
    CHECK(near(g.position[2], 8 - 2) && near(g.position[1], 2));
    walk.fast = true;
    g.apply(0.25f, walk);
    CHECK(near(g.position[2], 8 - 2 - 4));
    FlyCameraInput rise; rise.up = 1; g.apply(1.f, rise);
    CHECK(near(g.position[1], 6));
    FlyCameraInput strafe; strafe.right = 1; g.yaw = 1.5707963f; g.apply(1.f, strafe);  // facing -X: right is -Z... (cos, 0, -sin)
    CHECK(near(g.position[0], 0 + std::cos(1.5707963f) * 4) && near(g.position[2], 2 - 4));
    // pitch is clamped, look_at points the camera at the target
    FlyCameraInput up; up.look_dy = -1e6f; g.apply(0.f, up);
    CHECK(g.pitch < 1.5708f && g.pitch > 1.55f);
    FlyCamera h; h.position[0] = 0; h.position[1] = 0; h.position[2] = 0;
    const float target[3] = {0, 0, -10};
    h.look_at(target);
    CHECK(near(h.yaw, 0) && near(h.pitch, 0));
    const float target2[3] = {-5, 5, 0};
    h.look_at(target2);
    float hf[3]; h.forward_vector(hf);
    const float len = std::sqrt(50.f);
    CHECK(near(hf[0], -5 / len) && near(hf[1], 5 / len) && near(hf[2], 0));
  }
  std::puts("transform OK");
}
