#include "scene/scene.h"

#include <algorithm>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace ignis {
namespace {

uint32_t type_size(FieldType t) {
  switch (t) {
    case FieldType::Bool: case FieldType::I8: case FieldType::U8: return 1;
    case FieldType::I16: case FieldType::U16: return 2;
    case FieldType::I32: case FieldType::U32: case FieldType::F32: return 4;
    case FieldType::I64: case FieldType::U64: case FieldType::F64: return 8;
    case FieldType::Entity: return 8;  // struct Entity { uint32 index; uint32 generation; }
    case FieldType::String: return 1;  // per char; FieldDesc::count is the capacity
  }
  return 0;
}
uint32_t type_align(FieldType t) { return t == FieldType::Entity ? 4 : type_size(t); }

template <class T>
T load(const std::byte* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
template <class T>
void store(std::byte* p, T v) { std::memcpy(p, &v, sizeof v); }

// Shortest decimal that reads back as the same float, so files show 0.1 rather than 0.10000000149011612.
double float_to_json(float f) {
  if (!std::isfinite(f)) return 0;
  char b[32];
  for (int prec = 1; prec <= 9; ++prec) {
    std::snprintf(b, sizeof b, "%.*g", prec, double(f));
    if (std::strtof(b, nullptr) == f) break;
  }
  return std::strtod(b, nullptr);
}

struct Ctx {
  const std::string& comp;
  const std::string& field;
  [[noreturn]] void fail(const std::string& m) const { throw SceneError("scene: " + comp + "." + field + ": " + m); }
};

double need_number(const json::Value& v, const Ctx& c) {
  if (!v.is_number()) c.fail("expected a number");
  return v.as_number();
}

template <class T>
void store_int(std::byte* p, const json::Value& v, const Ctx& c) {
  double d = need_number(v, c);
  if (d != std::floor(d)) c.fail("expected an integer");
  if (d < double(std::numeric_limits<T>::min()) || d > double(std::numeric_limits<T>::max()))
    c.fail("value out of range");
  if constexpr (sizeof(T) == 8) {  // doubles can't represent the 64-bit range exactly; reject the unsafe zone
    if (std::fabs(d) > 9007199254740992.0) c.fail("64-bit value beyond 2^53 is not representable in JSON numbers");
  }
  store<T>(p, static_cast<T>(d));
}

template <class T>
json::Value load_int(const std::byte* p) { return json::Value(double(load<T>(p))); }

}  // namespace

ComponentId SceneSchema::add(World& world, const std::string& name, uint32_t size, uint32_t align, std::vector<FieldDesc> fields) {
  return add_id(world.register_component(name, size, align), size, name, std::move(fields));
}

ComponentId SceneSchema::add_id(ComponentId id, uint32_t size, const std::string& name, std::vector<FieldDesc> fields) {
  std::vector<std::pair<uint32_t, uint32_t>> spans;
  for (auto& f : fields) {
    if (f.name.empty() || f.count == 0) throw SceneError("scene schema " + name + ": bad field declaration");
    uint32_t sz = type_size(f.type) * f.count;
    if (uint64_t(f.offset) + sz > size) throw SceneError("scene schema " + name + "." + f.name + ": field exceeds component size");
    if (f.offset % type_align(f.type)) throw SceneError("scene schema " + name + "." + f.name + ": misaligned field");
    for (auto& [o, s] : spans)
      if (f.offset < o + s && o < f.offset + sz) throw SceneError("scene schema " + name + "." + f.name + ": overlaps another field");
    spans.emplace_back(f.offset, sz);
    for (auto& g : fields)
      if (&g != &f && g.name == f.name) throw SceneError("scene schema " + name + ": duplicate field " + f.name);
  }
  for (auto& e : entries_) {
    if (e.name == name && e.id != id) throw SceneError("scene schema: name '" + name + "' already bound to another component");
    if (e.id == id) { e.name = name; e.fields = std::move(fields); return id; }
  }
  entries_.push_back({id, name, std::move(fields), {}});
  return id;
}

void SceneSchema::set_defaults(ComponentId id, const void* bytes, size_t size) {
  for (auto& e : entries_)
    if (e.id == id) { e.defaults.assign(static_cast<const std::byte*>(bytes), static_cast<const std::byte*>(bytes) + size); return; }
}

const std::vector<std::byte>* SceneSchema::defaults(ComponentId id) const {
  for (auto& e : entries_)
    if (e.id == id) return e.defaults.empty() ? nullptr : &e.defaults;
  return nullptr;
}

const std::string& SceneSchema::name_of(ComponentId id) const {
  static const std::string none;
  for (auto& e : entries_)
    if (e.id == id) return e.name;
  return none;
}

const std::vector<FieldDesc>* SceneSchema::fields(ComponentId id) const {
  for (auto& e : entries_)
    if (e.id == id) return &e.fields;
  return nullptr;
}

ComponentId SceneSchema::find(const std::string& name) const {
  for (auto& e : entries_)
    if (e.name == name) return e.id;
  return kInvalidComponent;
}

json::Value scene_to_json(World& world, const SceneSchema& schema, const SaveOptions& opt) {
  std::vector<Entity> order;
  world.for_each_entity([&](Entity e) {
    for (ComponentId c : opt.skip_entities_with)
      if (world.has_raw(e, c)) return;
    order.push_back(e);
  });
  std::unordered_map<uint64_t, uint32_t> index;  // (index,generation) -> position in file
  auto key = [](Entity e) { return (uint64_t(e.generation) << 32) | e.index; };
  for (uint32_t i = 0; i < order.size(); ++i) index[key(order[i])] = i;

  json::Value doc = json::Value::object();
  doc.set("format", "ignis-scene");
  doc.set("version", 1);
  json::Value ents = json::Value::array();
  for (Entity e : order) {
    json::Value comps = json::Value::object();
    for (ComponentId id : world.components_of(e)) {
      if (std::find(opt.skip.begin(), opt.skip.end(), id) != opt.skip.end()) continue;
      const ComponentInfo& info = world.info(id);
      const auto* fields = schema.fields(id);
      if (!fields) {
        if (opt.allow_unschematized) continue;
        throw SceneError("scene: component '" + info.name + "' has no schema (set allow_unschematized to skip it)");
      }
      const std::byte* base = static_cast<const std::byte*>(world.get_raw(e, id));
      json::Value obj = json::Value::object();
      for (auto& f : *fields) {
        auto one = [&](const std::byte* p) -> json::Value {
          switch (f.type) {
            case FieldType::Bool: return json::Value(load<uint8_t>(p) != 0);
            case FieldType::I8: return load_int<int8_t>(p);
            case FieldType::U8: return load_int<uint8_t>(p);
            case FieldType::I16: return load_int<int16_t>(p);
            case FieldType::U16: return load_int<uint16_t>(p);
            case FieldType::I32: return load_int<int32_t>(p);
            case FieldType::U32: return load_int<uint32_t>(p);
            case FieldType::I64: return load_int<int64_t>(p);
            case FieldType::U64: return load_int<uint64_t>(p);
            case FieldType::F32: return json::Value(float_to_json(load<float>(p)));
            case FieldType::F64: return json::Value(load<double>(p));
            case FieldType::Entity: {
              Entity t{load<uint32_t>(p), load<uint32_t>(p + 4)};
              auto it = world.alive(t) ? index.find(key(t)) : index.end();
              return it == index.end() ? json::Value() : json::Value(double(it->second));
            }
            case FieldType::String: break;  // handled below
          }
          return json::Value();
        };
        if (f.type == FieldType::String) {
          const char* c = reinterpret_cast<const char*>(base + f.offset);
          obj.set(f.name, json::Value(std::string(c, strnlen(c, f.count))));
        } else if (f.count == 1) obj.set(f.name, one(base + f.offset));
        else {
          json::Value arr = json::Value::array();
          for (uint32_t k = 0; k < f.count; ++k) arr.push(one(base + f.offset + k * type_size(f.type)));
          obj.set(f.name, std::move(arr));
        }
      }
      comps.set(schema.name_of(id), std::move(obj));
    }
    json::Value ent = json::Value::object();
    ent.set("components", std::move(comps));
    ents.push(std::move(ent));
  }
  doc.set("entities", std::move(ents));
  if (opt.render) doc.set("render", render_settings_to_json(*opt.render));
  return doc;
}

std::string scene_to_string(World& world, const SceneSchema& schema, int indent, const SaveOptions& opt) {
  return scene_to_json(world, schema, opt).dump(indent);
}

std::vector<Entity> scene_from_json(World& world, const SceneSchema& schema, const json::Value& doc, RenderSettings* render,
                                    bool* render_found) {
  if (render_found) *render_found = false;
  if (!doc.is_object()) throw SceneError("scene: root must be an object");
  if (const auto* fmt = doc.find("format"); fmt && (!fmt->is_string() || fmt->as_string() != "ignis-scene"))
    throw SceneError("scene: unrecognised format");
  const auto* ver = doc.find("version");
  if (!ver || !ver->is_number()) throw SceneError("scene: missing version");
  if (ver->as_number() != 1) throw SceneError("scene: unsupported version " + std::to_string(int(ver->as_number())));
  const auto* ents = doc.find("entities");
  if (!ents || !ents->is_array()) throw SceneError("scene: missing 'entities' array");

  RenderSettings parsed;  // validated before any entity exists; applied only on success
  const auto* rb = doc.find("render");
  if (rb && render) {
    parsed = *render;
    render_settings_from_json(*rb, parsed);
  } else if (rb && !rb->is_object()) throw SceneError("scene: 'render' must be an object");

  std::vector<Entity> created;
  try {
    const auto& list = ents->as_array();
    for (size_t i = 0; i < list.size(); ++i) created.push_back(world.create());  // first pass so references can point forward

    for (size_t i = 0; i < list.size(); ++i) {
      if (!list[i].is_object()) throw SceneError("scene: entity " + std::to_string(i) + " must be an object");
      const auto* comps = list[i].find("components");
      if (!comps) continue;
      if (!comps->is_object()) throw SceneError("scene: entity " + std::to_string(i) + ": 'components' must be an object");
      for (auto& [cname, cval] : comps->as_object()) {
        ComponentId id = schema.find(cname);
        if (id == kInvalidComponent) throw SceneError("scene: entity " + std::to_string(i) + ": unknown component '" + cname + "'");
        if (!cval.is_object()) throw SceneError("scene: " + cname + ": expected an object");
        const auto& fields = *schema.fields(id);
        std::vector<std::byte> buf(world.info(id).size, std::byte{0});
        if (const auto* def = schema.defaults(id); def && def->size() == buf.size()) buf = *def;
        for (auto& [fname, fval] : cval.as_object()) {
          const FieldDesc* fd = nullptr;
          for (auto& f : fields) if (f.name == fname) fd = &f;
          if (!fd) throw SceneError("scene: " + cname + ": unknown field '" + fname + "'");
          Ctx c{cname, fname};
          auto put = [&](std::byte* p, const json::Value& v) {
            switch (fd->type) {
              case FieldType::Bool: if (!v.is_bool()) c.fail("expected true/false"); store<uint8_t>(p, v.as_bool()); break;
              case FieldType::I8: store_int<int8_t>(p, v, c); break;
              case FieldType::U8: store_int<uint8_t>(p, v, c); break;
              case FieldType::I16: store_int<int16_t>(p, v, c); break;
              case FieldType::U16: store_int<uint16_t>(p, v, c); break;
              case FieldType::I32: store_int<int32_t>(p, v, c); break;
              case FieldType::U32: store_int<uint32_t>(p, v, c); break;
              case FieldType::I64: store_int<int64_t>(p, v, c); break;
              case FieldType::U64: store_int<uint64_t>(p, v, c); break;
              case FieldType::F32: store<float>(p, static_cast<float>(need_number(v, c))); break;
              case FieldType::F64: store<double>(p, need_number(v, c)); break;
              case FieldType::Entity: {
                Entity t{};  // invalid by default (null)
                if (!v.is_null()) {
                  double d = need_number(v, c);
                  if (d != std::floor(d) || d < 0 || d >= double(created.size())) c.fail("entity reference out of range");
                  t = created[size_t(d)];
                }
                store<uint32_t>(p, t.index);
                store<uint32_t>(p + 4, t.generation);
                break;
              }
              case FieldType::String: break;  // handled below
            }
          };
          if (fd->type == FieldType::String) {
            if (!fval.is_string()) c.fail("expected a string");
            const std::string& str = fval.as_string();
            if (str.size() >= fd->count) c.fail("string too long (capacity " + std::to_string(fd->count - 1) + " bytes)");
            std::memcpy(buf.data() + fd->offset, str.data(), str.size());
          } else if (fd->count == 1) put(buf.data() + fd->offset, fval);
          else {
            if (!fval.is_array() || fval.as_array().size() != fd->count)
              c.fail("expected an array of " + std::to_string(fd->count));
            for (uint32_t k = 0; k < fd->count; ++k) put(buf.data() + fd->offset + k * type_size(fd->type), fval.as_array()[k]);
          }
        }
        world.add_raw(created[i], id, buf.data());
      }
    }
    // Entity fields not present in the file default to zeroed memory (= index 0), which is a live entity; normalise
    // omitted entity fields to "invalid" so a missing reference is never silently aliased to entity 0.
    for (size_t i = 0; i < list.size(); ++i) {
      for (ComponentId id : world.components_of(created[i])) {
        const auto* fields = schema.fields(id);
        if (!fields) continue;
        const auto* comps = list[i].find("components");
        const auto* cv = comps ? comps->find(schema.name_of(id)) : nullptr;
        for (auto& f : *fields) {
          if (f.type != FieldType::Entity || (cv && cv->find(f.name))) continue;
          std::byte* base = static_cast<std::byte*>(world.get_raw(created[i], id));
          for (uint32_t k = 0; k < f.count; ++k) {
            store<uint32_t>(base + f.offset + k * 8, ~0u);
            store<uint32_t>(base + f.offset + k * 8 + 4, 0);
          }
        }
      }
    }
  } catch (...) {
    for (Entity e : created) if (world.alive(e)) world.destroy(e);
    throw;
  }
  if (rb && render) {
    *render = parsed;
    if (render_found) *render_found = true;
  }
  return created;
}

std::vector<Entity> scene_from_string(World& world, const SceneSchema& schema, const std::string& text, RenderSettings* render,
                                      bool* render_found) {
  try {
    return scene_from_json(world, schema, json::Value::parse(text), render, render_found);
  } catch (const json::ParseError& e) {
    throw SceneError(e.what());
  }
}

bool save_scene_file(World& world, const SceneSchema& schema, const std::string& path, const SaveOptions& opt) {
  std::string text = scene_to_string(world, schema, 2, opt);
  std::ofstream f(path, std::ios::binary);
  if (!f) return false;
  f << text;
  return bool(f);
}

std::vector<Entity> load_scene_file(World& world, const SceneSchema& schema, const std::string& path, RenderSettings* render,
                                    bool* render_found) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw SceneError("scene: cannot open " + path);
  std::stringstream ss;
  ss << f.rdbuf();
  return scene_from_string(world, schema, ss.str(), render, render_found);
}

}  // namespace ignis
