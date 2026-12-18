/* Ignis scripting ABI v1 -- how a script plugin talks to the runtime (`ignis_run`, or any host built on engine/script).
 *
 * A script is a shared library (.dll / .so / .dylib) written in any language that can export C functions: Rust (see
 * bindings/rust), C, C++, ... It exports the four `ignis_script_*` functions below. The host calls them with a context that
 * carries the world, per-frame input and timing, the render settings and a table of the Core ABI functions, so a plugin
 * needs no link-time dependency on the engine. Everything is single-threaded: the host calls on its main thread only.
 *
 * Hot reload: the host watches the plugin file; on change it calls ignis_script_stop, unloads, loads the new library and
 * calls ignis_script_start again. The world (and anything stored in components) survives, plugin-global state does not. */
#ifndef IGNIS_SCRIPT_H
#define IGNIS_SCRIPT_H

#include "ignis/ignis.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#define IGNIS_SCRIPT_EXPORT __declspec(dllexport)
#else
#define IGNIS_SCRIPT_EXPORT __attribute__((visibility("default")))
#endif

#define IGNIS_SCRIPT_ABI_VERSION 1

/* --- Core ABI function table (so plugins need not link against the engine) ----------------------------------------- */
typedef struct IgnisApi {
  uint32_t size; /* sizeof(IgnisApi) the host was built with; new members are only ever appended */
  uint32_t abi_version; /* ignis_abi_version() of the host */
  IgnisResult (*register_component)(IgnisWorld*, const char*, uint32_t, uint32_t, IgnisComponentId*);
  IgnisResult (*entity_create)(IgnisWorld*, IgnisEntity*);
  IgnisResult (*entity_destroy)(IgnisWorld*, IgnisEntity);
  int (*entity_alive)(const IgnisWorld*, IgnisEntity);
  size_t (*entity_count)(const IgnisWorld*);
  IgnisResult (*component_add)(IgnisWorld*, IgnisEntity, IgnisComponentId, const void*);
  IgnisResult (*component_remove)(IgnisWorld*, IgnisEntity, IgnisComponentId);
  void* (*component_get)(IgnisWorld*, IgnisEntity, IgnisComponentId);
  IgnisResult (*scene_register)(IgnisWorld*, const char*, uint32_t, uint32_t, const IgnisFieldDesc*, size_t, IgnisComponentId*);
  IgnisResult (*scene_to_json)(IgnisWorld*, char*, size_t, size_t*);
  IgnisResult (*scene_from_json)(IgnisWorld*, const char*, size_t, IgnisEntity*, size_t, size_t*);
  IgnisResult (*scene_save_file)(IgnisWorld*, const char*);
  IgnisResult (*scene_load_file)(IgnisWorld*, const char*, size_t*);
  IgnisResult (*world_register_core)(IgnisWorld*, IgnisCore*);
  IgnisResult (*propagate_transforms)(IgnisWorld*);
  const char* (*last_error)(void);
  /* appended: present only if size covers them */
  IgnisResult (*scene_save_file_ex)(IgnisWorld*, const char*, const IgnisRenderSettings*);
  IgnisResult (*scene_load_file_ex)(IgnisWorld*, const char*, size_t*, IgnisRenderSettings*, int*);
} IgnisApi;

/* --- input ------------------------------------------------------------------------------------------------------- */
typedef enum IgnisKey {
  IGNIS_KEY_W = 0, IGNIS_KEY_A, IGNIS_KEY_S, IGNIS_KEY_D, IGNIS_KEY_Q, IGNIS_KEY_E, IGNIS_KEY_SPACE, IGNIS_KEY_SHIFT, IGNIS_KEY_CTRL,
  IGNIS_KEY_UP, IGNIS_KEY_DOWN, IGNIS_KEY_LEFT, IGNIS_KEY_RIGHT, IGNIS_KEY_R, IGNIS_KEY_F,
  IGNIS_KEY_1, IGNIS_KEY_2, IGNIS_KEY_3, IGNIS_KEY_4,
  IGNIS_KEY_COUNT
} IgnisKey;

/* Flags of an input action or named key (IgnisHost::input_action / input_key): held now, went down this frame, went up this frame. */
enum { IGNIS_INPUT_HELD = 1, IGNIS_INPUT_PRESSED = 2, IGNIS_INPUT_RELEASED = 4 };

typedef struct IgnisInput {
  uint8_t key_down[32];     /* indexed by IgnisKey: 1 while held */
  uint8_t key_pressed[32];  /* 1 only on the frame the key went down */
  float mouse_dx, mouse_dy; /* pixels moved this frame while the right mouse button is held (else 0) */
} IgnisInput;

/* The pointer (mouse). Appended to the context: present only if `ctx->size` covers it (offsetof(IgnisScriptContext, pointer) + sizeof(IgnisPointer)). */
enum { IGNIS_BUTTON_LEFT = 1, IGNIS_BUTTON_RIGHT = 2, IGNIS_BUTTON_MIDDLE = 4 };
typedef struct IgnisPointer {
  float x, y;                  /* pixels in the viewport, top-left origin */
  float wheel;                 /* scroll notches this frame, up positive */
  uint32_t buttons;            /* IGNIS_BUTTON_* held now */
  uint32_t pressed, released;  /* went down / up since the previous update */
  uint32_t viewport_w, viewport_h;  /* the size the host renders at (0 when unknown, e.g. headless) */
  uint32_t inside;             /* 1 when the pointer is over the viewport (and not over the host's own UI) */
} IgnisPointer;

/* --- render settings: IgnisRenderSettings is declared in ignis.h (it also travels in scene files) ------------------ */

/* --- host services ------------------------------------------------------------------------------------------------- */
typedef struct IgnisMaterialDesc {
  float base_color[4]; float metallic; float roughness; float emissive[3];
} IgnisMaterialDesc;
enum { IGNIS_PRIMITIVE_CUBE = 0, IGNIS_PRIMITIVE_SPHERE = 1, IGNIS_PRIMITIVE_PLANE = 2, IGNIS_PRIMITIVE_CAPSULE = 3, IGNIS_PRIMITIVE_PRISM = 4 }; /* unit size: cube edge 1, sphere diameter 1, plane 1 x 1 in XZ, capsule radius 0.5 and cylinder half length 0.5 along Y (height 2), prism: hexagonal, circumradius 0.5, height 1, a corner at +X */

/* Rigid bodies (see docs/PHYSICS.md): boxes and spheres. Sizes are in the entity's local units, multiplied by its Transform scale (box:
 * half extents, so the unit cube primitive is {0.5,0.5,0.5}; sphere: radius in size[0]). The Transform is the source of truth; the host
 * steps the simulation after the script's update and writes the Transform of dynamic and kinematic bodies. */
