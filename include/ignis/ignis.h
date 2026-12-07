/* Ignis Core ABI v0.1 -- the stable, versioned C interface every language binds to.
 * Rules: plain C, no exceptions cross this boundary (errors are IgnisResult),
 * opaque handles, caller-owned memory unless stated. */
#ifndef IGNIS_H
#define IGNIS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(IGNIS_SHARED_EXPORTS)
#define IGNIS_API __declspec(dllexport)
#elif defined(_WIN32) && defined(IGNIS_SHARED_IMPORTS)
#define IGNIS_API __declspec(dllimport)
#elif defined(_WIN32)
#define IGNIS_API
#else
#define IGNIS_API __attribute__((visibility("default")))
#endif

#define IGNIS_ABI_VERSION_MAJOR 0
#define IGNIS_ABI_VERSION_MINOR 1

typedef enum IgnisResult {
  IGNIS_OK = 0,
  IGNIS_ERR_INVALID_ARG = 1,
  IGNIS_ERR_STALE_ENTITY = 2,
  IGNIS_ERR_INTERNAL = 3
} IgnisResult;

typedef struct IgnisJobs IgnisJobs;
typedef struct IgnisWorld IgnisWorld;

typedef struct IgnisEntity {
  uint32_t index;
  uint32_t generation;
} IgnisEntity;

typedef uint32_t IgnisComponentId;

IGNIS_API uint32_t ignis_abi_version(void); /* (major << 16) | minor */

/* --- jobs -------------------------------------------------------------- */
typedef void (*IgnisRangeFn)(size_t begin, size_t end, void* user);
IGNIS_API IgnisJobs* ignis_jobs_create(uint32_t threads); /* 0 = auto */
IGNIS_API void ignis_jobs_destroy(IgnisJobs*);
IGNIS_API uint32_t ignis_jobs_worker_count(const IgnisJobs*);
IGNIS_API IgnisResult ignis_jobs_parallel_for(IgnisJobs*, size_t count, size_t grain, IgnisRangeFn fn, void* user);

/* --- ECS --------------------------------------------------------------- */
IGNIS_API IgnisWorld* ignis_world_create(void);
IGNIS_API void ignis_world_destroy(IgnisWorld*);
/* size > 0, align 1..16, component data must be trivially relocatable (memcpy-safe). */
IGNIS_API IgnisResult ignis_register_component(IgnisWorld*, const char* name, uint32_t size, uint32_t align,
                                               IgnisComponentId* out_id);
IGNIS_API IgnisResult ignis_entity_create(IgnisWorld*, IgnisEntity* out);
IGNIS_API IgnisResult ignis_entity_destroy(IgnisWorld*, IgnisEntity);
IGNIS_API int ignis_entity_alive(const IgnisWorld*, IgnisEntity);
IGNIS_API size_t ignis_entity_count(const IgnisWorld*);
/* data may be NULL (zero-initialise). */
IGNIS_API IgnisResult ignis_component_add(IgnisWorld*, IgnisEntity, IgnisComponentId, const void* data);
IGNIS_API IgnisResult ignis_component_remove(IgnisWorld*, IgnisEntity, IgnisComponentId);
/* Returns a pointer valid until the next structural change, or NULL. */
IGNIS_API void* ignis_component_get(IgnisWorld*, IgnisEntity, IgnisComponentId);

#ifdef __cplusplus
}
#endif
#endif /* IGNIS_H */
