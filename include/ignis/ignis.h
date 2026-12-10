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
#define IGNIS_ABI_VERSION_MINOR 4

typedef enum IgnisResult {
  IGNIS_OK = 0,
  IGNIS_ERR_INVALID_ARG = 1,
  IGNIS_ERR_STALE_ENTITY = 2,
  IGNIS_ERR_INTERNAL = 3,
  IGNIS_ERR_SCENE = 4,            /* malformed/invalid scene or schema; see ignis_last_error() */
  IGNIS_ERR_BUFFER_TOO_SMALL = 5  /* output buffer too small; required size was still reported */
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

/* --- JSON scenes ---------------------------------------------------------
 * Components are raw bytes, so serializable components declare a schema: typed fields at byte offsets.
 * Entity-typed fields must be IgnisEntity (8 bytes, 4-aligned); they are stored as indices into the file's
 * entity array. Loading is additive and strict; on failure the world is unchanged. */
typedef enum IgnisFieldType {
  IGNIS_FIELD_BOOL = 0, /* 1 byte, 0/1 */
  IGNIS_FIELD_I8, IGNIS_FIELD_U8, IGNIS_FIELD_I16, IGNIS_FIELD_U16, IGNIS_FIELD_I32, IGNIS_FIELD_U32,
  IGNIS_FIELD_I64, IGNIS_FIELD_U64, IGNIS_FIELD_F32, IGNIS_FIELD_F64,
  IGNIS_FIELD_ENTITY,
  IGNIS_FIELD_STRING /* char[count]: count is the capacity incl. the NUL; JSON string */
} IgnisFieldType;

typedef struct IgnisFieldDesc {
  const char* name;
  uint32_t type;   /* IgnisFieldType */
  uint32_t offset; /* bytes from start of the component */
  uint32_t count;  /* 1 for a scalar, >1 for a fixed-size array */
} IgnisFieldDesc;

/* Registers the component (like ignis_register_component) and its scene schema. Idempotent; re-registering
 * replaces the field list. Fields must be in range, naturally aligned and non-overlapping. */
IGNIS_API IgnisResult ignis_scene_register(IgnisWorld*, const char* name, uint32_t size, uint32_t align,
                                           const IgnisFieldDesc* fields, size_t field_count, IgnisComponentId* out_id);
/* Writes the world as NUL-terminated JSON into buf (cap bytes incl. the NUL). *needed (optional) always receives the
 * required size incl. the NUL; returns IGNIS_ERR_BUFFER_TOO_SMALL if cap was insufficient (buf may be NULL to
 * query). Fails with IGNIS_ERR_SCENE if a component has no schema. */
IGNIS_API IgnisResult ignis_scene_to_json(IgnisWorld*, char* buf, size_t cap, size_t* needed);
/* Parses and instantiates a scene. New entities are written to out[0..min(cap,n)) (out may be NULL);
 * *count (optional) receives the total number created. */
IGNIS_API IgnisResult ignis_scene_from_json(IgnisWorld*, const char* json, size_t len, IgnisEntity* out, size_t cap,
                                            size_t* count);
IGNIS_API IgnisResult ignis_scene_save_file(IgnisWorld*, const char* path);
IGNIS_API IgnisResult ignis_scene_load_file(IgnisWorld*, const char* path, size_t* count);
/* --- render settings: the host reads them every frame (scripts may change them at will); a scene file can carry them in
 * its top-level "render" block (docs/SCRIPTING.md) ------------------------------------------------------------- */
/* Post-processing, applied when the frame is tone mapped (defaults leave the image unchanged). A scene file carries these keys in its "render" block too. */
typedef struct IgnisPostSettings {
  float exposure;             /* linear scale before tone mapping (1 = none; 2 = one stop brighter) */
  float contrast;             /* 1 = none; > 1 steeper around mid grey */
  float saturation;           /* 1 = none; 0 = greyscale */
  float vignette;             /* 0 = none; 1 = corners fade to black */
  uint32_t dof;               /* depth of field on/off */
  float dof_focus;            /* focus distance in metres */
  float dof_range;            /* metres around the focus that stay sharp */
  float dof_blur;             /* blur radius in pixels at full defocus */
} IgnisPostSettings;

typedef struct IgnisRenderSettings {
  uint32_t shadows;           /* 0/1 */
  float shadow_softness;      /* 0 = fixed PCF; > 0 = soft shadows (PCSS) */
  uint32_t ssao;
  float ssao_radius, ssao_strength;
  uint32_t bloom;
  float bloom_threshold, bloom_intensity;
  uint32_t taa;
  float taa_blend;
  float sky_top[3], sky_horizon[3], ground[3]; /* procedural sky gradient (also ambient light) */
  float env_intensity;
  uint32_t implicit_sun;      /* a default sun when the world has no lights */
  uint32_t draw_background;   /* paint the sky / environment map behind the scene */
} IgnisRenderSettings;
/* Like save/load above, but the scene file also carries render settings. _ex save writes `render` (may be NULL: omitted) as the
 * top-level "render" block. _ex load applies the file's block on top of *render (keys missing from the file keep their value),
 * sets *render_found (optional) to 1 if the file had a block, and changes nothing if the file is invalid. */
IGNIS_API IgnisResult ignis_scene_save_file_ex(IgnisWorld*, const char* path, const IgnisRenderSettings* render);
IGNIS_API IgnisResult ignis_scene_load_file_ex(IgnisWorld*, const char* path, size_t* count, IgnisRenderSettings* render,
                                               int* render_found);
/* --- core components -----------------------------------------------------------------------------------------
 * The engine's own components (the ones the renderer and editor understand). Plain-old-data mirrors of the C++ structs;
 * pass these through ignis_component_add / ignis_component_get with the ids from ignis_world_register_core.
 * Conventions: right-handed, +Y up, cameras and lights look down their -Z axis, rotations are quaternions (x, y, z, w),
 * matrices are column-major (m[col * 4 + row]). Angles are radians. */
#define IGNIS_NO_ASSET 0xFFFFFFFFu
typedef struct IgnisTransform { float position[3]; float rotation[4]; float scale[3]; } IgnisTransform;
typedef struct IgnisName { char text[64]; } IgnisName;
typedef struct IgnisParent { IgnisEntity entity; } IgnisParent; /* absent = root */
typedef struct IgnisWorldMatrix { float m[16]; } IgnisWorldMatrix; /* derived: written by ignis_propagate_transforms */
enum { IGNIS_PROJECTION_PERSPECTIVE = 0, IGNIS_PROJECTION_ORTHOGRAPHIC = 1 };
typedef struct IgnisCamera {
  uint32_t projection; float fov_y; float ortho_height; float near_plane; float far_plane;
} IgnisCamera;
/* mesh / material are indices into the host's asset tables (IGNIS_NO_ASSET: the primitive's own material). */
typedef struct IgnisMeshRenderer { uint32_t mesh; uint32_t material; } IgnisMeshRenderer;
enum { IGNIS_LIGHT_DIRECTIONAL = 0, IGNIS_LIGHT_POINT = 1, IGNIS_LIGHT_SPOT = 2 };
typedef struct IgnisLight {
  uint32_t type; float color[3]; float intensity; float range; float inner_cone; float outer_cone; uint32_t cast_shadows;
} IgnisLight;

typedef struct IgnisCore {
  IgnisComponentId transform, parent, world_matrix, camera, mesh_renderer, name, light;
} IgnisCore;
/* Registers the core components (with scene schemas, so they round-trip through JSON scenes). Idempotent. */
IGNIS_API IgnisResult ignis_world_register_core(IgnisWorld*, IgnisCore* out);
/* Recomputes every WorldMatrix from Transform + Parent (requires ignis_world_register_core). Call after editing transforms
 * and before rendering or reading world matrices. */
IGNIS_API IgnisResult ignis_propagate_transforms(IgnisWorld*);

/* Message for the last failed call on this thread (valid until the next ignis_* call on this thread). */
IGNIS_API const char* ignis_last_error(void);

#ifdef __cplusplus
}
#endif
#endif /* IGNIS_H */