enum { IGNIS_BODY_STATIC = 0, IGNIS_BODY_DYNAMIC = 1, IGNIS_BODY_KINEMATIC = 2 };
enum { IGNIS_SHAPE_BOX = 0, IGNIS_SHAPE_SPHERE = 1, IGNIS_SHAPE_CAPSULE = 2 };  /* capsule: size[0] = radius, size[1] = half length of the cylinder part, axis Y */
typedef struct IgnisBodyDesc {
  uint32_t type, shape;
  float mass, restitution, friction;
  float size[3];
  float offset[3];  /* local, before scale; also the centre of mass */
} IgnisBodyDesc;
typedef struct IgnisTriggerEvent {
  IgnisEntity trigger, other;
  uint32_t enter;  /* 1: other started overlapping the trigger, 0: it stopped (or was destroyed) */
} IgnisTriggerEvent;
enum { IGNIS_UI_CLICK = 0, IGNIS_UI_TOGGLED = 1, IGNIS_UI_SLIDER_CHANGED = 2, IGNIS_UI_TEXT_CHANGED = 3, IGNIS_UI_TEXT_SUBMITTED = 4, IGNIS_UI_LIST_SELECTED = 5,
       IGNIS_UI_LIST_ACTIVATED = 6, IGNIS_UI_FOCUS_GAINED = 7, IGNIS_UI_FOCUS_LOST = 8, IGNIS_UI_CANCEL = 9, IGNIS_UI_HOVER = 10, IGNIS_UI_UNHOVER = 11,
       IGNIS_UI_ANIMATION_DONE = 12 };
typedef struct IgnisUiEvent {
  IgnisEntity canvas;   /* the canvas entity */
  uint32_t type;        /* IGNIS_UI_* */
  float value;          /* toggled: 0 / 1; slider: the value */
  int32_t index;        /* list events: the item index (else -1) */
  char node[48];        /* the node's "name" in the asset ("" when it has none), truncated */
  char text[96];        /* text field events: the text, truncated */
} IgnisUiEvent;
typedef struct IgnisRayHit {
  IgnisEntity entity;
  float distance;
  float point[3], normal[3];
} IgnisRayHit;

enum { IGNIS_JOINT_BALL = 0, IGNIS_JOINT_HINGE = 1, IGNIS_JOINT_DISTANCE = 2, IGNIS_JOINT_FIXED = 3, IGNIS_JOINT_SLIDER = 4, IGNIS_JOINT_CONE = 5, IGNIS_JOINT_PULLEY = 6, IGNIS_JOINT_GEAR = 7, IGNIS_JOINT_SIX_DOF = 8 };
typedef struct IgnisJointDesc {
  uint32_t type;
  IgnisEntity a, b;       /* index IGNIS_NO_ENTITY (0xFFFFFFFF) = the world (anchors and axes are then world-space) */
  float anchor_a[3], anchor_b[3];  /* local to each entity (its origin and axes) */
  float axis_a[3], axis_b[3];      /* hinge axis, local */
  float limit_min, limit_max;      /* hinge, radians from the initial pose; equal = unlimited. slider: metres along axis_a from the initial pose. cone: limit_max = swing half-angle (radians, <= 0 unlimited) */
  float motor_speed, motor_torque; /* hinge motor (torque 0 = off) */
  float rest_length;               /* distance: <= 0 takes the initial length */
  float frequency, damping_ratio;  /* distance: frequency > 0 = spring (Hz) */
  float break_force;               /* > 0: removed when the joint needs more force */
  uint32_t collide_connected;
} IgnisJointDesc;
#define IGNIS_NO_ENTITY 0xFFFFFFFFu

typedef struct IgnisIkTwoBone {
  IgnisEntity root, mid, end;   /* a chain root -> ... -> mid -> ... -> end (mid descends from root, end from mid) */
  float target[3];              /* where `end` should go, world space */
  float pole[3];                /* world-space point the mid joint bends toward (used when use_pole != 0) */
  uint32_t use_pole;
  float weight;                 /* 0..1, how much of the solve is applied */
} IgnisIkTwoBone;

/* Navigation (docs/NAVIGATION.md). Filters choose which areas a query may use: bit i of include / exclude is area id i (0..31, 0 = not walkable); cost[i] multiplies the
 * distance travelled through area i for i < 8 (>= 0.01). NULL where a filter is taken means "every area, with the costs of the NavMesh volume". */
typedef struct IgnisNavFilter {
  uint32_t include, exclude;
  float cost[8];
} IgnisNavFilter;
typedef struct IgnisNavPoint {
  float p[3];
  uint32_t flag;   /* 0 = walk, 1 = an off-mesh link starts here (the agent jumps), 2 = it ends here */
  uint32_t area;   /* the area of the polygon holding the point */
} IgnisNavPoint;
typedef struct IgnisNavAgentInfo {
  uint32_t state;      /* 0 idle, 1 moving, 2 arrived, 3 no path, 4 crossing an off-mesh link, 5 lost (not on the mesh) */
  uint32_t partial;    /* the destination is unreachable: the agent goes as near as it can */
  float velocity[3];
  float remaining;     /* metres of path left */
  float position[3];
} IgnisNavAgentInfo;

/* Sky and weather (docs/LIGHTING.md): what the sky shows this frame. */
typedef struct IgnisSkyInfo {
  int32_t year;
  uint32_t month, day;
  float hours;                /* local clock time, 0..24 */
  float sun_dir[3];           /* unit vector from the scene towards the sun */
  float moon_dir[3];
  float sun_elevation;        /* degrees above the horizon (negative: below) */
  float moon_elevation;
  float moon_phase;           /* lit fraction of the moon's disc, 0..1 */
  float light[3];             /* the driven light at the ground: its colour times its intensity, before the clouds */
  uint32_t night;             /* 1 when the moon drives the light (the sun is down) */
  float star_visibility;      /* 0 by day .. 1 at night */
  float cloud_coverage;       /* 0 without clouds */
  float cloud_transmittance;  /* share of the driven light that gets through the clouds above the world origin */
  float weather_progress;     /* 0..1 of the blend towards `weather` */
  float wind;                 /* m/s the weather sets (0 without weather) */
  char weather[32];           /* the preset the weather is (blending towards); "" without a Weather component */
} IgnisSkyInfo;

/* The clouds' settings (IgnisHost::clouds_get / clouds_set; docs/LIGHTING.md, "Clouds"): the sky's Clouds component and Sky.light_shafts.
 * While a Weather component is on the sky, the weather sets coverage, density and type (and blends them); the values here are the
 * component's own, used without a Weather. The rest always apply. */
typedef struct IgnisCloudSettings {
  uint32_t mode;        /* 0 off, 1 flat layer (cheap), 2 volumetric */
  uint32_t quality;     /* volumetric samples: 0 low (32), 1 medium (48), 2 high (64), 3 epic (128) */
  uint32_t resolution;  /* the clouds' own pass: 0 full, 1 half, 2 quarter size */
  uint32_t temporal;    /* 1: blend each frame's clouds with the last ones */
  float coverage;       /* 0 clear .. 1 overcast */
  float density;        /* multiple of a typical cumulus' extinction */
  float type;           /* 0 stratus, 1 stratocumulus, 2 cumulus, 3 cumulonimbus (fractions blend) */
  float light_shafts;   /* strength of the rays from the sun or moon, 0 off .. 1 */
} IgnisCloudSettings;

