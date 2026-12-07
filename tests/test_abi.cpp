#include <atomic>
#include <cstring>

#include "check.h"
#include "ignis/ignis.h"

struct P { float x, y; };

int main() {
  CHECK(ignis_abi_version() == ((IGNIS_ABI_VERSION_MAJOR << 16) | IGNIS_ABI_VERSION_MINOR));
  IgnisWorld* w = ignis_world_create();
  IgnisComponentId pid;
  CHECK(ignis_register_component(w, "P", sizeof(P), alignof(P), &pid) == IGNIS_OK);
  CHECK(ignis_register_component(w, "Bad", 0, 1, &pid) == IGNIS_ERR_INVALID_ARG);
  CHECK(ignis_register_component(w, "P", sizeof(P), alignof(P), &pid) == IGNIS_OK);  // idempotent
  IgnisEntity e;
  CHECK(ignis_entity_create(w, &e) == IGNIS_OK);
  P p{1, 2};
  CHECK(ignis_component_add(w, e, pid, &p) == IGNIS_OK);
  P* got = (P*)ignis_component_get(w, e, pid);
  CHECK(got && got->y == 2);
  CHECK(ignis_entity_destroy(w, e) == IGNIS_OK);
  CHECK(ignis_entity_destroy(w, e) == IGNIS_ERR_STALE_ENTITY);
  CHECK(!ignis_entity_alive(w, e));
  ignis_world_destroy(w);

  IgnisJobs* j = ignis_jobs_create(2);
  std::atomic<size_t> total{0};
  CHECK(ignis_jobs_parallel_for(j, 1000, 10,
        [](size_t b, size_t e2, void* u) { static_cast<std::atomic<size_t>*>(u)->fetch_add(e2 - b); }, &total) == IGNIS_OK);
  CHECK(total == 1000);
  ignis_jobs_destroy(j);
  std::puts("abi OK");
}
