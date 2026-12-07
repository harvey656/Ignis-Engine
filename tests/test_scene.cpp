#include <cstdio>
#include <cstring>

#include "check.h"
#include "scene/scene.h"
using namespace ignis;

struct Transform { float pos[3]; float scale; };
struct Parent { Entity parent; };
struct Stats { int32_t hp; uint8_t alive; uint8_t pad[3]; double mass; uint64_t id; };

static SceneSchema make_schema(World& w) {
  SceneSchema s;
  s.add<Transform>(w, "Transform", {{"pos", FieldType::F32, 0, 3}, {"scale", FieldType::F32, 12}});
  s.add<Parent>(w, "Parent", {{"parent", FieldType::Entity, 0}});
  s.add<Stats>(w, "Stats", {{"hp", FieldType::I32, 0}, {"alive", FieldType::Bool, 4}, {"mass", FieldType::F64, 8}, {"id", FieldType::U64, 16}});
  return s;
}

static bool throws(World& w, const SceneSchema& s, const char* text) {
  size_t before = w.entity_count();
  try { scene_from_string(w, s, text); } catch (const SceneError&) { return w.entity_count() == before; }
  return false;
}

int main() {
  // json basics
  {
    auto v = json::Value::parse(R"({"a":[1,2.5,-3e2,true,null,"x\n\u00e9"],"b":{}})");
    CHECK(v.find("a")->as_array().size() == 6);
    CHECK(v.find("a")->as_array()[2].as_number() == -300);
    CHECK(v.find("a")->as_array()[5].as_string() == "x\n\xc3\xa9");
    auto round = json::Value::parse(v.dump());
    CHECK(round.dump() == v.dump());
    for (const char* bad : {"", "{", "[1,]", "{\"a\":}", "tru", "[1] x", "\"\\q\"", "{1:2}"}) {
      bool threw = false;
      try { json::Value::parse(bad); } catch (const json::ParseError&) { threw = true; }
      CHECK(threw);
    }
  }

  // round trip
  World a;
  SceneSchema sa = make_schema(a);
  Entity root = a.create(Transform{{1, 2.5f, -3}, 1}, Stats{100, 1, {}, 0.1, 0x1234567890ULL});
  Entity kid = a.create(Transform{{0.1f, 0, 0}, 2}, Parent{root});
  Entity orphan = a.create(Parent{Entity{}});
  (void)kid; (void)orphan;
  std::string text = scene_to_string(a, sa);
  CHECK(text.find("0.1") != std::string::npos && text.find("0.10000") == std::string::npos);  // shortest float repr

  World b;
  SceneSchema sb = make_schema(b);
  auto ents = scene_from_string(b, sb, text);
  CHECK(ents.size() == 3 && b.entity_count() == 3);
  CHECK(scene_to_string(b, sb) == text);  // stable round trip

  size_t parents = 0, stats = 0;
  b.each<Transform>([&](Entity e, Transform& t) {
    if (b.has<Parent>(e)) {
      CHECK(t.pos[0] == 0.1f && t.scale == 2);
      Entity p = b.get<Parent>(e)->parent;
      CHECK(b.alive(p) && b.get<Transform>(p)->pos[1] == 2.5f);
      ++parents;
    }
  });
  b.each<Stats>([&](Entity, Stats& s) { CHECK(s.hp == 100 && s.alive == 1 && s.mass == 0.1 && s.id == 0x1234567890ULL); ++stats; });
  CHECK(parents == 1 && stats == 1);
  b.each<Parent>([&](Entity, Parent& p) { if (!b.get<Transform>(p.parent)) CHECK(!p.parent.valid() || !b.has<Transform>(p.parent)); });

  // additive load + forward reference + omitted fields
  World c;
  SceneSchema sc = make_schema(c);
  c.create(Transform{});
  auto ce = scene_from_string(c, sc, R"({"format":"ignis-scene","version":1,"entities":[
      {"components":{"Parent":{"parent":1}}},{"components":{"Transform":{"scale":4}}},{"components":{"Parent":{}}}]})");
  CHECK(ce.size() == 3 && c.entity_count() == 4);
  CHECK(c.get<Parent>(ce[0])->parent == ce[1]);
  CHECK(c.get<Transform>(ce[1])->scale == 4 && c.get<Transform>(ce[1])->pos[0] == 0);
  CHECK(!c.get<Parent>(ce[2])->parent.valid());  // omitted entity field is invalid, not entity 0

  // errors leave the world untouched
  World d;
  SceneSchema sd = make_schema(d);
  CHECK(throws(d, sd, "not json"));
  CHECK(throws(d, sd, R"({"version":2,"entities":[]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Nope":{}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Transform":{"bogus":1}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Transform":{"pos":[1,2]}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Transform":{"scale":"x"}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Stats":{"hp":3000000000}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Stats":{"hp":1.5}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Parent":{"parent":5}}}]})"));
  CHECK(throws(d, sd, R"({"version":1,"entities":[{"components":{"Transform":{}}},{"components":{"Parent":{"parent":-1}}}]})"));

  // schema validation + unschematized components
  bool bad = false;
  try { sd.add(d, "Bad", 4, 4, {{"x", FieldType::F32, 2}}); } catch (const SceneError&) { bad = true; }
  CHECK(bad);
  bad = false;
  try { sd.add(d, "Bad2", 8, 4, {{"x", FieldType::F64, 0}, {"y", FieldType::F32, 4}}); } catch (const SceneError&) { bad = true; }
  CHECK(bad);
  struct Tag { int x; };
  d.create(Tag{1});
  bad = false;
  try { scene_to_string(d, sd); } catch (const SceneError&) { bad = true; }
  CHECK(bad);
  SaveOptions skip; skip.allow_unschematized = true;
  CHECK(scene_to_string(d, sd, 2, skip).find("entities") != std::string::npos);

  // file io
  CHECK(save_scene_file(a, sa, "test_scene_out.json"));
  World f;
  SceneSchema sf = make_schema(f);
  CHECK(load_scene_file(f, sf, "test_scene_out.json").size() == 3);
  std::remove("test_scene_out.json");
  std::puts("scene OK");
}
