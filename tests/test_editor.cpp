#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "check.h"
#include "editor/animation_preview.h"
#include "editor/document.h"
#include "editor/physics_gizmos.h"
#include "editor/picking.h"
#include "editor/audio_preview.h"
#include "editor/simulation.h"
#include "editor/vfx_preview.h"
#include "script/script_host.h"
#include "script_graph/graph_component.h"
#include "physics/physics.h"
using namespace ignis;
using namespace ignis::editor;

static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) < e; }

// A component with an Entity-valued field, to test that references survive delete/undo.
struct Link { Entity target; };

int main() {
  const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "ignis_editor_test";
  std::filesystem::create_directories(tmp);

  Document d;
  d.schema.add<Link>(d.world, "Link", {{"target", FieldType::Entity, 0}});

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


  // ---- prefabs ---------------------------------------------------------------------------------------------------------------------------
  {
    Document pd;
    const ComponentId plink = pd.schema.add<Link>(pd.world, "Link", {{"target", FieldType::Entity, 0}});
    auto kid_named = [&](uint64_t under, const char* n) -> uint64_t {
      const Hierarchy hh = pd.hierarchy();
      for (uint64_t u : hh.kids(under)) if (pd.name_of(u) == n) return u;
      return 0;
    };
    auto pos_y = [&](uint64_t u) { return pd.world.get<Transform>(pd.find(u))->position[1]; };
    auto set_y = [&](uint64_t u, float y) {
      Transform t = *pd.world.get<Transform>(pd.find(u));
      t.position[1] = y;
      return pd.set_component(u, pd.core.transform, &t);
    };
    auto intensity = [&](uint64_t u) { return pd.world.get<Light>(pd.find(u))->intensity; };
    auto set_intensity = [&](uint64_t u, float v) {
      Light l = *pd.world.get<Light>(pd.find(u));
      l.intensity = v;
      return pd.set_component(u, pd.core.light, &l);
    };
    const std::string lamp_path = (tmp / "lamp.prefab.json").string();

    uint64_t lamp = pd.create_entity("Lamp");
    pd.create_mesh_entity("Shade", Document::kBuiltinSphere, lamp);
    pd.create_light_entity("Bulb", LightType::Point, lamp);
    std::string perr;
    CHECK(pd.make_prefab(lamp, lamp_path, &perr));
    CHECK(pd.is_prefab_root(lamp));
    CHECK(pd.instance_of(lamp) == lamp);
    CHECK(kid_named(lamp, "Shade") != 0);
    CHECK(pd.instance_of(kid_named(lamp, "Shade")) == lamp);
    CHECK(!pd.make_prefab(lamp, lamp_path));                          // already an instance
    CHECK(!pd.make_prefab(kid_named(lamp, "Shade"), lamp_path));     // member of an instance
    CHECK(std::filesystem::exists(lamp_path));
    CHECK(pd.overrides(lamp).empty());

    Transform at2; at2.position[0] = 2;
    Transform at4; at4.position[0] = 4;
    uint64_t i1 = pd.instantiate_prefab(lamp_path, 0, &at2, &perr);
    uint64_t i2 = pd.instantiate_prefab(lamp_path, 0, &at4, &perr);
    CHECK(i1 && i2 && i1 != i2 && pd.is_prefab_root(i1));
    CHECK(pd.hierarchy().kids(i1).size() == 2 && pd.name_of(i1) == "Lamp");
    CHECK(near(pd.world.get<Transform>(pd.find(i2))->position[0], 4));
    CHECK(pd.overrides(i1).empty() && pd.overrides(i2).empty());   // placing an instance is not an override
    const uint64_t s1 = kid_named(i1, "Shade"), b1 = kid_named(i1, "Bulb"), s2 = kid_named(i2, "Shade"), b2 = kid_named(i2, "Bulb");
    CHECK(s1 && b1 && s2 && b2 && pd.instance_of(s1) == i1 && pd.instance_of(b2) == i2);

    // per-field overrides
    CHECK(set_y(s1, 5.f));
    CHECK(pd.is_overridden(s1, pd.core.transform, "position") && !pd.is_overridden(s2, pd.core.transform, "position"));
    CHECK(pd.component_overridden(s1, pd.core.transform) && !pd.component_overridden(b1, pd.core.light));
    CHECK(pd.overrides(i1).size() == 1 && pd.overrides(i1)[0].field == "position");

    // apply from i2: a changed bulb reaches i1 and keeps i1's own override
    CHECK(set_intensity(b2, 77.f));
    CHECK(pd.apply_instance(i2, &perr));
    CHECK(near(intensity(b1), 77.f) && near(intensity(b2), 77.f));
    CHECK(near(pos_y(s1), 5.f) && pd.is_overridden(s1, pd.core.transform, "position"));
    CHECK(pd.overrides(i2).empty());
    pd.undo();                                                             // one undo step reverts the instances (the file stays written)
    CHECK(!near(intensity(b1), 77.f) && near(intensity(b2), 77.f));
    pd.redo();
    CHECK(near(intensity(b1), 77.f));

    // an overridden field is kept when the prefab changes; a reverted one follows again
    CHECK(set_intensity(b1, 12.f));
    CHECK(set_intensity(b2, 90.f) && pd.apply_instance(i2));
    CHECK(near(intensity(b1), 12.f) && near(intensity(b2), 90.f));
    CHECK(pd.revert_field(b1, pd.core.light, "intensity") && near(intensity(b1), 90.f));
    CHECK(!pd.revert_field(b1, pd.core.light, "intensity"));              // nothing left to revert
    CHECK(pd.revert_component(s1, pd.core.transform) && near(pos_y(s1), 0.f) && !pd.component_overridden(s1, pd.core.transform));

    // structure: members cannot be deleted or reparented, the root can; added children and components follow apply
    pd.destroy({b1});
    CHECK(pd.exists(b1));
    std::string why;
    CHECK(!pd.reparent(b1, 0, true, &why) && !why.empty() && pd.parent_of(b1) == i1);
    uint64_t extra = pd.create_entity("Extra", i1);
    CHECK(pd.instance_of(extra) == 0);                                     // added child: not part of the prefab (yet)
    CHECK(pd.add_component(s1, plink) && pd.component_overridden(s1, plink));
    pd.undo();
    CHECK(!pd.world.has_raw(pd.find(s1), plink) && !pd.component_overridden(s1, plink));
    pd.redo();
    CHECK(pd.apply_instance(i1, &perr));
    CHECK(pd.instance_of(extra) == i1);
    const uint64_t extra2 = kid_named(i2, "Extra");
    CHECK(extra2 != 0 && pd.instance_of(extra2) == i2 && pd.world.has_raw(pd.find(s2), plink));
    CHECK(!pd.component_overridden(s2, plink) && !pd.component_overridden(s1, plink));
    pd.destroy({extra2});
    CHECK(pd.exists(extra2));                                              // now prefab-owned
    // removing a component on one instance is an override; the next apply from elsewhere does not bring it back
    CHECK(pd.remove_component(s2, plink) && pd.component_overridden(s2, plink));
    CHECK(pd.revert_component(s2, plink) && pd.world.has_raw(pd.find(s2), plink) && !pd.component_overridden(s2, plink));
    CHECK(pd.remove_component(s2, plink));
    CHECK(set_intensity(b1, 33.f) && pd.apply_instance(i1));
    CHECK(!pd.world.has_raw(pd.find(s2), plink) && near(intensity(b2), 33.f));
    // revert the whole instance: component back, added child gone, field overrides gone
    uint64_t mine = pd.create_entity("Mine", i2);
    CHECK(set_y(s2, 3.f));
    CHECK(pd.revert_instance(i2));
    CHECK(!pd.exists(mine) && near(pos_y(s2), 0.f) && pd.world.has_raw(pd.find(s2), plink) && pd.overrides(i2).empty());
    pd.undo();
    CHECK(pd.exists(mine) && near(pos_y(s2), 3.f));
    pd.redo();

    // duplicate / paste
    auto dup = pd.duplicate({i1});
    CHECK(dup.size() == 1 && pd.is_prefab_root(dup[0]) && pd.instance_of(dup[0]) == dup[0] && pd.instance_of(kid_named(dup[0], "Shade")) == dup[0]);
    auto dup_member = pd.duplicate({kid_named(i1, "Bulb")});
    CHECK(dup_member.size() == 1 && pd.instance_of(dup_member[0]) == 0);
    const std::string clip = pd.copy_text({i1});
    auto pasted = pd.paste_text(clip, 0);
    CHECK(pasted.size() == 1 && pd.instance_of(kid_named(pasted[0], "Bulb")) == pasted[0]);
    pd.destroy({dup[0], dup_member[0], pasted[0]});
    CHECK(!pd.exists(dup[0]));

    // project round trip keeps the overrides; a prefab changed while the project was closed reaches only the non-overridden fields
    CHECK(set_y(kid_named(i2, "Shade"), 8.f));
    const std::string proj = (tmp / "prefabs.ignis").string();
    CHECK(pd.save_project(proj, &perr));
    {
      std::ifstream in(lamp_path);
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      Document other;  // re-save the prefab with a different bulb through a second document
      other.schema.add<Link>(other.world, "Link", {{"target", FieldType::Entity, 0}});
      CHECK(other.load_project(proj, &perr));
      uint64_t o1 = 0;
      for (uint64_t u : other.all_uids()) if (other.is_prefab_root(u)) { o1 = u; break; }
      CHECK(o1 != 0);
      uint64_t ob = 0;
      const Hierarchy oh = other.hierarchy();
      for (uint64_t k : oh.kids(o1)) if (other.name_of(k) == "Bulb") ob = k;
      Light l = *other.world.get<Light>(other.find(ob));
      l.intensity = 55.f;
      CHECK(other.set_component(ob, other.core.light, &l) && other.apply_instance(o1, &perr));  // rewrites lamp_path
      CHECK(near(other.world.get<Light>(other.find(ob))->intensity, 55.f));
    }
    Document back;
    back.schema.add<Link>(back.world, "Link", {{"target", FieldType::Entity, 0}});
    CHECK(back.load_project(proj, &perr));
    size_t bulbs55 = 0;
    for (uint64_t u : back.all_uids())
      if (back.name_of(u) == "Bulb" && back.instance_of(u)) {
        const bool is55 = near(back.world.get<Light>(back.find(u))->intensity, 55.f);
        CHECK(is55 || back.is_overridden(u, back.core.light, "intensity"));
        bulbs55 += is55;
      }
    CHECK(bulbs55 >= 1);
    uint64_t back_sh = 0;
    for (uint64_t u : back.all_uids()) if (back.name_of(u) == "Shade" && near(back.world.get<Transform>(back.find(u))->position[1], 8.f)) back_sh = u;
    CHECK(back_sh != 0 && back.is_overridden(back_sh, back.core.transform, "position"));
    CHECK(!back.can_undo());

    // reload_prefabs picks up an edit made on disk
    {
      std::string text;
      { std::ifstream in(lamp_path); text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()); }
      const size_t n = pd.reload_prefabs();
      CHECK(n >= 2);  // lamp_path was rewritten through a second document above: i1 and i2 (and the lamp in the room) update
    }
    for (uint64_t u : pd.all_uids())
      if (pd.name_of(u) == "Bulb" && pd.instance_of(u)) CHECK(near(intensity(u), 55.f));

    // unpack
    CHECK(pd.unpack(i2));
    CHECK(!pd.is_prefab_root(i2) && pd.instance_of(kid_named(i2, "Shade")) == 0 && pd.can_modify_structure(kid_named(i2, "Shade")));
    pd.undo();
    CHECK(pd.is_prefab_root(i2) && pd.instance_of(kid_named(i2, "Shade")) == i2);

    // nesting: a room prefab containing a lamp instance
    uint64_t room = pd.create_entity("Room");
    Transform off; off.position[0] = 1;
    uint64_t rlamp = pd.instantiate_prefab(lamp_path, room, &off);
    CHECK(rlamp != 0 && pd.is_prefab_root(rlamp));
    const std::string room_path = (tmp / "room.prefab.json").string();
    CHECK(set_intensity(kid_named(rlamp, "Bulb"), 5.f));
    CHECK(pd.make_prefab(room, room_path, &perr));
    CHECK(pd.instance_of(rlamp) == room && pd.instance_of(kid_named(rlamp, "Bulb")) == rlamp);   // members belong to the innermost instance
    CHECK(!pd.can_modify_structure(rlamp) && pd.can_modify_structure(room));
    uint64_t r1 = pd.instantiate_prefab(room_path, 0, nullptr, &perr);
    CHECK(r1 != 0);
    uint64_t r1lamp = kid_named(r1, "Lamp"), r1bulb = r1lamp ? kid_named(r1lamp, "Bulb") : 0;
    CHECK(r1lamp && r1bulb && pd.instance_of(r1lamp) == r1 && pd.instance_of(r1bulb) == r1lamp && pd.is_prefab_root(r1lamp));
    CHECK(near(intensity(r1bulb), 5.f));                                   // the room's override of the lamp survived instantiation
    CHECK(pd.is_overridden(r1bulb, pd.core.light, "intensity"));       // ... and it is still an override of the lamp prefab
    // change the lamp prefab: the lamp inside the room instance follows, except where overridden
    uint64_t top_lamp = i1;
    CHECK(set_y(kid_named(top_lamp, "Shade"), 2.f) && pd.apply_instance(top_lamp));
    CHECK(near(pos_y(kid_named(r1lamp, "Shade")), 2.f));
    CHECK(near(intensity(r1bulb), 5.f));
    std::filesystem::remove(lamp_path);
    std::string rep;
    pd.reload_prefabs(&rep);                                               // a missing file is reported, instances keep their state
    CHECK(rep.find("cannot open") != std::string::npos && pd.exists(r1lamp));
  }


  // ---- physics gizmos and presets ---------------------------------------------------------------------------------------------------
  {
    struct Count : LineSink {
      int n = 0;
      float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
      void line(const float a[3], const float b[3], const float*, float) override {
        ++n;
        for (const float* p : {a, b}) for (int i = 0; i < 3; ++i) { lo[i] = std::min(lo[i], p[i]); hi[i] = std::max(hi[i], p[i]); }
      }
    };
    Document g;
    Transform tb; tb.position[0] = 1; tb.position[1] = 2; tb.scale[0] = 2.f;
    uint64_t box = g.create_mesh_entity("Box", Document::kBuiltinCube, 0, &tb);
    uint64_t ball = g.create_mesh_entity("Ball", Document::kBuiltinSphere);
    g.update();
    CHECK(add_body_preset(g, box, PhysicsPreset::DynamicBox));
    CHECK(g.world.has<Collider>(g.find(box)) && g.world.has<RigidBody>(g.find(box)));
    const Collider* bc = g.world.get<Collider>(g.find(box));
    CHECK(bc->shape == uint32_t(ColliderShape::Box) && near(bc->size[0], 0.5f) && near(bc->size[1], 0.5f));  // from the mesh bounds (half extents)
    g.undo();
    CHECK(!g.world.has<Collider>(g.find(box)) && !g.world.has<RigidBody>(g.find(box)));  // one undo step
    g.redo();
    CHECK(add_body_preset(g, ball, PhysicsPreset::DynamicSphere) && near(g.world.get<Collider>(g.find(ball))->size[0], 0.5f, 0.02f));
    CHECK(add_body_preset(g, ball, PhysicsPreset::TriggerBox) && g.world.get<Collider>(g.find(ball))->trigger == 1);
    Count cb;
    draw_collider(g, box, cb, true);
    CHECK(cb.n == 12);                                                   // a box
    CHECK(near(cb.hi[0] - cb.lo[0], 2.f, 1e-3f) && near(cb.hi[1] - cb.lo[1], 1.f, 1e-3f));  // x scaled by 2: 2 x 1 x 1 m
    CHECK(near((cb.hi[0] + cb.lo[0]) * 0.5f, 1.f, 1e-3f));              // centred on the entity
    add_body_preset(g, ball, PhysicsPreset::DynamicCapsule);
    Count cc;
    draw_collider(g, ball, cc, false);
    CHECK(cc.n > 20);

    // every joint preset makes a Joint of the right type between a and b, and draws something
    const JointType types[] = {JointType::Ball, JointType::Hinge, JointType::Slider, JointType::Fixed, JointType::Distance, JointType::Cone, JointType::Pulley, JointType::Gear, JointType::SixDof};
    for (int i = 0; i < 9; ++i) {
      const PhysicsPreset p = PhysicsPreset(int(PhysicsPreset::BallJoint) + i);
      CHECK(is_joint_preset(p));
      const size_t before = g.undo_depth();
      const uint64_t j = create_joint_preset(g, p, box, ball);
      CHECK(j != 0 && g.undo_depth() == before + 1);
      const Joint* jt = g.world.get<Joint>(g.find(j));
      CHECK(jt && jt->type == uint32_t(types[i]) && g.uid_of(jt->a) == box && g.uid_of(jt->b) == ball);
      Count cj;
      draw_joint(g, j, cj, true);
      CHECK(cj.n >= 3);
      CHECK(!joint_handles(g, j).empty());
    }
    const uint64_t world_hinge = create_joint_preset(g, PhysicsPreset::HingeJoint, box, 0);
    CHECK(!g.world.get<Joint>(g.find(world_hinge))->b.valid());          // one body: the other end is the world

    // dragging handles writes the joint: an anchor lands where it was dropped, an axis points at the handle
    const uint64_t hj = create_joint_preset(g, PhysicsPreset::HingeJoint, box, ball);
    auto hs = joint_handles(g, hj);
    CHECK(hs.size() == 4);
    const float target[3] = {3, 2, 1};
    CHECK(drag_joint_handle(g, hj, HandleKind::AnchorA, target));
    hs = joint_handles(g, hj);
    CHECK(hs[0].kind == HandleKind::AnchorA && near(hs[0].pos[0], 3, 1e-3f) && near(hs[0].pos[1], 2, 1e-3f) && near(hs[0].pos[2], 1, 1e-3f));
    const float x_target[3] = {4, 2, 1};  // one metre along +X from the anchor: the axis becomes world +X (box scale 2 in x does not skew it)
    CHECK(drag_joint_handle(g, hj, HandleKind::AxisA, x_target));
    const Joint* hjt = g.world.get<Joint>(g.find(hj));
    CHECK(near(hjt->axis_a[0], 1.f, 1e-3f) && near(hjt->axis_a[1], 0.f, 1e-3f));
    g.undo();
    CHECK(near(g.world.get<Joint>(g.find(hj))->axis_a[1], 1.f, 1e-3f));   // each drag is an ordinary edit

    // a pulley's handles are world points
    const uint64_t pj = create_joint_preset(g, PhysicsPreset::PulleyJoint, box, ball);
    hs = joint_handles(g, pj);
    CHECK(hs.size() == 4 && hs[2].kind == HandleKind::PulleyA);
    const float pp[3] = {0, 9, 0};
    CHECK(drag_joint_handle(g, pj, HandleKind::PulleyA, pp) && near(g.world.get<Joint>(g.find(pj))->axis_a[1], 9.f));
    // the joint presets actually simulate: a hinged box swings under gravity
    Document sim;
    Transform hi_t; hi_t.position[1] = 3;
    const uint64_t anchor = sim.create_mesh_entity("Anchor", Document::kBuiltinCube, 0, &hi_t);
    Transform arm_t; arm_t.position[0] = 1.f; arm_t.position[1] = 3;
    const uint64_t arm = sim.create_mesh_entity("Arm", Document::kBuiltinCube, 0, &arm_t);
    add_body_preset(sim, anchor, PhysicsPreset::StaticBox);
    add_body_preset(sim, arm, PhysicsPreset::DynamicBox);
    const uint64_t hinge = create_joint_preset(sim, PhysicsPreset::HingeJoint, anchor, arm);
    Joint hjoint = *sim.world.get<Joint>(sim.find(hinge));
    hjoint.axis_a[0] = hjoint.axis_b[0] = 0; hjoint.axis_a[1] = hjoint.axis_b[1] = 0; hjoint.axis_a[2] = hjoint.axis_b[2] = 1;  // about Z: swings in the XY plane
    sim.set_component(hinge, sim.world.component<Joint>(), &hjoint);
    sim.update();
    PhysicsWorld pw;
    float lowest = 3.f;
    for (int i = 0; i < 120; ++i) {
      pw.update(sim.world, 1.f / 120.f);
      lowest = std::min(lowest, sim.world.get<Transform>(sim.find(arm))->position[1]);
    }
    CHECK(lowest < 2.6f && lowest > 2.4f);   // it swings down about the pivot half a metre away (a free fall would go far lower)
  }


  // ---- simulate in editor ------------------------------------------------------------------------------------------------------------------
  {
    Document sd;
    Transform ground_t; ground_t.scale[0] = 10; ground_t.scale[2] = 10; ground_t.position[1] = -0.5f;
    const uint64_t ground = sd.create_mesh_entity("Ground", Document::kBuiltinCube, 0, &ground_t);
    Transform drop_t; drop_t.position[1] = 4;
    const uint64_t drop = sd.create_mesh_entity("Drop", Document::kBuiltinSphere, 0, &drop_t);
    add_body_preset(sd, ground, PhysicsPreset::StaticBox);
    add_body_preset(sd, drop, PhysicsPreset::DynamicSphere);
    const uint64_t child = sd.create_entity("Child", drop);
    sd.update();
    auto dump = [&]() { return sd.copy_text(sd.all_uids()); };  // every component of every entity, portable (parents as uids)
    const auto before = dump();
    const size_t undo_before = sd.undo_depth();
    const size_t count = sd.world.entity_count();
    sd.select_only({drop, ground});
    sd.begin_simulation();
    CHECK(sd.simulating() && !sd.can_undo());
    const uint64_t blocked = sd.create_entity("blocked");                // edits are ignored while simulating
    CHECK(!sd.exists(blocked) && sd.world.entity_count() == count);
    sd.set_name(drop, "renamed");
    CHECK(sd.name_of(drop) == "Drop");
    PhysicsWorld pw;
    for (int i = 0; i < 240; ++i) pw.update(sd.world, 1.f / 120.f);
    CHECK(sd.world.get<Transform>(sd.find(drop))->position[1] < 1.5f);   // it fell and landed on the ground
    CHECK(sd.world.get<Transform>(sd.find(drop))->position[1] > 0.2f);
    sd.world.create();                                                   // a script spawning an entity (no uid) ...
    sd.end_simulation();
    CHECK(!sd.simulating() && sd.world.entity_count() == count);         // ... does not survive Stop
    CHECK(dump() == before);                                             // exact, byte for byte
    CHECK(sd.exists(child) && sd.parent_of(child) == drop);
    CHECK(sd.selection().size() == 2 && sd.is_selected(drop) && sd.is_selected(ground));
    CHECK(sd.undo_depth() == undo_before);
    CHECK(sd.create_entity("after") != 0);                               // editing works again, uids continue
  }


  // ---- audio: components, audition, gizmos, sound while simulating ---------------------------------------------------------------------------
  {
    Document ad;
    const std::string clip = std::string(IGNIS_SAMPLE_ASSETS) + "/audio/mono22k.wav";
    Transform at; at.position[0] = 5;
    const uint64_t src = ad.create_entity("Source", 0, &at);
    CHECK(ad.add_component(src, ad.audio.source) && ad.world.has<audio::AudioSource>(ad.find(src)));
    CHECK(ad.add_component(src, ad.audio.zone) && ad.world.get<audio::ReverbZone>(ad.find(src))->damping == 0.4f);  // C++ defaults, not zeros
    ad.undo();
    CHECK(!ad.world.has<audio::ReverbZone>(ad.find(src)));
    audio::AudioSource as = *ad.world.get<audio::AudioSource>(ad.find(src));
    std::snprintf(as.sound, sizeof as.sound, "%s", clip.c_str());
    as.loop = 1;
    as.play_on_start = 1;
    as.min_distance = 2; as.max_distance = 20;
    CHECK(ad.set_component(src, ad.audio.source, &as));
    ad.update();
    // saved projects keep the component
    const auto ap = (tmp / "audio.ignis").string();
    std::string aerr;
    CHECK(ad.save_project(ap, &aerr));
    Document ad2;
    CHECK(ad2.load_project(ap, &aerr));
    const audio::AudioSource* back = ad2.world.get<audio::AudioSource>(ad2.find(src));
    CHECK(back && std::string(back->sound) == clip && back->loop == 1 && back->max_distance == 20.f);

    AudioPreview pre;
    CHECK(AudioPreview::is_audio_file("a/b.OGG") && AudioPreview::is_audio_file("x.sound") && !AudioPreview::is_audio_file("x.png"));
    const ClipInfo ci = AudioPreview::describe(clip);
    CHECK(ci.ok && ci.channels == 1 && ci.sample_rate == 22050 && std::fabs(ci.seconds - 0.4) < 0.01 && !ci.is_sound);
    CHECK(!AudioPreview::describe("/no/such.wav").ok);
    std::string perr;
    CHECK(pre.audition(clip, &perr) != 0 && pre.auditioning());
    auto out = pre.engine().render_offline(4800);
    float pk = 0;
    for (float v : out) pk = std::max(pk, std::fabs(v));
    CHECK(pk > 0.02f);                                      // heard
    CHECK(pre.audition("/no/such.wav", &perr) == 0 && !perr.empty() && !pre.auditioning());
    // previewing the source from the scene: the viewport camera listens, the source sits to the right of it
    Mat4 cam;                                               // identity: at the origin, looking -Z
    pre.set_listener_from_camera(cam, 1.f / 60.f);
    CHECK(pre.play_source(ad, src, &perr) != 0);
    out = pre.engine().render_offline(9600);
    double l = 0, r = 0;
    for (size_t i = 4800; i < 9600; ++i) { l += double(out[i * 2]) * out[i * 2]; r += double(out[i * 2 + 1]) * out[i * 2 + 1]; }
    CHECK(r > 20 * l && r > 1e-4);
    pre.stop_all(0.f);
    // the project mixer: edit, save, reset
    CHECK(pre.apply_mixer_json(R"({"nodes":[{"name":"sfx","type":"input"},{"name":"master","type":"gain"}],"edges":[{"from":"sfx","to":"master"}]})", &perr));
    CHECK(pre.engine().graph().find("duck") < 0);
    CHECK(!pre.apply_mixer_json("{not json", &perr) && !perr.empty() && pre.engine().graph().find("sfx") >= 0);
    CHECK(pre.save_mixer((tmp / "mixer.json").string(), &perr) && pre.mixer_path() == (tmp / "mixer.json").string());
    pre.reset_mixer();
    CHECK(pre.engine().graph().find("duck") >= 0 && pre.mixer_path().empty());
    CHECK(pre.load_mixer((tmp / "mixer.json").string(), &perr) && pre.engine().graph().find("duck") < 0);

    // range gizmos
    struct Lines : LineSink {
      int n = 0; float max_extent = 0;
      void line(const float a[3], const float b[3], const float*, float) override { ++n; max_extent = std::max({max_extent, std::fabs(a[0] - 5.f), std::fabs(b[0] - 5.f)}); }
    } lines;
    draw_audio(ad, src, lines, true);
    CHECK(lines.n > 100 && near(lines.max_extent, 20.f, 0.01f));           // two spheres; the outer one is the max distance
    ad.add_component(src, ad.audio.zone);
    audio::ReverbZone zone = *ad.world.get<audio::ReverbZone>(ad.find(src));
    zone.shape = uint32_t(audio::ZoneShape::Box); zone.size[0] = 4; zone.size[1] = 2; zone.size[2] = 3; zone.blend_distance = 0;
    ad.set_component(src, ad.audio.zone, &zone);
    ad.update();
    Lines box;
    draw_audio(ad, src, box, false);
    CHECK(box.n >= 12 + 2 * 120);                                          // the zone box adds 12 edges to the source's spheres

    // simulating with the shared engine: the scene's source sounds, and stopping silences it
    {
      Simulation sim(ad, &pre.engine(), &pre.bank());
      sim.audio()->system.cfg.use_camera = false;
      pre.set_listener_from_camera(cam, 1.f / 60.f);
      for (int i = 0; i < 20; ++i) { sim.tick(1.f / 60.f, IgnisInput{}); pre.engine().render_offline(800); }
      CHECK(sim.audio()->system.voice_of(ad.find(src)) != 0);
      CHECK(pre.engine().stats().active_voices >= 1);
    }
    pre.engine().render_offline(4800);
    CHECK(pre.engine().stats().active_voices == 0);                        // ending the simulation faded its voices out
  }

  // ---- simulate with a visual script (ScriptGraph component, no plugin) ----------------------------------------------------------------------
  {
    register_engine_nodes();
    const std::filesystem::path gdir = std::filesystem::temp_directory_path() / "ignis_editor_graph_test";
    std::filesystem::create_directories(gdir);
    sg::Graph g;   // Update: Translate(self, (0, 1, 0) * DeltaTime)
    const uint32_t u = g.add("Update"), tr = g.add("Translate"), mk = g.add("MakeVec3");
    CHECK(g.connect(u, "Out", tr, "In") && g.connect(u, "DeltaTime", mk, "Y") && g.connect(mk, "Vector", tr, "Offset"));
    std::string gerr;
    CHECK(sg::save((gdir / "rise.igscript").string(), g, &gerr));
    Document gd;
    const uint64_t riser = gd.create_mesh_entity("Riser", Document::kBuiltinCube, 0, nullptr);
    ScriptGraph sgc;
    std::snprintf(sgc.file, sizeof sgc.file, "rise.igscript");
    gd.world.add(gd.find(riser), sgc);
    gd.update();
    const size_t count = gd.world.entity_count();
    {
      Simulation sim(gd);
      sim.set_graph_base_dir(gdir.generic_string());
      for (int i = 0; i < 30; ++i) sim.tick(1.f / 60.f, IgnisInput{});
      CHECK(!sim.has_script() && sim.graphs() && sim.graphs()->instance_count() == 1);
      CHECK(near(gd.world.get<Transform>(gd.find(riser))->position[1], 0.5f));
      CHECK(gd.world.get<ScriptGraph>(gd.find(riser))->status == 1);
    }
    CHECK(gd.world.entity_count() == count && near(gd.world.get<Transform>(gd.find(riser))->position[1], 0.f));   // Stop restores the scene
    std::filesystem::remove_all(gdir);
  }

  // ---- simulate with a script plugin -------------------------------------------------------------------------------------------------------
  {
    Document sd;
    Transform drop_t; drop_t.position[1] = 5;
    const uint64_t drop = sd.create_mesh_entity("Drop", Document::kBuiltinSphere, 0, &drop_t);
    add_body_preset(sd, drop, PhysicsPreset::DynamicSphere);
    sd.update();
    const std::string before = sd.copy_text(sd.all_uids());
    const size_t count = sd.world.entity_count();
    sd.set_script_path(IGNIS_TEST_PLUGIN_1);
    CHECK(sd.dirty());  // the script choice is part of the project
    {
      Simulation sim(sd);
      std::string serr;
      CHECK(sim.start_script(sd.script_path(), &serr));
      CHECK(sim.has_script() && sd.world.entity_count() > count);       // the plugin made its cube (and the runtime its camera)
      IgnisInput in{};
      for (int i = 0; i < 90; ++i) sim.tick(1.f / 60.f, in);
      CHECK(sd.world.get<Transform>(sd.find(drop))->position[1] < 4.5f);  // physics runs next to the script
      // the script's cube sits at x = 1 and its y is the frame counter
      bool found = false;
      sd.world.for_each_entity([&](Entity e) {
        auto* t = sd.world.get<Transform>(e);
        if (t && near(t->position[0], 1.f) && t->position[1] >= 80.f) found = true;
      });
      CHECK(found);
      CHECK(!sim.quit_requested());
    }  // Stop: script shut down, scene restored
    CHECK(!sd.simulating() && sd.world.entity_count() == count);
    CHECK(sd.copy_text(sd.all_uids()) == before);
    // a plugin that refuses to start: the simulation still works, the error is reported
    {
      Simulation sim(sd);
      std::string serr;
      CHECK(!sim.start_script(IGNIS_TEST_PLUGIN_3, &serr) && !serr.empty() && !sim.has_script());
      sim.tick(1.f / 60.f, IgnisInput{});
      CHECK(sim.ticks() == 1);
    }
    CHECK(sd.copy_text(sd.all_uids()) == before);
    // the script choice survives a project round trip
    const std::string proj = (tmp / "scripted.ignis").string();
    std::string perr;
    CHECK(sd.save_project(proj, &perr));
    Document back;
    CHECK(back.load_project(proj, &perr) && back.script_path() == sd.script_path());
  }

  // ---- terrain: chunk entities are generated, never saved; detach keeps the edits ---------------------------------------------------------
  {
    Document td;
    const uint64_t tu = td.create_entity("Ground");
    td.add_component(tu, td.terrain.terrain);
    terrain::Terrain tp;
    tp.samples_x = tp.samples_z = 65;
    tp.chunk_cells = 16;
    tp.texture_size = 128;
    td.set_component(tu, td.terrain.terrain, &tp);
    terrain::TerrainSystem ts;
    terrain::TerrainView tv;
    tv.position[1] = 50.f;
    td.update();
    CHECK(ts.update(td.world, td.assets, tv));
    td.update();
    CHECK(td.world.entity_count() == 1 + 16);                       // the terrain + 4x4 chunks
    CHECK(td.all_uids().size() == 1 && td.hierarchy().roots.size() == 1);  // chunks have no uid: invisible to the hierarchy
    const size_t meshes_before = 3, textures_before = 1, materials_before = 2;  // the builtins: cube / sphere / plane, a checker texture, two materials
    CHECK(td.assets.meshes.size() > meshes_before);
    const std::string tproj = (tmp / "terrain.ignis").string();
    std::string terr;
    CHECK(td.save_project(tproj, &terr));
    Document tback;
    CHECK(tback.load_project(tproj, &terr));
    CHECK(tback.world.entity_count() == 1 && tback.world.has<terrain::Terrain>(tback.find(tu)));  // no chunk entities in the file
    // sculpt, then detach: the chunk entities and the appended assets go, the edit stays and comes back on the next update
    terrain::TerrainData* data = ts.data(td.find(tu));
    CHECK(data != nullptr);
    terrain::Brush br;
    br.radius = 10.f; br.strength = 100.f;
    ts.mark_dirty(td.find(tu), terrain::apply_brush(data, br, 64.f, 64.f, 0.1f));
    CHECK(ts.edited(td.find(tu)));
    const float h_edit = data->hf.at(32, 32);
    ts.detach(td.world, td.assets);
    td.update();
    CHECK(td.world.entity_count() == 1 && td.assets.meshes.size() == meshes_before && td.assets.textures.size() == textures_before &&
          td.assets.materials.size() == materials_before);
    CHECK(ts.update(td.world, td.assets, tv));
    td.update();
    CHECK(td.world.entity_count() == 1 + 16 && ts.edited(td.find(tu)) && ts.data(td.find(tu))->hf.at(32, 32) == h_edit);
    // a new world epoch (stop simulation / open): reset() forgets the instances
    const uint64_t epoch = td.world_epoch();
    td.new_project();
    CHECK(td.world_epoch() != epoch);
  }

  // ---- particle preview ----------------------------------------------------------------------------------------------------------------
  {
    Document vd;
    const std::string fxpath = (tmp / "pv.vfx").string();
    {
      std::ofstream f(fxpath);
      f << R"({ "format": "ignis-vfx", "version": 1, "duration": 2, "loop": true, "emitters": [
        { "name": "a", "max_particles": 100, "rate": 50, "lifetime": [1, 1], "speed": [1, 1], "color": [1, 1, 1, 1] } ] })";
    }
    const uint64_t fire = vd.create_entity("Fire");
    vd.add_component(fire, vd.vfx.emitter);
    vfx::ParticleEmitter pe;
    std::snprintf(pe.effect, sizeof pe.effect, "%s", fxpath.c_str());
    vd.set_component(fire, vd.vfx.emitter, &pe);
    vd.update();
    const std::string before = vd.copy_text(vd.all_uids());
    const bool was_dirty = vd.dirty();
    VfxPreview vp(vd);
    CHECK(vp.available() && !vp.active());
    CHECK(vp.start() && vp.active() && vd.locked());
    for (int i = 0; i < 60; ++i) vp.tick(1.f / 60.f);
    CHECK(vp.effect_count() == 1 && vp.live_particles() > 20 && vp.live_particles() <= 100);
    const ParticleFrame* pf = vp.build(Mat4{}, 1.f / 60.f);
    CHECK(pf && !pf->empty());
    vp.set_paused(true);
    const uint32_t n = vp.live_particles();
    for (int i = 0; i < 30; ++i) vp.tick(1.f / 60.f);
    CHECK(vp.live_particles() == n);  // paused
    vp.set_paused(false);
    CHECK(vp.burst(fire, 40));
    vp.tick(1.f / 60.f);
    CHECK(vp.live_particles() >= n + 30);
    CHECK(vp.restart(fire));
    vp.tick(1.f / 60.f);
    CHECK(vp.live_particles() < n);  // restarted: the particles of the previous run are gone
    vp.stop();
    CHECK(!vp.active() && !vd.locked());
    CHECK(vd.copy_text(vd.all_uids()) == before && vd.dirty() == was_dirty);  // exactly as it was: no emitter state leaked into the scene
    {  // Simulate plays the scene's emitters too (the editor stops the preview first)
      Simulation sim(vd);
      CHECK(vd.simulating() && sim.vfx());
      for (int i = 0; i < 60; ++i) sim.tick(1.f / 60.f, IgnisInput{});
      CHECK(sim.vfx()->system.particle_count() > 20);
    }
    CHECK(!vd.locked());
    CHECK(vd.copy_text(vd.all_uids()) == before);
  }

  // ---- wind reaches the preview and the simulation: emitters with `wind` drift downwind --------------------------------------------------
  {
    Document wd;
    const std::string fxpath = (tmp / "wind.vfx").string();
    {
      std::ofstream f(fxpath);
      f << R"({ "format": "ignis-vfx", "version": 1, "duration": 2, "loop": true, "emitters": [
        { "name": "a", "max_particles": 100, "rate": 50, "lifetime": [2, 2], "speed": [0, 0], "drag": 2, "wind": 1, "color": [1, 1, 1, 1] } ] })";
    }
    const uint64_t wu = wd.create_entity("Wind");
    wd.add_component(wu, wd.wind.wind);
    terrain::Wind w;
    w.direction = 0.f; w.speed = 20.f; w.gust_strength = 0.f; w.turbulence = 0.f; w.shelter = 0;
    wd.set_component(wu, wd.wind.wind, &w);
    const uint64_t fire = wd.create_entity("Leaves");
    wd.add_component(fire, wd.vfx.emitter);
    vfx::ParticleEmitter pe;
    std::snprintf(pe.effect, sizeof pe.effect, "%s", fxpath.c_str());
    wd.set_component(fire, wd.vfx.emitter, &pe);
    wd.update();
    auto mean_x = [](const ParticleFrame* f) { double sx = 0; for (const auto& i : f->instances) sx += double(i.pos[0]); return f->instances.empty() ? 0.0 : sx / double(f->instances.size()); };
    terrain::WindSystem ws;
    {
      VfxPreview vp(wd);
      vp.set_wind(&ws);
      CHECK(vp.start());
      for (int i = 0; i < 90; ++i) { ws.update(wd.world, nullptr, 1.f / 60.f); vp.tick(1.f / 60.f); }
      const ParticleFrame* pf = vp.build(Mat4{}, 1.f / 60.f);
      CHECK(pf && !pf->instances.empty() && mean_x(pf) > 2.0);   // blown along +X
      vp.stop();
    }
    {
      Simulation sim(wd);
      sim.set_wind(&ws);
      for (int i = 0; i < 90; ++i) { ws.update(wd.world, nullptr, 1.f / 60.f); sim.tick(1.f / 60.f, IgnisInput{}); }
      const ParticleFrame* pf = sim.build_particles(Mat4{}, 1.f / 60.f);
      CHECK(pf && !pf->instances.empty() && mean_x(pf) > 2.0);
    }
    {
      Simulation still(wd);   // no wind sampler: the air does not move
      for (int i = 0; i < 90; ++i) still.tick(1.f / 60.f, IgnisInput{});
      const ParticleFrame* pf = still.build_particles(Mat4{}, 1.f / 60.f);
      CHECK(pf && !pf->instances.empty() && std::fabs(mean_x(pf)) < 0.5);
    }
  }

  // ---- animation preview -----------------------------------------------------------------------------------------------------------------
  {
    Document ad;
    std::string aerr;
    const uint64_t wave = ad.import_gltf(std::string(IGNIS_SAMPLE_ASSETS) + "/wave_column.gltf", 0, &aerr);
    const uint64_t sheet = ad.import_gltf(std::string(IGNIS_SAMPLE_ASSETS) + "/morph_sheet.gltf", 0, &aerr);
    CHECK(wave && sheet);
    AnimationPreview pv(ad);
    const auto& clips = pv.clips();
    CHECK(clips.size() == 3);  // idle, wave, breathe
    int wave_clip = -1, breathe = -1;
    for (size_t i = 0; i < clips.size(); ++i) {
      if (clips[i].label.find(": wave") != std::string::npos) wave_clip = int(i);
      if (clips[i].label.find("breathe") != std::string::npos) breathe = int(i);
    }
    CHECK(wave_clip >= 0 && breathe >= 0 && clips[size_t(wave_clip)].duration > 0.f);

    // everything the preview may change, captured before: bytes of every entity, undo depth, dirty flag
    const std::string before = ad.copy_text(ad.all_uids());
    const bool was_dirty = ad.dirty();
    const bool undo_before = ad.can_undo();
    CHECK(!pv.active() && !ad.locked());

    CHECK(pv.select(wave_clip));
    CHECK(pv.active() && ad.locked() && !ad.simulating() && pv.instances() == 1);
    CHECK(!ad.can_undo() && !ad.can_redo());  // locked
    pv.seek(clips[size_t(wave_clip)].duration * 0.25f);  // the wave peaks at a quarter and passes through rest at half
    const std::string mid = ad.copy_text(ad.all_uids());
    CHECK(mid != before);  // the pose moved something
    pv.play(true);
    pv.set_speed(1.f);
    pv.tick(0.1f);
    CHECK(near(pv.time(), clips[size_t(wave_clip)].duration * 0.25f + 0.1f, 1e-4f));
    pv.set_loop(false);
    pv.play(true);
    pv.tick(1000.f);
    CHECK(near(pv.time(), pv.duration(), 1e-4f) && !pv.playing());  // stops at the end without looping
    pv.seek(-3.f);
    CHECK(pv.time() == 0.f);

    // morph sliders: only entities with weights, restored on stop
    uint64_t morphed = 0;
    for (uint64_t u : ad.all_uids())
      if (const MorphWeights* mw = ad.world.get<MorphWeights>(ad.find(u))) { morphed = u; CHECK(mw->count >= 1); break; }
    CHECK(morphed != 0);
    CHECK(!pv.set_morph(ad.all_uids().front(), 0, 1.f) || ad.world.get<MorphWeights>(ad.find(ad.all_uids().front())));
    CHECK(!pv.set_morph(morphed, 99, 1.f));
    CHECK(pv.set_morph(morphed, 0, 0.77f));
    CHECK(near(ad.world.get<MorphWeights>(ad.find(morphed))->w[0], 0.77f, 1e-6f));
    ad.undo();  // locked: ignored
    CHECK(near(ad.world.get<MorphWeights>(ad.find(morphed))->w[0], 0.77f, 1e-6f));
    pv.stop();
    CHECK(!pv.active() && !ad.locked());
    CHECK(ad.copy_text(ad.all_uids()) == before);
    CHECK(ad.dirty() == was_dirty && ad.can_undo() == undo_before);

    // a slider alone opens (and stop closes) a session; the clip stays unset
    CHECK(pv.set_morph(morphed, 0, 0.3f) && pv.active() && pv.clip() == -1);
    pv.stop();
    CHECK(ad.copy_text(ad.all_uids()) == before);

    // not available while Simulate runs
    ad.begin_simulation();
    CHECK(!pv.available() && !pv.select(wave_clip) && !pv.set_morph(morphed, 0, 0.5f));
    ad.end_simulation();
    CHECK(ad.copy_text(ad.all_uids()) == before);

    // import tags nodes so the clips can find them; they survive save + load and stay hidden in the inspector
    const std::string pp = (tmp / "anim.ignis").string();
    std::string perr2;
    CHECK(ad.save_project(pp, &perr2));
    Document back;
    CHECK(back.load_project(pp, &perr2));
    AnimationPreview pb(back);
    CHECK(pb.clips().size() == 3 && pb.select(0) && pb.instances() == 1);
    for (ComponentId c : back.components_of(back.all_uids().front())) CHECK(c != back.gltf_node_comp);
    pb.stop();

    // project reset while previewing: no stale lock, no stray session
    CHECK(pv.select(wave_clip));
    ad.new_project();
    CHECK(!pv.active() && !ad.locked());
  }

  // ---- materials: undoable edits, sessions, project round trip as overrides -----------------------------------------------------------
  {
    Document md;
    std::string merr;
    CHECK(md.import_gltf(std::string(IGNIS_SAMPLE_ASSETS) + "/checker_cubes.gltf", 0, &merr) != 0);
    CHECK(md.assets.materials.size() >= 3);
    const uint32_t mi = uint32_t(md.assets.materials.size() - 1);
    const MaterialData original = md.assets.materials[mi];
    md.clear_history();
    CHECK(!md.dirty() && md.material_overrides() == 0);
    MaterialLook look = look_of(md.assets.materials[mi]);
    CHECK(!md.set_material_look(mi, look));                      // no change: nothing recorded
    CHECK(!md.set_material_look(uint32_t(md.assets.materials.size()), look));   // bad index
    look.base_color[0] = 0.25f; look.roughness = 0.1f; look.metallic = 2.f; look.emissive[1] = 3.f; look.alpha = 9; look.double_sided = 7;   // out-of-range values are clamped
    CHECK(md.set_material_look(mi, look));
    const MaterialData& mm = md.assets.materials[mi];
    CHECK(mm.base_color[0] == 0.25f && mm.roughness == 0.1f && mm.metallic == 1.f && mm.emissive[1] == 3.f && mm.alpha == MaterialAlpha::Blend && mm.double_sided);
    CHECK(md.dirty() && md.can_undo() && md.undo_label() == "Edit material " + std::to_string(mi) && md.material_overrides() == 1);
    md.undo();
    CHECK(md.assets.materials[mi].base_color[0] == original.base_color[0] && md.assets.materials[mi].roughness == original.roughness && md.assets.materials[mi].alpha == original.alpha &&
          !md.assets.materials[mi].double_sided && md.material_overrides() == 0);
    md.redo();
    CHECK(md.assets.materials[mi].base_color[0] == 0.25f && md.material_overrides() == 1);
    // a drag is one undo step
    const size_t depth = md.undo_depth();
    md.begin_edit("drag");
    for (int i = 1; i <= 5; ++i) { look.roughness = 0.1f * float(i); md.set_material_look(mi, look); }
    md.end_edit();
    CHECK(md.undo_depth() == depth + 1 && md.assets.materials[mi].roughness == 0.5f);
    md.undo();
    CHECK(md.assets.materials[mi].roughness == 0.1f);            // back to before the drag, not to the first of its steps
    look.roughness = 0.9f; look.alpha = 0; look.double_sided = 0;
    CHECK(md.set_material_look(mi, look));
    // round trip: saved as overrides of what the glTF says, loaded back over a fresh import
    const std::string mproj = (tmp / "mat.ignis").string();
    CHECK(md.save_project(mproj, &merr));
    Document ml;
    CHECK(ml.load_project(mproj, &merr));
    CHECK(ml.assets.materials.size() == md.assets.materials.size() && !ml.dirty());
    const MaterialData& lm = ml.assets.materials[mi];
    CHECK(lm.base_color[0] == 0.25f && lm.roughness == 0.9f && lm.emissive[1] == 3.f && lm.metallic == 1.f && lm.alpha == MaterialAlpha::Opaque && !lm.double_sided);
    CHECK(ml.material_overrides() == 1);
    // an edit back to the original leaves no override in the file
    MaterialLook orig = look_of(original);
    CHECK(ml.set_material_look(mi, orig));
    CHECK(ml.material_overrides() == 0);
    CHECK(ml.save_project(mproj, &merr));
    std::ifstream mf(mproj);
    const std::string mtext((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    CHECK(mtext.find("\"materials\"") == std::string::npos);
    // an override that names a missing material is ignored with a warning
    std::string bad = mtext;
    bad.insert(bad.find("\"assets\""), "\"materials\": [{\"index\": 9999, \"roughness\": 0.5}, {\"index\": 1, \"roughness\": 0.33}],\n  ");
    { std::ofstream o(mproj, std::ios::trunc); o << bad; }
    Document mb;
    CHECK(mb.load_project(mproj, &merr));
    CHECK(mb.assets.materials[1].roughness == 0.33f && !mb.warnings().empty());
    // locked while simulating
    mb.begin_simulation();
    MaterialLook sl = look_of(mb.assets.materials[1]); sl.roughness = 0.7f;
    CHECK(!mb.set_material_look(1, sl) && mb.assets.materials[1].roughness == 0.33f);
    mb.end_simulation();
  }

  // ---- material graphs: library, assignment (undoable), project round trip with the .igmat files ------------------------------------------
  {
    Document gd;
    std::string gerr;
    matgraph::Graph g = matgraph::default_graph();
    const uint32_t c = g.add("Color", -200, 0);
    g.prop(c, "Value")->v = {0.f, 1.f, 0.f, 1.f};
    CHECK(g.connect(c, 0, g.output_node(), uint32_t(g.input_index(*g.find(g.output_node()), "BaseColor"))));
    const std::string gpath = (tmp / "graphs" / "green.igmat").generic_string();
    const uint32_t gi = gd.add_material_graph(gpath, g);
    CHECK(gi == 0 && gd.material_graph_files().size() == 1 && gd.assets.material_graphs.size() == 1 && gd.assets.material_graphs[0].compiled.ok);
    CHECK(gd.material_graph_files()[0].modified && gd.dirty());
    MaterialLook gl = look_of(gd.assets.materials[1]);
    gl.graph = 0;
    CHECK(gd.set_material_look(1, gl) && gd.assets.materials[1].graph == 0);
    gd.undo();
    CHECK(gd.assets.materials[1].graph == -1);
    gd.redo();
    CHECK(gd.assets.materials[1].graph == 0);
    gl.graph = 5;   // no such graph: none
    CHECK(gd.set_material_look(1, gl) && gd.assets.materials[1].graph == -1);
    gd.undo();
    // an edit recompiles (a new hash), and a broken graph keeps its errors
    const uint64_t h0 = gd.assets.material_graphs[0].compiled.hash;
    g.prop(c, "Value")->v = {1.f, 0.f, 0.f, 1.f};
    CHECK(gd.set_material_graph(0, g) && gd.assets.material_graphs[0].compiled.hash != h0);
    CHECK(!gd.set_material_graph(3, g));
    // saved with the project: the graph file first, then the list and the assignment
    const std::string gproj = (tmp / "graphs.ignis").string();
    CHECK(gd.save_project(gproj, &gerr));
    CHECK(std::filesystem::exists(gpath) && !gd.material_graph_files()[0].modified);
    Document gl2;
    CHECK(gl2.load_project(gproj, &gerr));
    CHECK(gl2.material_graph_files().size() == 1 && gl2.assets.material_graphs.size() == 1 && gl2.assets.materials[1].graph == 0);
    CHECK(gl2.assets.material_graphs[0].compiled.hash == gd.assets.material_graphs[0].compiled.hash && gl2.warnings().empty() && !gl2.dirty());
    uint32_t again = 9;
    CHECK(gl2.open_material_graph(gpath, &again) && again == 0 && gl2.material_graph_files().size() == 1);   // already open
    CHECK(!gl2.open_material_graph((tmp / "nope.igmat").string(), &again, &gerr) && !gerr.empty());
    // a missing graph file: the slot stays (indices hold), with a warning
    std::filesystem::remove(gpath);
    Document gm;
    CHECK(gm.load_project(gproj, &gerr));
    CHECK(gm.material_graph_files().size() == 1 && !gm.warnings().empty());
    gm.new_project();
    CHECK(gm.material_graph_files().empty() && gm.assets.material_graphs.empty());
  }

  // ---- material instances: per-material parameter values and texture overrides (undoable, saved by name) -------------------------------
  {
    Document id;
    std::string ierr;
    matgraph::Graph g = matgraph::default_graph();
    const uint32_t out = g.output_node();
    const uint32_t sp = g.add("ScalarParameter"), vp = g.add("VectorParameter"), tx = g.add("TextureSample");
    g.prop(sp, "Name")->s = "Gloss";
    g.prop(sp, "Value")->v = {0.25f, 0, 0, 0};
    g.prop(vp, "Name")->s = "Tint";
    g.prop(tx, "Name")->s = "Albedo";
    CHECK(g.connect(sp, 0, out, uint32_t(g.input_index(*g.find(out), "Roughness"))));
    CHECK(g.connect(vp, 0, out, uint32_t(g.input_index(*g.find(out), "Emissive"))));
    CHECK(g.connect(tx, 0, out, uint32_t(g.input_index(*g.find(out), "BaseColor"))));
    const uint32_t gi = id.add_material_graph((tmp / "inst" / "inst.igmat").generic_string(), g);
    CHECK(id.assets.material_graphs[gi].compiled.ok && id.assets.material_graphs[gi].compiled.params.size() == 3);
    for (uint32_t mi : {0u, 1u}) { MaterialLook l = look_of(id.assets.materials[mi]); l.graph = int32_t(gi); CHECK(id.set_material_look(mi, l)); }
    float v[4] = {0.9f, 0, 0, 0}, got[4];
    CHECK(!id.set_material_param(0, "Nope", v) && !id.set_material_param(0, "Albedo", v));
    CHECK(id.set_material_param(0, "Gloss", v));
    CHECK(get_graph_param(id.assets, 0, "Gloss", got) && got[0] == 0.9f);
    CHECK(get_graph_param(id.assets, 1, "Gloss", got) && got[0] == 0.25f);   // the other instance keeps the default
    CHECK(!id.set_material_param(0, "Gloss", v));                            // no change
    id.undo();
    CHECK(get_graph_param(id.assets, 0, "Gloss", got) && got[0] == 0.25f && id.assets.materials[0].graph_params.empty());
    id.redo();
    CHECK(get_graph_param(id.assets, 0, "Gloss", got) && got[0] == 0.9f);
    // a drag is one step
    const size_t depth = id.undo_depth();
    id.begin_edit("drag");
    for (int i = 1; i <= 4; ++i) { float t[4] = {0.1f * float(i), 0.2f, 0.3f, 1.f}; id.set_material_param(1, "Tint", t); }
    id.end_edit();
    CHECK(id.undo_depth() == depth + 1 && get_graph_param(id.assets, 1, "Tint", got) && std::fabs(got[0] - 0.4f) < 1e-6f);
    CHECK(id.set_material_texture(1, "Albedo", (tmp / "inst" / "rock.png").generic_string()) && !id.set_material_texture(1, "Gloss", "x.png"));
    // GraphTextures loads the override (a fake loader here) and writes its index into the block
    GraphTextures gt;
    int loads = 0;
    gt.set_loader([&](const std::string&, std::vector<uint8_t>* px, uint32_t* w, uint32_t* h) { ++loads; *w = *h = 2; px->assign(16, 200); return true; });
    const size_t tex0 = id.assets.textures.size();
    CHECK(gt.resolve(id.assets) == 1 && loads == 1 && id.assets.textures.size() == tex0 + 1);
    CHECK(get_graph_param(id.assets, 1, "Albedo", got) && int(got[0]) == int(tex0));
    CHECK(get_graph_param(id.assets, 0, "Albedo", got) && int(got[0]) == -1);   // no override, no default: white
    CHECK(gt.resolve(id.assets) == 0 && loads == 1);                            // nothing new
    gt.detach(id.assets);
    CHECK(id.assets.textures.size() == tex0);
    CHECK(gt.resolve(id.assets) == 1 && loads == 2);                            // loaded again after a detach
    gt.detach(id.assets);
    // saved by name, loaded back
    const std::string iproj = (tmp / "inst.ignis").string();
    CHECK(id.save_project(iproj, &ierr));
    Document il;
    CHECK(il.load_project(iproj, &ierr));
    CHECK(il.warnings().empty());
    CHECK(get_graph_param(il.assets, 0, "Gloss", got) && got[0] == 0.9f);
    CHECK(get_graph_param(il.assets, 1, "Gloss", got) && got[0] == 0.25f);
    CHECK(get_graph_param(il.assets, 1, "Tint", got) && std::fabs(got[0] - 0.4f) < 1e-6f);
    CHECK(il.assets.materials[1].graph_textures.count("Albedo") && il.assets.materials[1].graph_textures.at("Albedo") == (tmp / "inst" / "rock.png").lexically_normal().generic_string());
    CHECK(il.reset_material_params(1) && il.assets.materials[1].graph_params.empty() && il.assets.materials[1].graph_textures.empty());
    il.undo();
    CHECK(!il.assets.materials[1].graph_textures.empty());
    // another graph drops the instance values
    MaterialLook nl = look_of(il.assets.materials[0]);
    nl.graph = -1;
    CHECK(il.set_material_look(0, nl) && il.assets.materials[0].graph_params.empty());
  }

  // ---- prefabs spawned at run time (the script ABI's spawn_prefab) -------------------------------------------------------------------
  {
    Document pd;
    Transform rt; rt.position[0] = 5.f;
    const uint64_t crate = pd.create_entity("Crate", 0, &rt);
    pd.add_component(crate, pd.core.transform);   // (already there: no-op)
    Transform lt; lt.position[1] = 1.5f; lt.scale[0] = 2.f;
    const uint64_t lid = pd.create_mesh_entity("Lid", Document::kBuiltinSphere, crate, &lt);
    Collider col; col.shape = uint32_t(ColliderShape::Sphere); col.size[0] = 0.7f; col.layer = 4;
    pd.add_component(lid, pd.world.component<Collider>());
    pd.set_component(lid, pd.world.component<Collider>(), &col);
    MeshRenderer lmr = *pd.world.get<MeshRenderer>(pd.find(lid));
    lmr.material = 40;   // not in the runtime's tables: cleared
    pd.set_component(lid, pd.core.mesh_renderer, &lmr);
    std::string perr;
    const std::string ppath = (tmp / "crate.prefab").string();
    CHECK(pd.make_prefab(crate, ppath, &perr));

    IgnisWorld* cw = ignis_world_create();
    IgnisCore core{};
    CHECK(ignis_world_register_core(cw, &core) == IGNIS_OK);
    SceneAssets rassets;
    rassets.materials.push_back(MaterialData{});
    HostState hs;
    hs.assets = &rassets;
    hs.cworld = cw;
    IgnisHost host{};
    fill_host(host, hs);
    CHECK(host.size >= offsetof(IgnisHost, spawn_prefab) + sizeof(void*));
    IgnisTransform at{};
    at.position[0] = 1.f; at.position[1] = 2.f; at.position[2] = 3.f; at.rotation[3] = 1.f; at.scale[0] = at.scale[1] = at.scale[2] = 1.f;
    IgnisEntity out[8];
    CHECK(host.spawn_prefab(host.user, ppath.c_str(), &at, out, 8) == 2);
    World& rw = cpp_world(cw);
    const Entity root{out[0].index, out[0].generation}, kid{out[1].index, out[1].generation};
    CHECK(rw.alive(root) && rw.alive(kid) && std::strcmp(rw.get<Name>(root)->text, "Crate") == 0 && std::strcmp(rw.get<Name>(kid)->text, "Lid") == 0);
    CHECK(near(rw.get<Transform>(root)->position[0], 1.f) && near(rw.get<Transform>(root)->position[1], 2.f) && near(rw.get<Transform>(root)->position[2], 3.f));   // placed where asked, not at x = 5
    CHECK(rw.get<Parent>(kid) && rw.get<Parent>(kid)->entity == root && !rw.get<Parent>(root));
    CHECK(near(rw.get<Transform>(kid)->position[1], 1.5f) && near(rw.get<Transform>(kid)->scale[0], 2.f));   // local placement kept
    const Collider* kc = rw.get<Collider>(kid);
    CHECK(kc && kc->shape == uint32_t(ColliderShape::Sphere) && near(kc->size[0], 0.7f) && kc->layer == 4);
    const MeshRenderer* kmr = rw.get<MeshRenderer>(kid);
    CHECK(kmr && kmr->mesh == hs.primitive[IGNIS_PRIMITIVE_SPHERE] && kmr->mesh != kNoAsset && kmr->material == kNoAsset && !rassets.meshes.empty());
    CHECK(!rw.has<WorldMatrix>(root));   // runtime-only state is not copied
    // capped output, a second copy, a missing file and a damaged one
    IgnisEntity one[1];
    CHECK(host.spawn_prefab(host.user, ppath.c_str(), nullptr, one, 1) == 1 && rw.entity_count() >= 4);
    const size_t before = rw.entity_count();
    CHECK(host.spawn_prefab(host.user, (tmp / "missing.prefab").string().c_str(), &at, out, 8) == 0);
    const std::string bad = (tmp / "bad.prefab").string();
    { std::ofstream o(bad); o << "{\"format\":\"ignis-prefab\",\"entities\":[{\"pid\":1},{\"pid\":2,\"parent\":9}]}"; }
    CHECK(host.spawn_prefab(host.user, bad.c_str(), &at, out, 8) == 0 && rw.entity_count() == before);   // nothing left behind
    // ---- inverse kinematics through the host ABI ----
    CHECK(host.size >= offsetof(IgnisHost, ik_remove) + sizeof(void*));
    {
      const Entity ra = rw.create(Transform{});
      Transform bt; bt.position[0] = 1.f;
      const Entity rb = rw.create(bt, Parent{ra});
      const Entity rc = rw.create(bt, Parent{rb});
      propagate_transforms(rw);
      IgnisIkTwoBone chain{};
      chain.root = {ra.index, ra.generation}; chain.mid = {rb.index, rb.generation}; chain.end = {rc.index, rc.generation};
      chain.target[0] = 1.f; chain.target[1] = 1.f; chain.weight = 1.f;
      const uint32_t h = host.ik_add_two_bone(host.user, &chain);
      CHECK(h != 0);
      hs.ik.apply(rw);
      const WorldMatrix* wm = rw.get<WorldMatrix>(rc);
      CHECK(near(wm->m.m[12], 1.f, 5e-3f) && near(wm->m.m[13], 1.f, 5e-3f));
      const float moved[3] = {0.f, 1.5f, 0.f};
      CHECK(host.ik_set_target(host.user, h, moved, nullptr, -1.f) == IGNIS_OK && host.ik_set_target(host.user, 999, moved, nullptr, -1.f) != IGNIS_OK);
      hs.ik.apply(rw);
      CHECK(near(rw.get<WorldMatrix>(rc)->m.m[13], 1.5f, 5e-3f));
      const float look[3] = {0.f, 0.f, -5.f};
      CHECK(host.ik_add_look_at(host.user, {ra.index, ra.generation}, look, nullptr, 1.f, 0.f) != 0);
      CHECK(host.ik_add_look_at(host.user, {9999, 1}, look, nullptr, 1.f, 0.f) == 0);   // dead entity
      CHECK(host.ik_remove(host.user, h) == IGNIS_OK && host.ik_remove(host.user, h) != IGNIS_OK);
      chain.root = {9999, 1};
      CHECK(host.ik_add_two_bone(host.user, &chain) == 0);
    }
    ignis_world_destroy(cw);
  }

  // ---- camera bookmarks are saved with the project ----------------------------------------------------------------------------------
  {
    Document bd;
    CHECK(!bd.dirty());
    CameraBookmark cb;
    cb.name = "Overview"; cb.position[0] = 1.f; cb.position[1] = 2.f; cb.position[2] = 3.f; cb.yaw = 0.5f; cb.pitch = -0.25f;
    bd.add_bookmark(cb);
    CHECK(bd.dirty());   // changes the project, though not undoable
    cb.name = "Door";
    bd.add_bookmark(cb);
    const std::string bp = (tmp / "bm.ignis").string();
    std::string berr;
    CHECK(bd.save_project(bp, &berr));
    Document bl;
    CHECK(bl.load_project(bp, &berr) && bl.bookmarks.size() == 2 && !bl.dirty());
    CHECK(bl.bookmarks[0].name == "Overview" && bl.bookmarks[0].position[2] == 3.f && bl.bookmarks[0].yaw == 0.5f && bl.bookmarks[0].pitch == -0.25f && bl.bookmarks[1].name == "Door");
    bl.remove_bookmark(0);
    CHECK(bl.bookmarks.size() == 1 && bl.bookmarks[0].name == "Door" && bl.dirty());
    bl.remove_bookmark(7);   // out of range: ignored
    CHECK(bl.bookmarks.size() == 1);
    bl.new_project();
    CHECK(bl.bookmarks.empty());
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