/* Brushes and BSP visibility (IgnisHost::brush_* / bsp_*; docs/BRUSHES.md, "Scripts"). Shapes for brush_spawn: */
typedef enum IgnisBrushShape {
  IGNIS_BRUSH_BOX = 0, IGNIS_BRUSH_WEDGE = 1, IGNIS_BRUSH_CYLINDER = 2, IGNIS_BRUSH_CONE = 3, IGNIS_BRUSH_STAIRS = 4
} IgnisBrushShape;
typedef struct IgnisBrushInfo {
  uint32_t faces;       /* planes of the convex solid */
  uint32_t op;          /* 0 adds solid, 1 subtracts (carves the brushes before it in CSG order) */
  uint32_t order;       /* CSG order: lower first */
  uint32_t collide;     /* 1: its visible faces get a static collider */
  float min[3], max[3]; /* world bounds */
} IgnisBrushInfo;
/* The BSP tree of the world's brushes (built on first use and again whenever a brush changes). */
typedef struct IgnisBspInfo {
  uint32_t leaves, empty_leaves, solid_leaves;
  uint32_t portals;       /* between two empty leaves */
  uint32_t areas;         /* connected groups of empty leaves */
  uint32_t leaked_areas;  /* areas open to the space round the level (every leaf of one sees the whole area) */
  float min[3], max[3];   /* the box the tree covers */
  float average_visible;  /* mean number of leaves an empty leaf can see (itself included) */
  float build_ms;         /* time of the last build */
} IgnisBspInfo;
/* Where a point lies in the tree. */
typedef struct IgnisBspPoint {
  int32_t leaf;            /* -1 outside the tree's box */
  uint32_t solid;          /* 1: inside solid space */
  uint32_t area;           /* its area (0xFFFFFFFF when solid or outside) */
  uint32_t visible_leaves; /* how many leaves it can see (0 when solid or outside) */
  uint32_t leaked;         /* 1: its area is open to the outside */
} IgnisBspPoint;

/* A character controller's state (docs/CHARACTER.md). */
typedef struct IgnisCharacterInfo {
  float position[3];       /* the feet */
  float velocity[3];       /* m/s */
  float ground_normal[3];  /* (0,1,0) while airborne */
  uint32_t grounded;       /* 1: standing on walkable ground */
  float yaw, pitch;        /* view angles (radians) */
} IgnisCharacterInfo;
/* Lumina GI's state (docs/GLOBAL_ILLUMINATION.md#scripts). */
typedef struct IgnisGiInfo {
  uint32_t probes, active_probes;   /* of every level; active: not inside geometry */
  uint32_t levels;                  /* cascades in use */
  uint32_t quality;                 /* 0 low, 1 medium, 2 high, 3 epic */
  uint32_t reflections;             /* 1: rough reflections from the probes */
  uint32_t triangles;               /* in the scene the probes trace */
  uint64_t probe_updates;           /* since the volume was made */
  float last_ms;                    /* the last update's time */
} IgnisGiInfo;
/* Game AI (docs/AI.md). A blackboard value: type 0 none, 1 bool (number 0/1), 2 number, 3 vec3, 4 entity, 5 text. */
typedef struct IgnisAiValue {
  uint32_t type;
  double number;
  float vec[3];
  IgnisEntity entity;
  char text[64];
} IgnisAiValue;
typedef struct IgnisAiAgentInfo {
  uint32_t status;       /* last tick of the tree: 0 failure, 1 success, 2 running */
  uint32_t visible;      /* the AIPerception sees a target now */
  uint32_t has_target;   /* a target is seen or remembered */
  uint32_t heard;        /* a sound was heard within hear_hold seconds */
  IgnisEntity target;
  float last_seen[3];
  float last_heard[3];
  float distance;        /* eye to the last seen position */
  float since_seen;      /* seconds since the target was last seen (-1 = never / forgotten) */
} IgnisAiAgentInfo;
/* What a tree asks of the plugin's ignis_script_ai_action: an `action` node whose name the engine does not implement. */
typedef struct IgnisAiAction {
  const char* name;
  const char* args_json;   /* the node's JSON object (all its fields) */
  IgnisEntity agent;
  uint32_t phase;          /* 0 update (return a status), 1 abort (the tree dropped the action while it was running; the return value is ignored) */
  uint32_t first;          /* 1 on the first update of this run of the action */
  float dt;                /* seconds since the agent's previous tick */
  double time;
} IgnisAiAction;

/* Multiplayer session state (net_stats). */
typedef struct IgnisNetStats {
  uint32_t mode;         /* 0 offline, 1 server, 2 client */
  uint32_t connected;    /* client: welcomed by the server; server: always 1 */
  uint32_t client_id;    /* client: our id on the server (NetIdentity.owner of our entities); server: 0 */
  uint32_t clients;      /* server: connected clients */
  uint32_t entities;     /* replicated entities (server) / mirrored entities (client) */
  float rtt;             /* seconds (client: to the server; server: mean over the clients) */
  float loss;            /* 0..1 */
  float bytes_in;        /* bytes per second */
  float bytes_out;
} IgnisNetStats;

/* Peer-to-peer lockstep match state (p2p_stats). */
typedef struct IgnisP2PStats {
  uint32_t phase;        /* 1 connecting, 2 lobby, 3 running, 4 ended, 5 failed (0 = no session) */
  uint32_t slot;         /* our player slot, 0 .. players-1 (slot 0 hosts the lobby) */
  uint32_t players;      /* match size */
  uint32_t joined;       /* players in the lobby so far */
  uint32_t frame;        /* next lockstep frame to simulate */
  uint32_t confirmed;    /* frames below this have every real input (differs from `frame` only with rollback) */
  uint32_t desynced;     /* 1 once a checksum mismatch was found */
  uint32_t desync_frame;
  uint32_t desync_player;
  uint32_t stalled;      /* 1 while waiting for a peer's input */
  float stall_seconds;
  float rtt;             /* seconds, mean over the live peers */
  uint64_t seed;         /* the match's shared random seed (valid once running) */
  uint64_t rollbacks;
  uint64_t resimulated;
} IgnisP2PStats;

typedef struct IgnisP2PPeer {
  uint32_t alive;        /* still in the match */
  uint32_t connected;    /* we have a direct connection to it (always 0 for ourselves) */
  float rtt;
  float loss;
} IgnisP2PPeer;

/* One player's input for one lockstep frame (ignis_script_p2p_step). */
typedef struct IgnisP2PInput {
  uint32_t active;       /* 0 once the player has left (data is empty) */
  uint32_t size;
  const uint8_t* data;
} IgnisP2PInput;

