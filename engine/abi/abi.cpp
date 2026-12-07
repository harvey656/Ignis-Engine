#include "ignis/ignis.h"

#include <exception>

#include "core/ecs.h"
#include "core/jobs.h"
#include "scene/scene.h"

struct IgnisJobs { ignis::JobSystem js; explicit IgnisJobs(uint32_t n) : js(n) {} };
struct IgnisWorld { ignis::World w; ignis::SceneSchema schema; };

namespace {
thread_local std::string g_last_error;
ignis::Entity to_cpp(IgnisEntity e) { return {e.index, e.generation}; }
IgnisEntity to_c(ignis::Entity e) { return {e.index, e.generation}; }
template <class F>
IgnisResult guarded(F&& f) {
  try {
    return f();
  } catch (const ignis::SceneError& e) {
    g_last_error = e.what();
    return IGNIS_ERR_SCENE;
  } catch (const std::invalid_argument& e) {
    g_last_error = e.what();
    return IGNIS_ERR_INVALID_ARG;
  } catch (const std::exception& e) {
    g_last_error = e.what();
    return IGNIS_ERR_INTERNAL;
  } catch (...) {
    g_last_error = "unknown error";
    return IGNIS_ERR_INTERNAL;
  }
}
}  // namespace

extern "C" {

uint32_t ignis_abi_version(void) { return (IGNIS_ABI_VERSION_MAJOR << 16) | IGNIS_ABI_VERSION_MINOR; }

IgnisJobs* ignis_jobs_create(uint32_t threads) {
  try { return new IgnisJobs(threads); } catch (...) { return nullptr; }
}
void ignis_jobs_destroy(IgnisJobs* j) { delete j; }
uint32_t ignis_jobs_worker_count(const IgnisJobs* j) { return j ? j->js.worker_count() : 0; }
IgnisResult ignis_jobs_parallel_for(IgnisJobs* j, size_t count, size_t grain, IgnisRangeFn fn, void* user) {
  if (!j || !fn) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    j->js.parallel_for(count, grain, [&](size_t b, size_t e) { fn(b, e, user); });
    return IGNIS_OK;
  });
}

IgnisWorld* ignis_world_create(void) {
  try { return new IgnisWorld(); } catch (...) { return nullptr; }
}
void ignis_world_destroy(IgnisWorld* w) { delete w; }

IgnisResult ignis_register_component(IgnisWorld* w, const char* name, uint32_t size, uint32_t align,
                                     IgnisComponentId* out) {
  if (!w || !name || !out) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    *out = w->w.register_component(name, size, align);
    return IGNIS_OK;
  });
}
IgnisResult ignis_entity_create(IgnisWorld* w, IgnisEntity* out) {
  if (!w || !out) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] { *out = to_c(w->w.create()); return IGNIS_OK; });
}
IgnisResult ignis_entity_destroy(IgnisWorld* w, IgnisEntity e) {
  if (!w) return IGNIS_ERR_INVALID_ARG;
  if (!w->w.alive(to_cpp(e))) return IGNIS_ERR_STALE_ENTITY;
  return guarded([&] { w->w.destroy(to_cpp(e)); return IGNIS_OK; });
}
int ignis_entity_alive(const IgnisWorld* w, IgnisEntity e) { return w && w->w.alive(to_cpp(e)); }
size_t ignis_entity_count(const IgnisWorld* w) { return w ? w->w.entity_count() : 0; }

IgnisResult ignis_component_add(IgnisWorld* w, IgnisEntity e, IgnisComponentId id, const void* data) {
  if (!w) return IGNIS_ERR_INVALID_ARG;
  if (!w->w.alive(to_cpp(e))) return IGNIS_ERR_STALE_ENTITY;
  return guarded([&] { w->w.add_raw(to_cpp(e), id, data); return IGNIS_OK; });
}
IgnisResult ignis_component_remove(IgnisWorld* w, IgnisEntity e, IgnisComponentId id) {
  if (!w) return IGNIS_ERR_INVALID_ARG;
  if (!w->w.alive(to_cpp(e))) return IGNIS_ERR_STALE_ENTITY;
  return guarded([&] { w->w.remove_raw(to_cpp(e), id); return IGNIS_OK; });
}
void* ignis_component_get(IgnisWorld* w, IgnisEntity e, IgnisComponentId id) {
  return w ? w->w.get_raw(to_cpp(e), id) : nullptr;
}

IgnisResult ignis_scene_register(IgnisWorld* w, const char* name, uint32_t size, uint32_t align,
                                 const IgnisFieldDesc* fields, size_t n, IgnisComponentId* out) {
  if (!w || !name || !out || (n && !fields)) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    std::vector<ignis::FieldDesc> fs;
    for (size_t i = 0; i < n; ++i) {
      if (!fields[i].name || fields[i].type > IGNIS_FIELD_STRING) throw ignis::SceneError("scene schema: bad field declaration");
      fs.push_back({fields[i].name, static_cast<ignis::FieldType>(fields[i].type), fields[i].offset, fields[i].count});
    }
    *out = w->schema.add(w->w, name, size, align, std::move(fs));
    return IGNIS_OK;
  });
}

IgnisResult ignis_scene_to_json(IgnisWorld* w, char* buf, size_t cap, size_t* needed) {
  if (!w || (cap && !buf)) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    std::string s = ignis::scene_to_string(w->w, w->schema);
    if (needed) *needed = s.size() + 1;
    if (cap < s.size() + 1) return IGNIS_ERR_BUFFER_TOO_SMALL;
    std::memcpy(buf, s.c_str(), s.size() + 1);
    return IGNIS_OK;
  });
}

IgnisResult ignis_scene_from_json(IgnisWorld* w, const char* json, size_t len, IgnisEntity* out, size_t cap, size_t* count) {
  if (!w || !json || (cap && !out)) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    auto ents = ignis::scene_from_string(w->w, w->schema, std::string(json, len));
    if (count) *count = ents.size();
    for (size_t i = 0; i < ents.size() && i < cap; ++i) out[i] = to_c(ents[i]);
    return IGNIS_OK;
  });
}

IgnisResult ignis_scene_save_file(IgnisWorld* w, const char* path) {
  if (!w || !path) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    if (!ignis::save_scene_file(w->w, w->schema, path)) throw ignis::SceneError(std::string("scene: cannot write ") + path);
    return IGNIS_OK;
  });
}

IgnisResult ignis_scene_load_file(IgnisWorld* w, const char* path, size_t* count) {
  if (!w || !path) return IGNIS_ERR_INVALID_ARG;
  return guarded([&] {
    auto ents = ignis::load_scene_file(w->w, w->schema, path);
    if (count) *count = ents.size();
    return IGNIS_OK;
  });
}

const char* ignis_last_error(void) { return g_last_error.c_str(); }

}  // extern "C"
