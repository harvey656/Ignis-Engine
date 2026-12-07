#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "editor/document.h"
#include "editor/picking.h"
using namespace ignis;
using namespace ignis::editor;

static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) < e; }

// A component with an Entity-valued field, to test that references survive delete/undo.
struct Link { Entity target; };

int main() {
  const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "ignis_editor_test";
  std::filesystem::create_directories(tmp);

  Document d;
  const ComponentId link = d.schema.add<Link>(d.world, "Link", {{"target", FieldType::Entity, 0}});

  // ---- create / undo / redo ------------------------------------------------------------------------------------------------
  CHECK(!d.dirty() && !d.can_undo());
  uint64_t a = d.create_entity("A");
  CHECK(a != 0 && d.exists(a) && d.name_of(a) == "A" && d.dirty() && d.can_undo());
  d.undo();
  CHECK(!d.exists(a) && !d.dirty() && d.can_redo());
  d.redo();
  CHECK(d.exists(a) && d.name_of(a) == "A" && d.dirty());
  uint64_t b = d.create_mesh_entity("B", Document::kBuiltinCube, a);
  CHECK(d.parent_of(b) == a);
  d.create_camera_entity("Cam");
  CHECK(d.world.has<Camera>(d.find(d.all_uids().back())));

  // ---- delete with children + external references --------------------------------------------------------------------------------
  uint64_t c = d.create_entity("C", b);                 // a -> b -> c
  uint64_t other = d.create_entity("Other");
  d.world.add(d.find(other), Link{d.find(c)});          // external reference into the subtree
  const size_t before_count = d.world.entity_count();
  d.destroy({b});
  CHECK(!d.exists(b) && !d.exists(c) && d.exists(a) && d.exists(other));
  CHECK(!d.world.get<Link>(d.find(other))->target.valid());
  d.undo();
  CHECK(d.world.entity_count() == before_count && d.exists(b) && d.exists(c));
  CHECK(d.parent_of(c) == b && d.parent_of(b) == a);
  CHECK(d.world.get<Link>(d.find(other))->target == d.find(c));  // reference restored to the *recreated* entity
  d.redo();
  CHECK(!d.exists(c) && !d.world.get<Link>(d.find(other))->target.valid());
  d.undo();

  // ---- reparent: cycle prevention, keep_world ------------------------------------------------------------------------------------
  std::string why;
  CHECK(!d.reparent(a, c, true, &why) && !why.empty());   // under own descendant
  CHECK(!d.reparent(a, a));
  Transform ta; ta.position[0] = 10; ta.scale[0] = ta.scale[1] = ta.scale[2] = 2;
  uint64_t p1 = d.create_entity("P1", 0, &ta);
  Transform tc; tc.position[0] = 1;
  uint64_t kid = d.create_entity("Kid", 0, &tc);
  d.update();
  const float wx = d.world.get<WorldMatrix>(d.find(kid))->m.at(0, 3);
  CHECK(d.reparent(kid, p1, true));
  d.update();
  CHECK(d.parent_of(kid) == p1 && near(d.world.get<WorldMatrix>(d.find(kid))->m.at(0, 3), wx));  // world position preserved
  CHECK(near(d.world.get<Transform>(d.find(kid))->position[0], (wx - 10) / 2));
  d.undo();
  CHECK(d.parent_of(kid) == 0 && near(d.world.get<Transform>(d.find(kid))->position[0], 1));
  CHECK(d.reparent(kid, p1, false));
  CHECK(near(d.world.get<Transform>(d.find(kid))->position[0], 1));
  CHECK(d.reparent(kid, 0, true) && d.parent_of(kid) == 0);

  // ---- duplicate subtree ---------------------------------------------------------------------------------------------------------
  const size_t n0 = d.world.entity_count();
  auto dup = d.duplicate({a, b});  // b is under a: only a is a root
  CHECK(dup.size() == 1 && d.world.entity_count() == n0 + 3);
  CHECK(d.name_of(dup[0]) == "A Copy" && d.parent_of(dup[0]) == 0);
  {
    auto h = d.hierarchy();
    CHECK(h.kids(dup[0]).size() == 1);
    uint64_t nb = h.kids(dup[0])[0];
    CHECK(nb != b && d.name_of(nb) == "B" && h.kids(nb).size() == 1 && d.parent_of(nb) == dup[0]);
    CHECK(d.world.get<MeshRenderer>(d.find(nb))->mesh == Document::kBuiltinCube);
  }
  d.undo();
  CHECK(d.world.entity_count() == n0);

  // ---- edit sessions ---------------------------------------------------------------------------------------------------------------
  const size_t depth = d.undo_depth();
  d.begin_edit("Drag");
  for (int i = 1; i <= 5; ++i) {
    Transform t = *d.world.get<Transform>(d.find(a));
    t.position[0] = float(i);
    CHECK(d.set_component(a, d.core.transform, &t));
  }
  CHECK(!d.can_undo());  // not while editing
  d.end_edit();
  CHECK(d.undo_depth() == depth + 1 && d.undo_label() == "Drag");
  d.undo();
  CHECK(near(d.world.get<Transform>(d.find(a))->position[0], 0));
  d.redo();
  CHECK(near(d.world.get<Transform>(d.find(a))->position[0], 5));
  d.begin_edit("Noop");  // writes that restore the original leave no history
  Transform same = *d.world.get<Transform>(d.find(a));
  Transform moved = same; moved.position[1] = 3;
  d.set_component(a, d.core.transform, &moved);
  d.set_component(a, d.core.transform, &same);
  d.end_edit();
  CHECK(d.undo_depth() == depth + 1);
  CHECK(!d.set_component(a, d.core.transform, &same));  // unchanged: no-op

  // components add/remove
  CHECK(!d.remove_component(a, d.core.transform) && !d.remove_component(a, d.uid_comp));
  CHECK(d.add_component(a, d.core.camera) && d.world.has<Camera>(d.find(a)));
  d.undo();
  CHECK(!d.world.has<Camera>(d.find(a)));
  d.redo();
  CHECK(d.remove_component(a, d.core.camera) && !d.world.has<Camera>(d.find(a)));
  d.undo();
  CHECK(d.world.has<Camera>(d.find(a)) && d.world.get<Camera>(d.find(a))->near_plane > 0);

  // ---- dirty tracking ----------------------------------------------------------------------------------------------------------------
  CHECK(d.dirty());
  const std::string proj = (tmp / "p.ignis").string();
  std::string err;
  CHECK(d.save_project(proj, &err));
  CHECK(!d.dirty());
  d.undo();
  CHECK(d.dirty());
  d.redo();
  CHECK(!d.dirty());

  // ---- lights + environment survive a project round trip ------------------------------------------------------------------------
  const uint64_t sunuid = d.create_light_entity("Sun", LightType::Directional);
  const uint64_t lampuid = d.create_light_entity("Lamp", LightType::Point);
  CHECK(d.world.get<Light>(d.find(sunuid))->type == 0 && d.world.get<Light>(d.find(lampuid))->type == 1);
  d.world.get<Light>(d.find(lampuid))->color[2] = 0.25f;
  d.environment.intensity = 2.5f;
  d.environment.sky_top[1] = 0.75f;
  d.environment.implicit_sun = false;
  d.environment_changed();
  {
    std::string herr;
    CHECK(!d.set_environment_map((tmp / "missing.hdr").string(), &herr) && !herr.empty() && d.environment.map == nullptr);
    CHECK(d.set_environment_map(std::string(IGNIS_SAMPLE_ASSETS) + "/sky.hdr", &herr));
    CHECK(d.environment.map != nullptr && d.environment.map->mips() >= 5 && d.environment.draw_background && !d.environment_map_path().empty());
    d.environment.rotation = 0.5f;
    d.environment_changed();
  }

  // ---- project round trip incl. glTF import -------------------------------------------------------------------------------------------
  uint64_t imp = d.import_gltf(std::string(IGNIS_SAMPLE_ASSETS) + "/checker_cubes.gltf", 0, &err);
  CHECK(imp != 0);
  CHECK(d.imported().size() == 1 && d.assets.meshes.size() > Document::kBuiltinMeshCount);
  CHECK(d.dirty() && d.can_undo());
  const size_t with_import = d.world.entity_count();
  d.undo();
  CHECK(!d.exists(imp));
  d.redo();
  CHECK(d.exists(imp) && d.world.entity_count() == with_import);
  d.update();
  CHECK(d.save_project(proj, &err));

  const size_t meshes = d.assets.meshes.size();
  Document e;
  e.schema.add<Link>(e.world, "Link", {{"target", FieldType::Entity, 0}});
  if (!e.load_project(proj, &err)) std::fprintf(stderr, "load: %s\n", err.c_str());
  CHECK(e.load_project(proj, &err));
  CHECK(e.world.entity_count() == with_import && e.assets.meshes.size() == meshes && !e.dirty() && !e.can_undo());
  CHECK(e.name_of(a) == "A" && e.parent_of(b) == a && e.exists(imp) && e.name_of(imp) == "checker_cubes");
  CHECK(e.world.get<Link>(e.find(other))->target == e.find(c));
  CHECK(e.imported().size() == 1 && e.imported()[0].mesh_base == Document::kBuiltinMeshCount);
  CHECK(e.world.has<Light>(e.find(sunuid)) && e.world.get<Light>(e.find(lampuid))->color[2] == 0.25f);
  CHECK(e.environment.intensity == 2.5f && e.environment.sky_top[1] == 0.75f && !e.environment.implicit_sun);
  CHECK(e.environment.map != nullptr && e.environment.map->mips() == d.environment.map->mips() && e.environment.rotation == 0.5f);
  CHECK(e.environment.draw_background && e.environment_map_path() == d.environment_map_path());
  e.clear_environment_map();
  CHECK(e.environment.map == nullptr && e.environment_map_path().empty() && e.dirty());
  // uids keep counting past the loaded ones
  uint64_t fresh = e.create_entity("Fresh");
  for (uint64_t u : e.all_uids()) CHECK(u == fresh || u < fresh);

  // failed load leaves the document intact
  const size_t cnt = e.world.entity_count();
  { std::ofstream bad(tmp / "bad.ignis"); bad << "{\"format\":\"ignis-project\",\"version\":1,\"scene\":{\"format\":\"ignis-scene\",\"version\":1,\"entities\":[{\"components\":{\"Nope\":{}}}]}}"; }
  CHECK(!e.load_project((tmp / "bad.ignis").string(), &err) && !err.empty());
  CHECK(e.world.entity_count() == cnt && e.exists(fresh) && e.can_undo());
  CHECK(!e.load_project((tmp / "missing.ignis").string(), &err));
  { std::ofstream bad(tmp / "bad2.ignis"); bad << "{\"format\":\"ignis-project\",\"version\":1,\"assets\":[{\"type\":\"gltf\",\"path\":\"nope.gltf\"}]}"; }
  CHECK(!e.load_project((tmp / "bad2.ignis").string(), &err));
  CHECK(e.world.entity_count() == cnt);

  // uid normalisation: duplicate and missing uids are repaired
  {
    std::ofstream f(tmp / "dup.ignis");
    f << R"({"format":"ignis-project","version":1,"scene":{"format":"ignis-scene","version":1,"entities":[
      {"components":{"Uid":{"value":7},"Name":{"text":"x"}}},
      {"components":{"Uid":{"value":7}}},
      {"components":{"Transform":{}}},
      {"components":{"Uid":{"value":0},"MeshRenderer":{"mesh":99}}}]}})";
  }
  Document g;
  CHECK(g.load_project((tmp / "dup.ignis").string(), &err));
  CHECK(g.world.entity_count() == 4 && g.all_uids().size() == 4 && !g.exists(0));
  CHECK(!g.warnings().empty());
  for (uint64_t u : g.all_uids()) CHECK(g.world.has<Transform>(g.find(u)) && g.world.has_raw(g.find(u), g.core.name));

  // ---- clipboard: copy / paste within and across documents ------------------------------------------------------------------------
  {
    Document src;
    const ComponentId slink = src.schema.add<Link>(src.world, "Link", {{"target", FieldType::Entity, 0}});
    Transform tr; tr.position[0] = 4;
    uint64_t root = src.create_mesh_entity("Root", Document::kBuiltinSphere, 0, &tr);
    uint64_t kid = src.create_entity("Kid", root);
    uint64_t outside = src.create_entity("Outside");
    src.world.add(src.find(kid), Link{src.find(root)});     // inside the copied set: remapped
    src.world.add(src.find(root), Link{src.find(outside)}); // outside the copied set
    (void)slink;
    const std::string text = src.copy_text({root});
    // same document: a second copy next to the original, one undo step, external reference kept
    const size_t n0 = src.world.entity_count();
    std::string perr;
    auto made = src.paste_text(text, 0, &perr);
    CHECK(made.size() == 1 && src.world.entity_count() == n0 + 2 && src.name_of(made[0]) == "Root");
    CHECK(near(src.world.get<Transform>(src.find(made[0]))->position[0], 4.f));
    const uint64_t kid2 = src.hierarchy().kids(made[0]).at(0);
    CHECK(src.name_of(kid2) == "Kid" && src.world.get<Link>(src.find(kid2))->target == src.find(made[0]));
    CHECK(src.world.get<Link>(src.find(made[0]))->target == src.find(outside));
    src.undo();
    CHECK(src.world.entity_count() == n0 && src.can_redo());
    // under a parent
    made = src.paste_text(text, outside);
    CHECK(made.size() == 1 && src.parent_of(made[0]) == outside);
    // another document: meshes are matched by name, outside references are dropped, built-in meshes keep their index
    Document dst;
    dst.schema.add<Link>(dst.world, "Link", {{"target", FieldType::Entity, 0}});
    made = dst.paste_text(text, 0, &perr);
    CHECK(made.size() == 1 && dst.world.entity_count() == 2);
    CHECK(dst.world.get<MeshRenderer>(dst.find(made[0]))->mesh == Document::kBuiltinSphere);
    CHECK(!dst.world.get<Link>(dst.find(made[0]))->target.valid());
    CHECK(dst.world.get<Link>(dst.find(dst.hierarchy().kids(made[0]).at(0)))->target == dst.find(made[0]));
    // junk is rejected without touching the document
    CHECK(dst.paste_text("not json", 0, &perr).empty() && !perr.empty() && dst.world.entity_count() == 2);
    CHECK(dst.paste_text("{\"format\":\"other\"}", 0).empty());
  }

  // ---- picking ---------------------------------------------------------------------------------------------------------------------------
  Document k;
  Transform tcube; tcube.position[2] = -5;
  uint64_t cube = k.create_mesh_entity("Cube", Document::kBuiltinCube, 0, &tcube);
  Transform tfar; tfar.position[2] = -9;
  uint64_t far_cube = k.create_mesh_entity("Far", Document::kBuiltinCube, 0, &tfar);
  Transform tempty; tempty.position[0] = 3; tempty.position[2] = -5;
  uint64_t empty = k.create_entity("Empty", 0, &tempty);
  k.update();
  Mat4 view;  // camera at origin looking -Z
  Mat4 pm = perspective(1.0f, 1.0f, 0.1f, 100.f);
  Ray ray;
  CHECK(ray_from_viewport(view, pm, 0.5f, 0.5f, &ray));
  CHECK(near(ray.dir[2], -1, 1e-3f) && near(ray.origin[2], -0.1f, 1e-3f));
  PickHit h = pick(k, ray);
  CHECK(h.uid == cube && near(h.distance, 4.4f, 0.05f));  // hits the front face at z=-4.5
  CHECK(ray_from_viewport(view, pm, 0.f, 0.5f, &ray));          // left edge: misses everything
  CHECK(pick(k, ray).uid == 0);
  // aim at the empty: its centre in NDC x = 3/(5*tan(0.5))
  const float ndc = 3.f / (5.f * std::tan(0.5f));
  CHECK(ray_from_viewport(view, pm, ndc * 0.5f + 0.5f, 0.5f, &ray));
  CHECK(pick(k, ray).uid == empty);
  (void)far_cube;
  std::filesystem::remove_all(tmp);
  std::printf("editor OK\n");
  return 0;
}
