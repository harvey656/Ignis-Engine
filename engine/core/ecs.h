// Ignis ECS: archetype-based, column (SoA) storage, type-erased so the C ABI
// can register components from any language.
//
// Rules (v0):
//  * Components must be trivially copyable, alignment <= 16.
//  * Structural changes (create/destroy/add/remove) are not allowed while
//    iterating with each()/each_parallel(); this is asserted in debug builds.
#pragma once
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include "core/jobs.h"

namespace ignis {

using ComponentId = uint32_t;
constexpr ComponentId kInvalidComponent = ~0u;

struct Entity {
  uint32_t index = ~0u;
  uint32_t generation = 0;
  bool valid() const { return index != ~0u; }
  friend bool operator==(Entity a, Entity b) { return a.index == b.index && a.generation == b.generation; }
  friend bool operator!=(Entity a, Entity b) { return !(a == b); }
};

struct ComponentInfo {
  ComponentId id = kInvalidComponent;
  uint32_t size = 0;
  uint32_t align = 1;
  std::string name;
};

class Archetype {
public:
  const std::vector<ComponentId>& key() const { return key_; }
  size_t size() const { return entities_.size(); }
  bool has(ComponentId id) const { return column_of(id) >= 0; }
  const std::vector<Entity>& entities() const { return entities_; }

  // Raw column data pointer (nullptr if the component is not in this archetype).
  void* column(ComponentId id) {
    int c = column_of(id);
    return c < 0 ? nullptr : cols_[c].data.data();
  }

private:
  friend class World;
  struct Column {
    ComponentInfo info;
    std::vector<std::byte> data;
  };
  int column_of(ComponentId id) const;
  size_t push_row(Entity e);                 // zero-initialised
  Entity swap_remove_row(size_t row);        // returns entity moved into `row` (or invalid)

  std::vector<ComponentId> key_;  // sorted
  std::vector<Column> cols_;      // parallel to key_
  std::vector<Entity> entities_;
};

class World {
public:
  World();

  // --- component registry ---------------------------------------------------
  ComponentId register_component(const std::string& name, uint32_t size, uint32_t align);
  template <class T>
  ComponentId component() {
    static_assert(std::is_trivially_copyable_v<T>, "ECS components must be trivially copyable");
    static_assert(alignof(T) <= 16, "ECS components must have alignment <= 16");
    auto key = std::type_index(typeid(T));
    if (auto it = by_type_.find(key); it != by_type_.end()) return it->second;
    ComponentId id = register_component(typeid(T).name(), sizeof(T), alignof(T));
    by_type_.emplace(key, id);
    return id;
  }
  const ComponentInfo& info(ComponentId id) const { return infos_.at(id); }

  // --- entities ---------------------------------------------------------------
  Entity create();
  template <class... Ts>
  Entity create(const Ts&... values) {
    Entity e = create();
    (add(e, values), ...);
    return e;
  }
  void destroy(Entity e);
  bool alive(Entity e) const;
  size_t entity_count() const { return alive_count_; }

  // --- components ---------------------------------------------------------------
  void add_raw(Entity e, ComponentId id, const void* data /*nullable -> zero*/);
  void remove_raw(Entity e, ComponentId id);
  void* get_raw(Entity e, ComponentId id);
  bool has_raw(Entity e, ComponentId id) const;

  template <class T>
  void add(Entity e, const T& v) { add_raw(e, component<T>(), &v); }
  template <class T>
  void remove(Entity e) { remove_raw(e, component<T>()); }
  template <class T>
  T* get(Entity e) { return static_cast<T*>(get_raw(e, component<T>())); }
  template <class T>
  bool has(Entity e) { return has_raw(e, component<T>()); }

  // --- iteration ------------------------------------------------------------
  // fn(Entity, Ts&...) for every entity that has all of Ts.
  template <class... Ts, class F>
  void each(F&& fn) {
    ScopedIter guard(*this);
    const ComponentId ids[] = {component<Ts>()...};
    for (auto& [k, a] : archetypes_) {
      if (!matches(*a, ids, sizeof...(Ts))) continue;
      run_rows<Ts...>(*a, 0, a->size(), ids, fn);
    }
  }

  // Same, but rows are split across the job system. fn must be thread-safe
  // with respect to *other rows* (each row is visited exactly once).
  template <class... Ts, class F>
  void each_parallel(JobSystem& jobs, F&& fn, size_t grain = 1024) {
    ScopedIter guard(*this);
    const ComponentId ids[] = {component<Ts>()...};
    for (auto& [k, a] : archetypes_) {
      if (!matches(*a, ids, sizeof...(Ts))) continue;
      Archetype* arch = a.get();
      jobs.parallel_for(arch->size(), grain, [&](size_t b, size_t e) { run_rows<Ts...>(*arch, b, e, ids, fn); });
    }
  }

  size_t archetype_count() const { return archetypes_.size(); }

  // Visit every live entity / list the components of one (used by serialization). Not for use during each().
  void for_each_entity(const std::function<void(Entity)>& fn) const;
  std::vector<ComponentId> components_of(Entity e) const;
  size_t component_count() const { return infos_.size(); }

private:
  struct Record {
    Archetype* arch = nullptr;
    uint32_t row = 0;
    uint32_t generation = 0;
    bool alive = false;
  };
  struct ScopedIter {
    World& w;
    explicit ScopedIter(World& w_) : w(w_) { ++w.iterating_; }
    ~ScopedIter() { --w.iterating_; }
  };

  Archetype* archetype_for(const std::vector<ComponentId>& key);
  void move_to(Entity e, Archetype* dst, ComponentId extra, const void* extra_data);
  Record& rec(Entity e);
  const Record* rec_checked(Entity e) const;

  static bool matches(const Archetype& a, const ComponentId* ids, size_t n) {
    for (size_t i = 0; i < n; ++i)
      if (!a.has(ids[i])) return false;
    return true;
  }

  template <class... Ts, size_t... I>
  static std::tuple<Ts*...> columns(Archetype& a, const ComponentId* ids, std::index_sequence<I...>) {
    return std::tuple<Ts*...>{static_cast<Ts*>(a.column(ids[I]))...};
  }

  template <class... Ts, class F>
  static void run_rows(Archetype& a, size_t b, size_t e, const ComponentId* ids, F& fn) {
    std::tuple<Ts*...> cols = columns<Ts...>(a, ids, std::index_sequence_for<Ts...>{});
    const auto& ents = a.entities();
    for (size_t r = b; r < e; ++r)
      std::apply([&](Ts*... c) { fn(ents[r], c[r]...); }, cols);
  }

  std::vector<ComponentInfo> infos_;
  std::unordered_map<std::type_index, ComponentId> by_type_;
  std::map<std::vector<ComponentId>, std::unique_ptr<Archetype>> archetypes_;
  std::vector<Record> records_;
  std::vector<uint32_t> free_;
  Archetype* empty_ = nullptr;
  size_t alive_count_ = 0;
  int iterating_ = 0;
};

}  // namespace ignis