typedef struct IgnisHost {
  uint32_t size;
  void* user;
  /* Mesh index for a built-in primitive (create the entity with an IgnisMeshRenderer using it), or IGNIS_NO_ASSET. */
  uint32_t (*mesh_primitive)(void* user, uint32_t kind);
  /* New material, returns its index (use it as IgnisMeshRenderer.material), or IGNIS_NO_ASSET. */
  uint32_t (*create_material)(void* user, const IgnisMaterialDesc*);
  /* Instantiates a .gltf/.glb into the world (new entities appear in it). Returns IGNIS_OK or an error with ignis_last_error(). */
  IgnisResult (*load_gltf)(void* user, const char* path);
  void (*quit)(void* user);                 /* ask the host to exit after this frame */
  void (*log)(void* user, const char* msg); /* appends a line to the host's log */
  /* Animations of the glTF files loaded so far (load_gltf registers one entry per clip, in file order; indices are global and
   * stable). Members below exist only if `size` covers them: check `host->size >= offsetof(IgnisHost, animation_stop) + sizeof(void*)`. */
  uint32_t (*animation_count)(void* user);
  const char* (*animation_name)(void* user, uint32_t index);   /* NULL for a bad index */
  float (*animation_duration)(void* user, uint32_t index);     /* seconds; 0 for a bad index */
  /* Starts clip `index` from the beginning (speed 1 = real time, negative plays backwards from the end); loop: 0/1. The pose is
   * applied to the clip's entities every frame by the host until the clip ends (or is stopped). */
  IgnisResult (*animation_play)(void* user, uint32_t index, uint32_t loop, float speed);
  IgnisResult (*animation_stop)(void* user, uint32_t index);
  /* Animation graphs (blending + state machine, see docs/SCRIPTING.md): one per loaded glTF model that has clips; `model` counts models
   * in load order. Loading a graph stops that model's plain animation_play clips and lets the graph drive it. Members below exist
   * only if `size` covers them (check against offsetof(IgnisHost, graph_state) + sizeof(void*)). */
  uint32_t (*model_count)(void* user);
  IgnisResult (*graph_load)(void* user, uint32_t model, const char* json_path);  /* IGNIS_ERR_SCENE + ignis_last_error-style text via log on a bad file */
  IgnisResult (*graph_set_float)(void* user, uint32_t model, const char* name, float value);  /* bools: 0 / 1 */
  IgnisResult (*graph_trigger)(void* user, uint32_t model, const char* name);
  IgnisResult (*graph_crossfade)(void* user, uint32_t model, const char* state, float seconds);  /* forced transition to a named state */
  const char* (*graph_state)(void* user, uint32_t model);  /* current state's name, or NULL (valid until the next graph call) */
  /* Physics; members below exist only if `size` covers them (check against offsetof(IgnisHost, physics_raycast) + sizeof(void*)). */
  IgnisResult (*physics_add_body)(void* user, IgnisEntity e, const IgnisBodyDesc* desc);  /* the entity needs a Transform */
  void (*physics_set_gravity)(void* user, float x, float y, float z);
  IgnisResult (*physics_impulse)(void* user, IgnisEntity e, const float impulse[3]);       /* instant velocity change impulse / mass */
  IgnisResult (*physics_set_velocity)(void* user, IgnisEntity e, const float velocity[3]);
  IgnisResult (*physics_velocity)(void* user, IgnisEntity e, float out[3]);
  uint32_t (*physics_raycast)(void* user, const float origin[3], const float dir[3], float max_distance, IgnisRayHit* out); /* 1 = hit */
  /* Joints and sleeping; members below exist only if `size` covers them (check against offsetof(IgnisHost, physics_is_sleeping) + sizeof(void*)).
   * A joint is an entity of its own: destroy that entity to remove the joint. Both endpoints need a collider (physics_add_body). */
  IgnisResult (*physics_add_joint)(void* user, const IgnisJointDesc* desc, IgnisEntity* out_joint);
  IgnisResult (*physics_wake)(void* user, IgnisEntity e);   /* wakes the body and its island */
  uint32_t (*physics_is_sleeping)(void* user, IgnisEntity e);
  /* Triangle-mesh colliders; members below exist only if `size` covers them (check against offsetof(IgnisHost, physics_collide_gltf) + sizeof(void*)).
   * Mesh colliders are immovable (static): use them for levels, not for bodies that move. */
  IgnisResult (*physics_add_mesh)(void* user, const float* xyz, uint32_t vertex_count, const uint32_t* indices, uint32_t triangle_count, uint32_t* out_mesh);
  IgnisResult (*physics_add_mesh_body)(void* user, IgnisEntity e, uint32_t mesh, float friction, float restitution); /* e needs a Transform (scale applies) */
  void (*physics_collide_gltf)(void* user, uint32_t enable);  /* while enabled, load_gltf also adds one static mesh collider for the model's (unskinned) meshes */
  /* Convex hulls and continuous collision detection; members below exist only if `size` covers them (check against
   * offsetof(IgnisHost, physics_set_ccd) + sizeof(void*)). Unlike meshes, hulls can be dynamic bodies. */
  IgnisResult (*physics_add_hull)(void* user, const float* xyz, uint32_t vertex_count, uint32_t* out_hull); /* IGNIS_ERR_INVALID_ARG if the points are flat / collinear */
  IgnisResult (*physics_add_hull_body)(void* user, IgnisEntity e, uint32_t hull, uint32_t type, float mass, float friction, float restitution); /* e needs a Transform (scale applies) */
  IgnisResult (*physics_set_ccd)(void* user, IgnisEntity e, uint32_t enable); /* a "bullet": cannot tunnel through thin geometry at any speed (e needs a body) */
  /* Collision filtering, triggers and compound shapes; members below exist only if `size` covers them (check against
   * offsetof(IgnisHost, physics_add_compound_body) + sizeof(void*)). */
  IgnisResult (*physics_set_filter)(void* user, IgnisEntity e, uint32_t layer, uint32_t mask); /* e needs a collider: it collides with bodies whose layer is in its mask and vice versa */
  IgnisResult (*physics_set_trigger)(void* user, IgnisEntity e, uint32_t enable);  /* a sensor: nothing collides with it, overlaps are reported */
  uint32_t (*physics_trigger_events)(void* user, IgnisTriggerEvent* out, uint32_t max);  /* events of the latest physics step (the frame before the script's update); returns how many were written */
  uint32_t (*physics_raycast_mask)(void* user, const float origin[3], const float dir[3], float max_distance, uint32_t layer_mask, IgnisRayHit* out);
  /* Splits a closed triangle mesh into convex hulls (a compound shape) so a concave body can be dynamic; resolution 0 / max_hulls 0 pick defaults. */
  IgnisResult (*physics_add_decomposition)(void* user, const float* xyz, uint32_t vertex_count, const uint32_t* indices, uint32_t triangle_count,
                                           uint32_t resolution, uint32_t max_hulls, uint32_t* out_compound, uint32_t* out_parts);
  IgnisResult (*physics_add_compound_body)(void* user, IgnisEntity e, uint32_t compound, uint32_t type, float mass, float friction, float restitution);
  /* Mesh from positions + triangle indices (flat-shaded, material 0; pass the material to spawn_mesh); member exists only if `size` covers it
   * (offsetof(IgnisHost, mesh_create) + sizeof(void*)). Returns the mesh id or IGNIS_NO_ASSET. */
  uint32_t (*mesh_create)(void* user, const float* xyz, uint32_t vertex_count, const uint32_t* indices, uint32_t triangle_count);
  /* member exists only if `size` covers it (offsetof(IgnisHost, physics_set_rolling_resistance) + sizeof(void*)) */
  IgnisResult (*physics_set_rolling_resistance)(void* user, IgnisEntity e, float resistance); /* metres: a torque of this times the normal force resists rolling (0 = free) */
  /* member exists only if `size` covers it (offsetof(IgnisHost, set_morph_weights) + sizeof(void*)) */
  /* sets the morph target weights of an entity that has a MorphWeights component (glTF nodes with morph targets get one): count values, at most 32 */
  IgnisResult (*set_morph_weights)(void* user, IgnisEntity e, const float* weights, uint32_t count);
  /* Audio (docs/AUDIO.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, audio_play) + sizeof(void*)).
   * Sources placed in the scene (AudioSource components) need no calls: the host starts and moves them. These are for sounds a script triggers itself. */
  /* Plays a .sound asset or a clip file (wav / ogg / flac / mp3). pos: world position, or NULL for a sound that is not placed in the world (UI, music).
   * volume / pitch multiply the sound's own settings (1 = unchanged). Returns a voice handle, or 0 when nothing played (see the host log). */
  uint32_t (*audio_play)(void* user, const char* sound, const float* pos, float volume, float pitch);
  IgnisResult (*audio_stop)(void* user, uint32_t voice, float fade_seconds);
  uint32_t (*audio_is_playing)(void* user, uint32_t voice);  /* 1 while the voice is alive */
  /* Moves / changes a playing voice. pos and vel may be NULL (unchanged); volume / pitch < 0 leave them as they are. */
  IgnisResult (*audio_set_voice)(void* user, uint32_t voice, const float* pos, const float* vel, float volume, float pitch);
  /* Sets the volume (dB) and mute of a mixer bus: "sfx", "music", "voice", "ambient" of the default mixer, or any gain node of the project mixer by name. */
  IgnisResult (*audio_set_bus)(void* user, const char* bus, float volume_db, uint32_t mute);
  /* Particle effects (docs/VFX.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, vfx_is_alive) + sizeof(void*)).
   * Emitters placed in a scene (ParticleEmitter components) need no calls: set their fields through the component API. These start fire-and-forget effects. */
  /* Starts a .vfx effect at a world matrix (16 floats, column-major; NULL = identity). seed 0 = derived. The effect removes itself once its particles are gone.
   * Returns a handle, or 0 if the file cannot be loaded or particle effects are not enabled (see the host log). */
  uint32_t (*vfx_spawn)(void* user, const char* effect, const float* world_matrix, uint32_t seed);
  IgnisResult (*vfx_move)(void* user, uint32_t effect, const float* world_matrix);   /* applies at the next update; its emitters inherit the velocity */
  IgnisResult (*vfx_burst)(void* user, uint32_t effect, const char* emitter, uint32_t count); /* emitter NULL or "" = every emitter */
  IgnisResult (*vfx_stop)(void* user, uint32_t effect);   /* stops emitting; live particles finish */
  uint32_t (*vfx_is_alive)(void* user, uint32_t effect);  /* 1 until the effect has finished and its particles are gone */
  /* Runtime UI (docs/UI.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, ui_pointer_over) + sizeof(void*)).
   * Canvases are UiCanvas components of the scene; `canvas` is the entity that has one (an entity with index 0xFFFFFFFF = the first canvas) and `node` the
   * "name" of a node in its .ui asset. All of them return IGNIS_ERR_INVALID_ARG when the UI is not enabled, the canvas is not loaded, or the node / its
   * widget kind does not fit. */
  /* Events of the latest frame (input handled since the previous update), at most `max`; returns how many were written. */
  uint32_t (*ui_events)(void* user, IgnisUiEvent* out, uint32_t max);
  /* Label / button / toggle / list item text, text field contents, (labels of other nodes: their own text). */
  IgnisResult (*ui_set_text)(void* user, IgnisEntity canvas, const char* node, const char* text);
  IgnisResult (*ui_get_text)(void* user, IgnisEntity canvas, const char* node, char* out, uint32_t capacity); /* NUL-terminated, truncated to fit */
  /* Slider value, toggle checked (0 / 1), list selected index. Setting does not raise an event. */
  IgnisResult (*ui_set_value)(void* user, IgnisEntity canvas, const char* node, float value);
  IgnisResult (*ui_get_value)(void* user, IgnisEntity canvas, const char* node, float* out);
  IgnisResult (*ui_set_visible)(void* user, IgnisEntity canvas, const char* node, uint32_t visible);
  IgnisResult (*ui_set_enabled)(void* user, IgnisEntity canvas, const char* node, uint32_t enabled);  /* widgets only */
  /* 1 when the pointer is over a UI widget (ignore the click in the game). */
  uint32_t (*ui_pointer_over)(void* user);
  /* Terrain ground queries (docs/TERRAIN.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, terrain_raycast) + sizeof(void*)).
   * They need a host with terrain enabled (ignis_run and the editor's Simulate have it); otherwise they return 0. Positions and directions are world space and
   * honour the terrain entity's Transform; the answers follow the transform matrices of the latest propagation. */
  /* Height of the first terrain whose footprint contains world (x, z): writes the surface height to *out_y and, if out_normal is not NULL, the unit surface normal. 1 = found. */
  uint32_t (*terrain_height)(void* user, float x, float z, float* out_y, float* out_normal);
  /* Nearest terrain surface along the ray (dir need not be unit length), up to max_distance; fills `out` like physics_raycast (entity = the terrain entity). 1 = hit. */
  uint32_t (*terrain_raycast)(void* user, const float origin[3], const float dir[3], float max_distance, IgnisRayHit* out);
  /* Entity lookup and picking; members below exist only if `size` covers them (check against offsetof(IgnisHost, screen_ray) + sizeof(void*)). */
  /* The first entity (in creation order) whose Name is exactly `name`. IGNIS_ERR_INVALID_ARG when there is none. */
  IgnisResult (*find_entity)(void* user, const char* name, IgnisEntity* out);
  /* Up to `max` entities whose Name starts with `prefix` (NULL or "" = every named entity), in creation order; returns how many were written. */
  uint32_t (*find_entities)(void* user, const char* prefix, IgnisEntity* out, uint32_t max);
  /* The entity's Name, NUL-terminated and truncated to `capacity`; returns its length (0 when it has none). */
  uint32_t (*entity_name)(void* user, IgnisEntity e, char* out, uint32_t capacity);
  /* The world-space ray through viewport pixel (x, y) of `camera` (an entity with Transform + Camera) for a viewport of vw x vh pixels: the pointer picks with
   * IgnisPointer's x, y, viewport_w, viewport_h. dir is a unit vector. Feed it to physics_raycast / terrain_raycast. */
  IgnisResult (*screen_ray)(void* user, IgnisEntity camera, float x, float y, uint32_t vw, uint32_t vh, float origin[3], float dir[3]);
  IgnisResult (*physics_angular_velocity)(void* user, IgnisEntity e, float out[3]);              /* radians per second, world axes */
  IgnisResult (*physics_set_angular_velocity)(void* user, IgnisEntity e, const float w[3]);
  /* Overlap queries; members below exist only if `size` covers them (check against offsetof(IgnisHost, physics_overlap_box) + sizeof(void*)).
   * The entities whose colliders touch a probe shape (sphere: world centre + radius; box: world centre, half extents, rotation quaternion x y z w, NULL = axis aligned),
   * only those whose layer is in `layer_mask`; triggers are not reported. Up to `max` entities are written to `out`; returns how many were found (at most `max`). */
  uint32_t (*physics_overlap_sphere)(void* user, const float center[3], float radius, uint32_t layer_mask, IgnisEntity* out, uint32_t max);
  uint32_t (*physics_overlap_box)(void* user, const float center[3], const float half[3], const float* rotation, uint32_t layer_mask, IgnisEntity* out, uint32_t max);
  /* Prefabs; the member exists only if `size` covers it (check against offsetof(IgnisHost, spawn_prefab) + sizeof(void*)).
   * Spawns a prefab file (*.prefab, made by the editor) into the world: its entities, components and hierarchy, with the root at `root` (NULL = the identity). Writes up to `max`
   * entities to `out` (the root first) and returns how many were created, 0 on failure (see the host log). The editor's cube, sphere and plane meshes map to the host's
   * primitives; meshes of imported glTF files, which a prefab names, are cleared (kNoAsset) -- give such entities a mesh yourself afterwards. Components the world does not know are skipped. */
  uint32_t (*spawn_prefab)(void* user, const char* path, const IgnisTransform* root, IgnisEntity* out, uint32_t max);
  /* Inverse kinematics; members below exist only if `size` covers them (check against offsetof(IgnisHost, ik_remove) + sizeof(void*)).
   * Constraints live in the host and are solved every frame after animation, in the order they were added, so they win over the animated pose: set the target every frame.
   * Handles are non-zero; 0 = failure. ik_add_two_bone: a two-bone chain (arm, leg) reaching `target`, bend steered by the pole point. ik_add_look_at: turns `joint` so
   * its local `forward_axis` (NULL = -Z) points at `target`, by at most `max_angle` radians (<= 0 = unlimited). ik_set_target moves a constraint's target (and the pole, if
   * non-NULL; a negative `weight` leaves the weight unchanged). Constraints whose entities are destroyed drop out on their own. */
  uint32_t (*ik_add_two_bone)(void* user, const IgnisIkTwoBone* chain);
  uint32_t (*ik_add_look_at)(void* user, IgnisEntity joint, const float target[3], const float* forward_axis, float weight, float max_angle);
  IgnisResult (*ik_set_target)(void* user, uint32_t handle, const float target[3], const float* pole, float weight);
  IgnisResult (*ik_remove)(void* user, uint32_t handle);
  /* Navigation; members below exist only if `size` covers them (check against offsetof(IgnisHost, nav_remove_obstacle) + sizeof(void*)). Needs a NavMesh volume in the scene;
   * without a baked mesh every query fails (0 / error).
   * nav_find_path: corner points from `start` to `end` (up to `max`, written to `out`); returns how many (0 = no path). *complete = 1 if the path reaches `end`, 0 if it only
   * gets as near as it can. nav_nearest_point: the closest point on the mesh within the half sizes `extent` (NULL = 2, 4, 2); 1 if found. nav_raycast: walks the segment over
   * the mesh surface; returns 1 if it is blocked (*t = fraction walked, `hit` the point, `normal` the wall's normal, pointing back into the mesh), 0 if it reaches `end`.
   * nav_random_point: a random point of the mesh within `radius` of `center` (0 = none found); `seed` varies the choice (the host mixes it with its own state).
   * nav_move_to / nav_stop: set the NavAgent component of `agent` to walk to a destination / stand still (the entity needs a NavAgent and Transform). nav_agent_info fills
   * `out` for an entity with a NavAgent (1) or returns 0. nav_add_obstacle: a box (centre, half extents, rotation quaternion xyzw, NULL = identity) or, if `cylinder`
   * is non-zero, a vertical cylinder (half[0] = radius, half[1] = half height) cut out of the mesh; returns a handle (0 = failure). nav_remove_obstacle removes it. */
  uint32_t (*nav_find_path)(void* user, const float start[3], const float end[3], const IgnisNavFilter* filter, IgnisNavPoint* out, uint32_t max, uint32_t* complete);
  uint32_t (*nav_nearest_point)(void* user, const float p[3], const float* extent, float out[3]);
  uint32_t (*nav_raycast)(void* user, const float start[3], const float end[3], const IgnisNavFilter* filter, float* t, float hit[3], float normal[3]);
  uint32_t (*nav_random_point)(void* user, const float center[3], float radius, uint32_t seed, float out[3]);
  IgnisResult (*nav_move_to)(void* user, IgnisEntity agent, const float dest[3]);
  IgnisResult (*nav_stop)(void* user, IgnisEntity agent);
  uint32_t (*nav_agent_info)(void* user, IgnisEntity agent, IgnisNavAgentInfo* out);
  uint32_t (*nav_add_obstacle)(void* user, const float centre[3], const float half[3], const float* rotation, uint32_t cylinder);
  IgnisResult (*nav_remove_obstacle)(void* user, uint32_t handle);
  /* Game AI; members below exist only if `size` covers them (check against offsetof(IgnisHost, ai_set_tree) + sizeof(void*)). Agents are entities with an AIAgent component.
   * ai_bb_get: a value of the agent's blackboard (1 = found). ai_bb_set / ai_bb_erase change it (a tree reads it on its next tick). ai_emit_sound: a noise at `pos` audible within
   * `loudness` metres (source = the entity making it, or an invalid entity, index 0xFFFFFFFF, for none). ai_agent_info: the tree's status and the AIPerception outputs (1 = the
   * entity has an AIAgent). ai_set_tree switches the AIAgent to another document / tree (file NULL = keep the document). */
  uint32_t (*ai_bb_get)(void* user, IgnisEntity agent, const char* key, IgnisAiValue* out);
  IgnisResult (*ai_bb_set)(void* user, IgnisEntity agent, const char* key, const IgnisAiValue* value);
  IgnisResult (*ai_bb_erase)(void* user, IgnisEntity agent, const char* key);
  IgnisResult (*ai_emit_sound)(void* user, const float pos[3], float loudness, IgnisEntity source);
  uint32_t (*ai_agent_info)(void* user, IgnisEntity agent, IgnisAiAgentInfo* out);
  IgnisResult (*ai_set_tree)(void* user, IgnisEntity agent, const char* file, const char* tree);
  /* Networking; members below exist only if `size` covers them (check against offsetof(IgnisHost, net_kick) + sizeof(void*)). They work when the process runs a session
   * (ignis_run --serve / --connect, or the editor's multiplayer play) and otherwise report mode 0 / fail.
   * net_mode: 0 offline, 1 server, 2 client. net_stats fills `out` (1 = there is a session). net_client_id: our id on the server (0 on the server / offline).
   * net_replicate (server): gives the entity a NetIdentity so it is replicated, owned by connection `owner` (0 = the server). net_id_of / net_entity map between local entities and
   * network ids (0 / an invalid entity if unknown). net_owner: the NetIdentity.owner of an entity (0 if none).
   * net_rpc_on registers the plugin to receive the calls named `name` (they arrive in ignis_script_net_rpc); net_rpc calls `name` on the other side with a payload of up to 60000
   * bytes: a client calls the server (`target` ignored), the server calls the client `target` or every client (target 0). reliable = 0 sends it unreliably (one datagram).
   * net_clients lists the connected client ids (server). net_kick disconnects one. net_enable_prediction (client and server; once, before the first input) turns on prediction
   * for components declared `predicted` in the rules: the plugin's ignis_script_net_step then runs on the server for every input and, predicted, on the client; net_input (client)
   * applies the input to our entity at once and sends it (max 255 bytes, dt in seconds). */
  uint32_t (*net_mode)(void* user);
  uint32_t (*net_stats)(void* user, IgnisNetStats* out);
  uint32_t (*net_client_id)(void* user);
  IgnisResult (*net_replicate)(void* user, IgnisEntity e, uint32_t owner);
  uint32_t (*net_id_of)(void* user, IgnisEntity e);
  IgnisEntity (*net_entity)(void* user, uint32_t net_id);
  uint32_t (*net_owner)(void* user, IgnisEntity e);
  IgnisResult (*net_rpc_on)(void* user, const char* name);
  IgnisResult (*net_rpc)(void* user, const char* name, const uint8_t* data, uint32_t size, uint32_t target, uint32_t reliable);
  uint32_t (*net_clients)(void* user, uint32_t* out, uint32_t max);
  IgnisResult (*net_enable_prediction)(void* user);
  uint32_t (*net_input)(void* user, const uint8_t* data, uint32_t size, float dt);
  IgnisResult (*net_kick)(void* user, uint32_t client);
  /* Peer-to-peer lockstep (members below exist only if `size` covers them: offsetof(IgnisHost, p2p_start) + sizeof(void*)). They work when the process runs a match
   * (ignis_run --p2p-host / --p2p-join, or the editor's lockstep play) and otherwise report phase 0 / fail. The match calls the plugin's ignis_script_p2p_step once per
   * frame, in the same order on every peer, with every player's input; the simulation must be a pure function of its state and those inputs (use the shared seed from
   * p2p_stats for random numbers; Rust has DetRng).
   * p2p_stats fills `out` (1 = there is a session). p2p_input sets the bytes of this peer's input for the frame it samples next (max 64 bytes; call it every frame).
   * p2p_peer describes another slot. p2p_world_checksum hashes the given components over all entities (use it in ignis_script_p2p_checksum). p2p_leave leaves the
   * match; p2p_start (lobby host, auto start off) starts it once everyone is connected. */
  uint32_t (*p2p_stats)(void* user, IgnisP2PStats* out);
  IgnisResult (*p2p_input)(void* user, const uint8_t* data, uint32_t size);
  uint32_t (*p2p_peer)(void* user, uint32_t slot, IgnisP2PPeer* out);
  uint64_t (*p2p_world_checksum)(void* user, const char* const* components, uint32_t count);
  IgnisResult (*p2p_leave)(void* user);
  IgnisResult (*p2p_start)(void* user);
  /* Sky and weather (docs/LIGHTING.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, weather_set) + sizeof(void*)).
   * They need a Sky in the scene and a host that runs it (ignis_run, the editor's Simulate); otherwise sky_info returns 0 and the others IGNIS_ERR_INVALID_ARG.
   * sky_info fills `out` (1 = there is a sky). sky_set_time moves the clock to `hours` (0..24) of the day it shows; sky_set_time_speed sets Sky.time_speed (game
   * seconds per real second, 0 stops the clock). weather_set changes the weather to a preset -- "clear", "fair", "cloudy", "overcast", "hazy" or "storm" -- blending
   * over `seconds` (< 0: the Weather component's transition; 0: at once); it adds a Weather component to the sky if there is none. */
  uint32_t (*sky_info)(void* user, IgnisSkyInfo* out);
  IgnisResult (*sky_set_time)(void* user, float hours);
  IgnisResult (*sky_set_time_speed)(void* user, float speed);
  IgnisResult (*weather_set)(void* user, const char* preset, float seconds);
  /* Input actions and named keys (docs/PROJECTS.md, "Input actions"); members below exist only if `size` covers them (check against
   * offsetof(IgnisHost, input_key) + sizeof(void*)). input_action writes the IGNIS_INPUT_* flags of an action of the project's settings to *flags and
   * returns 1, or returns 0 (flags 0) when the project has no such action. input_key does the same for one key by name ("Space", "W", "F5", "MouseLeft",
   * ...; 0 for an unknown name). Keys are up while the game window (the editor's viewport) does not have focus and in headless runs. */
  uint32_t (*input_action)(void* user, const char* name, uint32_t* flags);
  uint32_t (*input_key)(void* user, const char* key, uint32_t* flags);
  /* The clouds' settings (docs/LIGHTING.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, clouds_set) + sizeof(void*)).
   * clouds_get fills `out` from the sky's Clouds component and returns 1 (0 without a sky system, a Sky, or a Clouds component on it). clouds_set writes
   * them back (out-of-range values are clamped when the sky next updates; NaN or infinite ones are refused: IGNIS_ERR_INVALID_ARG, nothing changed). */
  uint32_t (*clouds_get)(void* user, IgnisCloudSettings* out);
  IgnisResult (*clouds_set)(void* user, const IgnisCloudSettings* in);
  /* Brushes and BSP visibility (docs/BRUSHES.md, "Scripts"); members below exist only if `size` covers them (check against
   * offsetof(IgnisHost, bsp_box_visible) + sizeof(void*)). They work in hosts that run brushes (ignis_run, the editor's Simulate).
   * brush_spawn adds the brushes of a shape filling the world box min..max (stairs give one brush per step, the others one), each an entity
   * with a Transform at its centre, after every existing brush in CSG order; op 0 adds solid, 1 subtracts. It writes up to `max` entities to
   * `out` (may be null) and returns how many brushes it made (0: bad arguments). Their meshes and colliders appear at the next update; destroy
   * the entities to remove them. brush_info fills `out` for a brush entity (1) or returns 0. brush_set_material sets the material
   * (create_material) of one face, or of every face with face 0xFFFFFFFF (IGNIS_NO_ASSET: the default grid).
   * bsp_info fills `out` and returns 1, or 0 when no brush shows a face (no tree). bsp_locate fills `out` for a point (1 inside the tree's
   * box, 0 outside or no tree). bsp_can_see answers whether anything at `to` could be seen from `from` by the potentially visible sets:
   * 0 only when it surely cannot (different sealed areas, no line of sight through the portals, or either point in solid space), 1 otherwise,
   * including points outside the tree's box and worlds with no brushes. bsp_box_visible does the same for a world box. PVS answers are
   * conservative and ignore entities: use them to skip work (AI, sounds, effects) for what is out of sight, not as a line-of-sight test. */
  uint32_t (*brush_spawn)(void* user, uint32_t shape, const float min[3], const float max[3], uint32_t op, IgnisEntity* out, uint32_t max_out);
  uint32_t (*brush_info)(void* user, IgnisEntity brush, IgnisBrushInfo* out);
  IgnisResult (*brush_set_material)(void* user, IgnisEntity brush, uint32_t face, uint32_t material);
  uint32_t (*bsp_info)(void* user, IgnisBspInfo* out);
  uint32_t (*bsp_locate)(void* user, const float p[3], IgnisBspPoint* out);
  uint32_t (*bsp_can_see)(void* user, const float from[3], const float to[3]);
  uint32_t (*bsp_box_visible)(void* user, const float from[3], const float min[3], const float max[3]);
  /* Character controllers (docs/CHARACTER.md); members below exist only if `size` covers them (check against offsetof(IgnisHost, character_info) +
   * sizeof(void*)). character_add gives an entity with a Transform (its feet) a CharacterController (radius / height <= 0: the defaults 0.35 / 1.8)
   * and, if it has no Collider, a matching capsule; `player` 1 hands it the keyboard, mouse and camera in ignis_run and the editor's Play.
   * character_move sets what it does from now on: walk along `move` (world space, y ignored, length <= 1 is the share of full speed), run, and
   * jump once if grounded (jump 1). The host moves characters after each physics step, over terrain, meshes, brushes and other colliders.
   * character_info fills `out` (1) or returns 0 if `e` has no controller. */
  IgnisResult (*character_add)(void* user, IgnisEntity e, float radius, float height, uint32_t player);
  IgnisResult (*character_move)(void* user, IgnisEntity e, const float move[3], uint32_t run, uint32_t jump);
  uint32_t (*character_info)(void* user, IgnisEntity e, IgnisCharacterInfo* out);
  /* Material graphs (docs/MATERIALS.md#scripts); members below exist only if `size` covers them (check against offsetof(IgnisHost,
   * material_set_texture) + sizeof(void*)). material_graph_load compiles a .igmat file once (a relative path starts at the working directory)
   * and returns its graph index (the same file again: the same index), or IGNIS_NO_ASSET when it cannot be read (the host logs why); a graph
   * with errors loads but draws as the plain material. material_set_graph makes a material (create_material) an instance of a graph
   * (IGNIS_NO_ASSET: none again); its parameters start at the graph's defaults and belong to that material alone. material_set_param sets
   * one scalar / vector parameter by name (`value`: 4 floats, a scalar uses value[0]); material_get_param fills `out` with the value the
   * material draws with (1) or returns 0. material_set_texture points a texture parameter at an image file (NULL or "": the graph's default),
   * loaded on first use. Changing parameters needs no recompiling. Errors: IGNIS_ERR_INVALID_ARG (bad material, graph, name or kind). */
  uint32_t (*material_graph_load)(void* user, const char* path);
  IgnisResult (*material_set_graph)(void* user, uint32_t material, uint32_t graph);
  IgnisResult (*material_set_param)(void* user, uint32_t material, const char* name, const float value[4]);
  uint32_t (*material_get_param)(void* user, uint32_t material, const char* name, float out[4]);
  IgnisResult (*material_set_texture)(void* user, uint32_t material, const char* name, const char* path);
  /* Lumina GI (docs/GLOBAL_ILLUMINATION.md#scripts); members below exist only if `size` covers them (check against offsetof(IgnisHost, gi_reset) +
   * sizeof(void*)). They work in hosts that run GI (ignis_run, the editor's Simulate) once a GiVolume is in the scene. gi_info fills `out` (1) or
   * returns 0 without a volume. gi_sample gives the bounced light arriving at `p` on a surface facing `n` (rgb, in the units of envDiffuse: irradiance / pi,
   * times the volume's intensity) and in out[3] how much the probes cover p (0 outside every level); it returns 1 when out[3] > 0. Use it for "how
   * lit is this spot" (stealth, AI, exposure hints); add the direct lights yourself if you need them. gi_set_quality sets the scalability (0 low ..
   * 3 epic; IGNIS_ERR_INVALID_ARG above). gi_reset forgets the probes: they are traced again from scratch (after teleporting far, say). */
  uint32_t (*gi_info)(void* user, IgnisGiInfo* out);
  uint32_t (*gi_sample)(void* user, const float p[3], const float n[3], float out[4]);
  IgnisResult (*gi_set_quality)(void* user, uint32_t quality);
  IgnisResult (*gi_reset)(void* user);
} IgnisHost;

