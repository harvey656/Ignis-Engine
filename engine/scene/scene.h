// JSON scene (de)serialization for the ECS.
//
// Components are raw bytes, so each serializable component declares a schema: named, typed fields at byte offsets.
// Schemas are plain data, so any language binding can register them (not just C++ with reflection).
//
//   {
//     "format": "ignis-scene", "version": 1,
//     "entities": [
//       { "components": { "Transform": { "pos": [0, 1, 2], "scale": 1 }, "Parent": { "entity": 0 } } }
//     ]
//   }
//
// Entity-valued fields are stored as an index into the "entities" array (null = invalid entity) and remapped on load.
// Missing fields load as the component's C++ default (`T{}`) when it was registered through the typed add<T>, and as zero when it was registered by
// size (e.g. through the C ABI); unknown components/fields, type/range errors and bad entity references throw SceneError.
// Entities are written grouped by archetype, so order is stable for a given world but not creation order.
#pragma once
#include <cstddef>
#include <string>
#include <type_traits>
#include <vector>

#include "core/ecs.h"
#include "scene/json.h"
#include "scene/render_settings.h"

namespace ignis {

struct SceneError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// String: a fixed char array of `count` bytes (so count is the capacity incl. the NUL terminator), stored in JSON as a
// string. Longer strings are rejected on load; bytes after the NUL are zeroed.
enum class FieldType : uint8_t { Bool, I8, U8, I16, U16, I32, U32, I64, U64, F32, F64, Entity, String };

struct FieldDesc {
  std::string name;
  FieldType type;
  uint32_t offset;  // bytes from start of the component
  uint32_t count = 1;  // >1 => JSON array of fixed length (String: byte capacity)
};

class SceneSchema {
public:
  // Registers (or looks up) the component `name` in `world` with this layout and records its fields.
  // Fields must lie within `size`, be naturally aligned, and not overlap.
  ComponentId add(World& world, const std::string& name, uint32_t size, uint32_t align, std::vector<FieldDesc> fields);

  // Typed convenience: binds the world's component<T>() id (the one create/add/get use) to the scene name `name`.
  template <class T>
  ComponentId add(World& world, const std::string& name, std::vector<FieldDesc> fields) {
    const ComponentId id = add_id(world.component<T>(), world.info(world.component<T>()).size, name, std::move(fields));
    static_assert(std::is_trivially_copyable_v<T>);
    const T def{};
    set_defaults(id, &def, sizeof(T));
    return id;
  }
  // The bytes a component starts from before a scene's fields are applied (zeroes when never set).
  void set_defaults(ComponentId id, const void* bytes, size_t size);
  const std::vector<std::byte>* defaults(ComponentId id) const;

  // Binds an already-registered component id to a scene name and field layout.
  ComponentId add_id(ComponentId id, uint32_t size, const std::string& name, std::vector<FieldDesc> fields);

  const std::vector<FieldDesc>* fields(ComponentId id) const;
  const std::string& name_of(ComponentId id) const;
  ComponentId find(const std::string& name) const;  // kInvalidComponent if unknown

private:
  struct Entry { ComponentId id; std::string name; std::vector<FieldDesc> fields; std::vector<std::byte> defaults; };
  std::vector<Entry> entries_;
};

struct SaveOptions {
  bool allow_unschematized = false;  // true: components without a schema are skipped instead of throwing
  std::vector<ComponentId> skip;     // components never written (derived data such as WorldMatrix)
  std::vector<ComponentId> skip_entities_with;  // entities carrying any of these are left out entirely (generated entities, e.g. terrain chunks)
  const RenderSettings* render = nullptr;  // not owned; when set, written as the document's top-level "render" block
};

json::Value scene_to_json(World& world, const SceneSchema& schema, const SaveOptions& = {});
std::string scene_to_string(World& world, const SceneSchema& schema, int indent = 2, const SaveOptions& = {});

// Creates the scene's entities in `world` (additive; existing entities are untouched). Returns the new entities in
// file order. On error nothing is left behind: entities created so far are destroyed before the throw.
// An optional top-level "render" block is applied on top of *render when it is given (and left alone when the block is
// absent); `*render_found` (optional) tells which. A bad block throws like any other error, with no entities left behind.
std::vector<Entity> scene_from_json(World& world, const SceneSchema& schema, const json::Value& doc, RenderSettings* render = nullptr,
                                    bool* render_found = nullptr);
std::vector<Entity> scene_from_string(World& world, const SceneSchema& schema, const std::string& text, RenderSettings* render = nullptr,
                                      bool* render_found = nullptr);

bool save_scene_file(World& world, const SceneSchema& schema, const std::string& path, const SaveOptions& = {});
std::vector<Entity> load_scene_file(World& world, const SceneSchema& schema, const std::string& path, RenderSettings* render = nullptr,
                                    bool* render_found = nullptr);

}  // namespace ignis
