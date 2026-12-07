#include "ignis/ignis.h"

#include <exception>

#include "core/ecs.h"
#include "core/jobs.h"

struct IgnisJobs { ignis::JobSystem js; explicit IgnisJobs(uint32_t n) : js(n) {} };
struct IgnisWorld { ignis::World w; };

namespace {
ignis::Entity to_cpp(IgnisEntity e) { return {e.index, e.generation}; }
IgnisEntity to_c(ignis::Entity e) { return {e.index, e.generation}; }
template <class F>
IgnisResult guarded(F&& f) {
  try {
    return f();
  } catch (const std::invalid_argument&) {
    return IGNIS_ERR_INVALID_ARG;
  } catch (...) {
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

}  // extern "C"