typedef struct IgnisScriptContext {
  uint32_t abi_version;       /* IGNIS_SCRIPT_ABI_VERSION */
  uint32_t size;              /* sizeof(IgnisScriptContext) */
  const IgnisApi* api;
  const IgnisHost* host;
  IgnisWorld* world;          /* core components already registered (ids in `core`) */
  IgnisCore core;
  IgnisEntity camera;         /* the entity the host renders from (Transform + Camera) */
  double time;                /* seconds since the script started (kept across hot reloads) */
  float dt;                   /* seconds since the previous update (0 in start) */
  uint64_t frame;
  IgnisInput input;
  IgnisRenderSettings render;
  IgnisPointer pointer;       /* appended: present only if `size` covers it */
  IgnisPostSettings post;     /* appended: present only if `size` covers it; the host reads it every frame like `render` */
} IgnisScriptContext;

/* --- what a plugin exports ----------------------------------------------------------------------------------------- */
IGNIS_SCRIPT_EXPORT uint32_t ignis_script_abi(void);              /* return IGNIS_SCRIPT_ABI_VERSION */
IGNIS_SCRIPT_EXPORT int ignis_script_start(IgnisScriptContext*);  /* 0 = ok; nonzero aborts the host (use ignis log to say why) */
IGNIS_SCRIPT_EXPORT void ignis_script_update(IgnisScriptContext*);
IGNIS_SCRIPT_EXPORT void ignis_script_stop(IgnisScriptContext*);  /* before unloading / on exit; optional cleanup */
/* Optional: runs the `action` nodes of AI trees that the engine does not know. Returns 0 failure, 1 success, 2 running. */
IGNIS_SCRIPT_EXPORT uint32_t ignis_script_ai_action(IgnisScriptContext*, const IgnisAiAction*);
/* Optional (multiplayer): a call of an RPC registered with net_rpc_on. `from` is the calling client's id on the server, 0 on a client. */
IGNIS_SCRIPT_EXPORT void ignis_script_net_rpc(IgnisScriptContext*, const char* name, uint32_t from, const uint8_t* data, uint32_t size);
/* Optional (multiplayer): session events. kind: 1 client connected (server; id = client), 2 client disconnected (server), 3 welcomed by the server (client; id = our client id),
 * 4 disconnected from the server (client), 5 a replicated entity appeared (client; e), 6 a replicated entity is about to disappear (client; e). */
