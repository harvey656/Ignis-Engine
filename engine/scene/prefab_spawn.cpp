#include "scene/prefab_spawn.h"

#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include "scene/json.h"

namespace ignis {
namespace {

bool from_hex(const std::string& s, std::vector<std::byte>* out) {
  if (s.size() % 2) return false;
  auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
  out->resize(s.size() / 2);
  for (size_t i = 0; i < out->size(); ++i) {
    const int a = nib(s[i * 2]), b = nib(s[i * 2 + 1]);
    if (a < 0 || b < 0) return false;
    (*out)[i] = std::byte(a * 16 + b);
  }
  return true;
}

// The editor's bookkeeping and per-frame components are never copied into a spawned entity.
bool skipped(const std::string& name) {
  return name == "Uid" || name == "WorldMatrix" || name == "Parent" || name == "PrefabLink" || name == "PrefabInstance" || name == "GltfNode";
}

struct Parsed {
  uint64_t pid = 0, parent = 0;
  std::string mesh_name;
  std::vector<std::pair<ComponentId, std::vector<std::byte>>> comps;
};

}  // namespace

bool spawn_prefab_text(World& world, const SceneSchema& schema, const CoreComponents& core, const std::string& text, const PrefabSpawnOptions& options,
                       std::vector<Entity>* created, std::string* error) {
  auto fail = [&](const std::string& m) {
    if (error) *error = m;
    return false;
  };
  json::Value doc;
  try { doc = json::Value::parse(text); } catch (const std::exception& e) { return fail(std::string("bad prefab file: ") + e.what()); }
  const json::Value* fmt = doc.is_object() ? doc.find("format") : nullptr;
  const json::Value* ents = doc.is_object() ? doc.find("entities") : nullptr;
  if (!fmt || !fmt->is_string() || fmt->as_string() != "ignis-prefab" || !ents || !ents->is_array()) return fail("not an ignis prefab");
  if (ents->as_array().empty()) return fail("prefab is empty");
  if (ents->as_array().size() > 100000) return fail("prefab is too large");

  // parse everything first, so a bad file creates nothing
  std::vector<Parsed> list;
  std::map<uint64_t, size_t> index_of;
  for (const json::Value& e : ents->as_array()) {
    const json::Value* pid = e.is_object() ? e.find("pid") : nullptr;
    if (!pid || !pid->is_number()) return fail("bad prefab entity");
    Parsed p;
    p.pid = uint64_t(pid->as_number());
    if (index_of.count(p.pid)) return fail("duplicate prefab entity");
    if (const json::Value* v = e.find("parent"); v && v->is_number()) p.parent = uint64_t(v->as_number());
    if (p.parent && !index_of.count(p.parent)) return fail("prefab entity listed before its parent");
    if (list.empty() && p.parent) return fail("first prefab entity must be the root");
    if (const json::Value* v = e.find("mesh_name"); v && v->is_string()) p.mesh_name = v->as_string();
    const json::Value* comps = e.find("components");
    if (comps && comps->is_object())
      for (const auto& [name, hex] : comps->as_object()) {
        if (skipped(name)) continue;
        const ComponentId c = schema.find(name);
        std::vector<std::byte> bytes;
        if (c == kInvalidComponent || !schema.fields(c) || !hex.is_string() || !from_hex(hex.as_string(), &bytes) || bytes.size() != world.info(c).size) continue;
        p.comps.push_back({c, std::move(bytes)});
      }
    index_of[p.pid] = list.size();
    list.push_back(std::move(p));
  }

  std::vector<Entity> made(list.size());
  for (size_t i = 0; i < list.size(); ++i) made[i] = world.create();
  for (size_t i = 0; i < list.size(); ++i) {
    Parsed& p = list[i];
    const Entity e = made[i];
    bool has_transform = false, has_name = false;
    for (auto& [c, bytes] : p.comps) {
      if (c == core.transform) {
        has_transform = true;
        if (i == 0) { std::memcpy(bytes.data(), &options.root, sizeof(Transform)); }
      }
      if (c == core.name) has_name = true;
      // portable entity fields hold pids: point them at the new entities
      for (const FieldDesc& f : *schema.fields(c)) {
        if (f.type != FieldType::Entity) continue;
        for (uint32_t k = 0; k < f.count; ++k) {
          uint64_t pid;
          std::memcpy(&pid, bytes.data() + f.offset + size_t(k) * 8, 8);
          const auto it = index_of.find(pid);
          const Entity target = it != index_of.end() ? made[it->second] : Entity{};
          std::memcpy(bytes.data() + f.offset + size_t(k) * 8, &target, 8);
        }
      }
      if (c == core.mesh_renderer) {
        MeshRenderer mr;
        std::memcpy(&mr, bytes.data(), sizeof mr);
        if (mr.mesh != kNoAsset) mr.mesh = options.meshes ? options.meshes(mr.mesh < 3 ? mr.mesh : kNoAsset, p.mesh_name) : (mr.mesh < 3 ? mr.mesh : kNoAsset);
        if (mr.material != kNoAsset && mr.material >= options.material_count) mr.material = kNoAsset;
        std::memcpy(bytes.data(), &mr, sizeof mr);
      }
      world.add_raw(e, c, bytes.data());
    }
    if (!has_transform) world.add(e, i == 0 ? options.root : Transform{});
    (void)has_name;
    if (i == 0) { if (options.parent.valid() && world.alive(options.parent)) world.add(e, Parent{options.parent}); }
    else world.add(e, Parent{made[index_of[p.parent ? p.parent : list[0].pid]]});
  }
  if (created) *created = made;
  return true;
}

bool spawn_prefab_file(World& world, const SceneSchema& schema, const CoreComponents& core, const std::string& path, const PrefabSpawnOptions& options,
                       std::vector<Entity>* created, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open " + path;
    return false;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  return spawn_prefab_text(world, schema, core, ss.str(), options, created, error);
}

}  // namespace ignis
