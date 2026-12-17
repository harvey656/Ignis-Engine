// MeshCollider (physics/physics.h) and MeshColliderSystem (physics/mesh_collider.h): collision built from render meshes, and the import setting.
#include <cmath>
#include <cstdio>

#include "asset/import_settings.h"
#include "asset/instantiate.h"
#include "physics/mesh_collider.h"
#include "physics/physics.h"
#include "render/scene_assets.h"
#include "scene/scene.h"
#include "scene/transform.h"

using namespace ignis;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

Transform at(float x, float y, float z) {
  Transform t;
  t.position[0] = x; t.position[1] = y; t.position[2] = z;
  return t;
}

float ray_down(World& w, PhysicsWorld& p, float x, float z) {
  const float o[3] = {x, 50.f, z}, d[3] = {0, -1, 0};
  RayHit h;
  if (!p.raycast(w, o, d, 100.f, &h)) return -1e9f;
  return 50.f - h.distance;
}

size_t count_proxies(World& w) {
  size_t n = 0;
  w.each<MeshColliderProxy>([&](Entity, MeshColliderProxy&) { ++n; });
  return n;
}

}  // namespace

int main() {
  SceneAssets assets;
  assets.materials.push_back(MaterialData{});
  const uint32_t box = uint32_t(assets.meshes.size());
  assets.meshes.push_back(make_box_mesh(1.f, 0.5f, 2.f, 0));
  const uint32_t sphere = uint32_t(assets.meshes.size());
  assets.meshes.push_back(make_sphere_mesh(0.5f, 16, 0));
  const uint32_t plane = uint32_t(assets.meshes.size());
  assets.meshes.push_back(make_plane_mesh(40.f, 40.f, 1.f, 0));

  // ---- every kind on a static child node: placed through a proxy at the node's world matrix ----
  for (uint32_t kind = 0; kind < 4; ++kind) {
    World w;
    SceneSchema schema;
    register_core_components(w, schema);
    PhysicsWorld physics;
    MeshColliderSystem sys;
    const Entity parent = w.create(at(0, 2, 0));
    const Entity child = w.create(at(5, 0, 0), Parent{parent}, MeshRenderer{box, kNoAsset});
    MeshCollider mc;
    mc.kind = kind;
    w.add(child, mc);
    propagate_transforms(w);
    sys.update(w, assets, physics);
    CHECK(sys.stats().colliders == 1 && sys.stats().proxies == 1 && sys.stats().failed == 0);
    CHECK(count_proxies(w) == 1);
    CHECK(w.get<Collider>(child) == nullptr);   // the child itself stays without a Collider
    const float top = ray_down(w, physics, 5.f, 1.f);
    std::printf("kind %u: top %.3f (want 2.5)\n", kind, double(top));
    CHECK(std::fabs(top - 2.5f) < (kind == 2 ? 0.2f : 0.01f));   // decomposition is voxel accurate
    CHECK(ray_down(w, physics, 0.f, 0.f) < -1e8f);                 // nothing at the parent's origin
    // the node moves: the proxy follows
    w.get<Transform>(parent)->position[1] = 4.f;
    propagate_transforms(w);
    sys.update(w, assets, physics);
    physics.step(w, 1.f / 60.f);
    CHECK(std::fabs(ray_down(w, physics, 5.f, 1.f) - 4.5f) < (kind == 2 ? 0.2f : 0.01f));
    const uint32_t shapes = sys.stats().shapes;
    sys.update(w, assets, physics);
    CHECK(sys.stats().shapes == shapes);   // cached
    // removing the component removes the proxy
    w.remove<MeshCollider>(child);
    sys.update(w, assets, physics);
    CHECK(count_proxies(w) == 0 && sys.stats().colliders == 0);
  }

  // ---- dynamic: a hull from a sphere mesh falls onto a static triangle-mesh floor ----
  {
    World w;
    SceneSchema schema;
    register_core_components(w, schema);
    PhysicsWorld physics;
    MeshColliderSystem sys;
    const Entity floor = w.create(at(0, 0, 0), MeshRenderer{plane, kNoAsset});
    MeshCollider fm;
    fm.kind = uint32_t(MeshColliderKind::Mesh);
    w.add(floor, fm);
    const Entity ball = w.create(at(0, 3, 0), MeshRenderer{sphere, kNoAsset}, RigidBody{});
    w.add(ball, MeshCollider{});   // Hull
    // a triangle mesh asked for on a dynamic body becomes a decomposition
    const Entity rock = w.create(at(3, 3, 0), MeshRenderer{box, kNoAsset}, RigidBody{});
    MeshCollider rm;
    rm.kind = uint32_t(MeshColliderKind::Mesh);
    rm.max_hulls = 2;
    w.add(rock, rm);
    // no mesh to build from
    const Entity empty = w.create(at(-3, 3, 0));
    w.add(empty, MeshCollider{});
    propagate_transforms(w);
    for (int i = 0; i < 240; ++i) {
      sys.update(w, assets, physics);
      physics.step(w, 1.f / 60.f);
    }
    CHECK(sys.stats().colliders == 3 && sys.stats().failed == 1 && sys.stats().proxies == 0);
    CHECK(w.get<Collider>(ball) && w.get<Collider>(ball)->shape == uint32_t(ColliderShape::Hull));
    CHECK(w.get<Collider>(rock) && w.get<Collider>(rock)->shape == uint32_t(ColliderShape::Compound));
    CHECK(w.get<Collider>(floor) && w.get<Collider>(floor)->shape == uint32_t(ColliderShape::Mesh));
    const float by = w.get<Transform>(ball)->position[1], ry = w.get<Transform>(rock)->position[1];
    std::printf("ball rests at %.3f (want 0.5), box at %.3f (want 0.5), %u hull parts\n", double(by), double(ry), sys.stats().hull_parts);
    CHECK(std::fabs(by - 0.5f) < 0.05f);
    CHECK(std::fabs(ry - 0.5f) < 0.2f);   // voxel-accurate decomposition (voxels of 4 m / 26)
    // a new physics world: everything is rebuilt for it
    PhysicsWorld other;
    sys.update(w, assets, other);
    CHECK(sys.stats().colliders == 3);
    sys.reset(&w);
    CHECK(count_proxies(w) == 0);
  }

  // ---- import setting -> MeshCollider on instantiated mesh nodes ----
  {
    ImportSettings s;
    s.collision = ImportSettings::Collision::Decomposed;
    s.collision_hulls = 5;
    ImportSettings r;
    CHECK(import_settings_from_json(import_settings_to_json(s), &r) && r == s);
    std::string err;
    CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"collision":"sphere"})", &r, &err));
    CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"collision_hulls":0})", &r, &err));
    CHECK(import_settings_from_json(R"({"format":"ignis-import","version":1,"collision":"mesh"})", &r, &err) && r.collision == ImportSettings::Collision::Mesh);
    CHECK(mesh_collider_kind(r) == int(MeshColliderKind::Mesh));
    CHECK(mesh_collider_kind(ImportSettings{}) == -1);

    gltf::Asset a;
    a.meshes.resize(1);
    gltf::Primitive p;
    p.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    p.indices = {0, 1, 2};
    a.meshes[0].primitives.push_back(p);
    a.nodes.resize(2);
    a.nodes[0].children = {1};
    a.nodes[1].parent = 0;
    a.nodes[1].mesh = 0;
    a.scenes.push_back({"", {0}});
    World w;
    SceneSchema schema;
    register_core_components(w, schema);
    InstantiateOptions io;
    io.mesh_collider = mesh_collider_kind(s);
    io.collider_hulls = s.collision_hulls;
    const auto ents = instantiate(w, a, -1, io);
    CHECK(ents.size() == 2 && !w.get<MeshCollider>(ents[0]) && w.get<MeshCollider>(ents[1]));
    if (ents.size() == 2 && w.get<MeshCollider>(ents[1])) {
      CHECK(w.get<MeshCollider>(ents[1])->kind == uint32_t(MeshColliderKind::Decomposed) && w.get<MeshCollider>(ents[1])->max_hulls == 5);
    }
    // saved with the scene
    const std::string json = scene_to_string(w, schema);
    CHECK(json.find("\"MeshCollider\"") != std::string::npos);
  }
  std::printf("%s\n", failures ? "mesh_collider FAILED" : "mesh_collider ok");
  return failures ? 1 : 0;
}