IGNIS_SCRIPT_EXPORT void ignis_script_net_event(IgnisScriptContext*, uint32_t kind, uint32_t id, IgnisEntity e);
/* Optional (multiplayer prediction): applies one input command to the entity `e` (the player's own); must depend only on replicated state, the input and dt. */
IGNIS_SCRIPT_EXPORT void ignis_script_net_step(IgnisScriptContext*, IgnisEntity e, const uint8_t* input, uint32_t size, float dt);
/* Optional (lockstep): simulate frame `frame` with the inputs of all `count` players (indexed by slot). Called identically on every peer. */
IGNIS_SCRIPT_EXPORT void ignis_script_p2p_step(IgnisScriptContext*, uint32_t frame, const IgnisP2PInput* inputs, uint32_t count);
/* Optional (lockstep): a checksum of the simulation state, compared between peers every few frames to detect divergence. */
IGNIS_SCRIPT_EXPORT uint64_t ignis_script_p2p_checksum(IgnisScriptContext*);
/* Optional (lockstep rollback; both or neither): the complete simulation state as canonical bytes. save writes up to `capacity` bytes and returns the size it needs
 * (call again with a bigger buffer if the result exceeds `capacity`); load restores it. */
IGNIS_SCRIPT_EXPORT uint32_t ignis_script_p2p_save(IgnisScriptContext*, uint8_t* out, uint32_t capacity);
IGNIS_SCRIPT_EXPORT void ignis_script_p2p_load(IgnisScriptContext*, const uint8_t* data, uint32_t size);
/* Optional (lockstep): match events. kind: 1 started (slot = ours, value = players), 2 a player left (slot; value = the first frame without them),
 * 3 desync detected (slot = the player whose checksum differs; value = the frame), 4 the match ended (value 0) or the session failed (value 1),
 * 5 a player joined the running match (slot; value = the first frame with them; needs late join, see ignis_run --p2p-late-join: the simulation state is then sent with
 * save / load above, which are required). */
IGNIS_SCRIPT_EXPORT void ignis_script_p2p_event(IgnisScriptContext*, uint32_t kind, uint32_t slot, uint32_t value);

#ifdef __cplusplus
}
#endif
#endif /* IGNIS_SCRIPT_H */
