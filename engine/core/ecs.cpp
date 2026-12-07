#include "core/ecs.h"

#include <algorithm>
#include <stdexcept>

namespace ignis {

int Archetype::column_of(ComponentId id) const {
  auto it = std::lower_bound(key_.begin(), key_.end(), id);
  if (it == key_.end() || *it != id) return -1;
  return static_cast<int>(it - key_.begin());
}

size_t Archetype::push_row(Entity e) {
  for (auto& c : cols_) c.data.resize(c.data.size() + c.info.size, std::byte{0});
  entities_.push_back(e);
  return entities_.size() - 1;
}

Entity Archetype::swap_remove_row(size_t row) {
  const size_t last = entities_.size() - 1;
  Entity moved{};
  if (row != last) {
    for (auto& c : cols_)
      if (c.info.size) std::memcpy(&c.data[row * c.info.size], &c.data[last * c.info.size], c.info.size);
    entities_[row] = entities_[last];
    moved = entities_[row];
  }
  for (auto& c : cols_) c.data.resize(last * c.info.size);
  entities_.pop_back();
  return moved;
}

World::World() { empty_ = archetype_for({}); }

ComponentId World::register_component(const std::string& name, uint32_t size, uint32_t align) {
  if (size == 0) throw std::invalid_argument("zero-size components are not supported; use a 1-byte tag");
  if (align == 0 || align > 16) throw std::invalid_argument("component alignment must be 1..16");
  for (auto& i : infos_)
    if (i.name == name) {
      if (i.size != size) throw std::invalid_argument("component re-registered with different size: " + name);
      return i.id;
    }
  ComponentInfo info;
  info.id = static_cast<ComponentId>(infos_.size());
  info.size = size;
  info.align = align;
  info.name = name;
  infos_.push_back(info);
  return info.id;
}

Archetype* World::archetype_for(const std::vector<ComponentId>& key) {
  auto it = archetypes_.find(key);
  if (it != archetypes_.end()) return it->second.get();
  auto a = std::make_unique<Archetype>();
  a->key_ = key;
  for (ComponentId id : key) a->cols_.push_back({infos_.at(id), {}});
  Archetype* raw = a.get();
  archetypes_.emplace(key, std::move(a));
  return raw;
}

World::Record& World::rec(Entity e) {
  auto* r = const_cast<Record*>(rec_checked(e));
  if (!r) throw std::invalid_argument("stale or invalid entity");
  return *r;
}

const World::Record* World::rec_checked(Entity e) const {
  if (e.index >= records_.size()) return nullptr;
  const Record& r = records_[e.index];
  return (r.alive && r.generation == e.generation) ? &r : nullptr;
}

Entity World::create() {
  assert(iterating_ == 0 && "structural change during iteration");
  uint32_t idx;
  if (!free_.empty()) {
    idx = free_.back();
    free_.pop_back();
  } else {
    idx = static_cast<uint32_t>(records_.size());
    records_.emplace_back();
  }
  Record& r = records_[idx];
  r.alive = true;
  Entity e{idx, r.generation};
  r.arch = empty_;
  r.row = static_cast<uint32_t>(empty_->push_row(e));
  ++alive_count_;
  return e;
}

bool World::alive(Entity e) const { return rec_checked(e) != nullptr; }

void World::destroy(Entity e) {
  assert(iterating_ == 0 && "structural change during iteration");
  Record& r = rec(e);
  Entity moved = r.arch->swap_remove_row(r.row);
  if (moved.valid()) records_[moved.index].row = r.row;
  r.alive = false;
  r.arch = nullptr;
  ++r.generation;
  free_.push_back(e.index);
  --alive_count_;
}

void World::move_to(Entity e, Archetype* dst, ComponentId extra, const void* extra_data) {
  Record& r = rec(e);
  Archetype* src = r.arch;
  const size_t new_row = dst->push_row(e);
  for (size_t i = 0; i < dst->key_.size(); ++i) {
    auto& dc = dst->cols_[i];
    if (!dc.info.size) continue;
    std::byte* to = &dc.data[new_row * dc.info.size];
    int sc = src->column_of(dc.info.id);
    if (sc >= 0) {
      std::memcpy(to, &src->cols_[sc].data[r.row * dc.info.size], dc.info.size);
    } else if (dc.info.id == extra && extra_data) {
      std::memcpy(to, extra_data, dc.info.size);
    }
  }
  Entity moved = src->swap_remove_row(r.row);
  if (moved.valid()) records_[moved.index].row = r.row;
  r.arch = dst;
  r.row = static_cast<uint32_t>(new_row);
}

void World::add_raw(Entity e, ComponentId id, const void* data) {
  assert(iterating_ == 0 && "structural change during iteration");
  Record& r = rec(e);
  if (id >= infos_.size()) throw std::invalid_argument("unknown component id");
  if (r.arch->has(id)) {  // overwrite in place
    const auto& inf = infos_[id];
    void* col = r.arch->column(id);
    if (inf.size) {
      if (data) std::memcpy(static_cast<std::byte*>(col) + r.row * inf.size, data, inf.size);
      else std::memset(static_cast<std::byte*>(col) + r.row * inf.size, 0, inf.size);
    }
    return;
  }
  std::vector<ComponentId> key = r.arch->key_;
  key.insert(std::lower_bound(key.begin(), key.end(), id), id);
  move_to(e, archetype_for(key), id, data);
}

void World::remove_raw(Entity e, ComponentId id) {
  assert(iterating_ == 0 && "structural change during iteration");
  Record& r = rec(e);
  if (!r.arch->has(id)) return;
  std::vector<ComponentId> key = r.arch->key_;
  key.erase(std::lower_bound(key.begin(), key.end(), id));
  move_to(e, archetype_for(key), kInvalidComponent, nullptr);
}

void* World::get_raw(Entity e, ComponentId id) {
  const Record* r = rec_checked(e);
  if (!r || id >= infos_.size()) return nullptr;
  void* col = r->arch->column(id);
  if (!col) return nullptr;
  return static_cast<std::byte*>(col) + static_cast<size_t>(r->row) * infos_[id].size;
}

bool World::has_raw(Entity e, ComponentId id) const {
  const Record* r = rec_checked(e);
  return r && r->arch->has(id);
}

}  // namespace ignis

namespace ignis {
void World::for_each_entity(const std::function<void(Entity)>& fn) const {
  for (auto& [k, a] : archetypes_)
    for (Entity e : a->entities()) fn(e);
}
std::vector<ComponentId> World::components_of(Entity e) const {
  const Record* r = rec_checked(e);
  return r ? r->arch->key() : std::vector<ComponentId>{};
}
}  // namespace ignis
