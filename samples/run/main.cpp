// ignis_run: the scripting runtime. Loads a script plugin (include/ignis/script.h; Rust, C, C++, ...), a scene and/or glTF
// models, and runs the script every frame in a window (or headless) with hot reload.
//   ignis_run --script PLUGIN               run PLUGIN (.dll / .so / .dylib) in a window; edit + rebuild it while running
//   --scene FILE.json                       load a JSON scene first (core components; mesh/material indices refer to the
//                                           runtime's tables: primitives get created on demand by scripts)
//   --gltf FILE                             instantiate a .gltf/.glb into the world before the script starts
//   --graph FILE.json [--param name=value]  drive model 0 of --gltf with an animation graph (blending + state machine)
//   --collide                               also give every --gltf model a static triangle-mesh collider (physics)
//   --play                                  start every animation clip of the --gltf model (looping) without a script
//   --fly                                   free-fly camera (WASD, Q/E, mouse with the right button) before the script runs
//   --api vulkan|d3d12                      backend (default: vulkan, or d3d12 in a build without Vulkan)
//   --headless OUT.png --frames N           offscreen: run N frames at a fixed 1/60 s step and write the last as a PNG
//   --hdr FILE.hdr                          image-based lighting from a Radiance HDR map
//   --no-hot-reload                         do not watch the plugin file
//   --validation                            enable the API's validation / debug layer
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <memory>
#include <string>
#include <vector>

#include "abi/abi_internal.h"
#include "png_write.h"
#include "scene/fly_camera.h"
#include "physics/hull.h"
#include "physics/physics.h"
#include "scene/transform.h"
#include "scene_app.h"
#include "script/script_runtime.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/gltf.h"
#include "asset/image.h"
#include "asset/animation.h"
#include "asset/animation_graph.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#endif

using namespace ignis;

namespace {

struct Options {
  std::string api, script, scene, gltf, hdr, headless_png;
  int frames = -1;
  std::string graph;
  std::vector<std::pair<std::string, float>> params;
  bool validation = false, fly = false, hot_reload = true, play = false, collide = false;
};

// What the script's IgnisHost callbacks act on.
struct HostState {
  SceneAssets* assets = nullptr;
#ifdef IGNIS_WITH_ASSETS
  AnimationSet anims;
  struct Model {
    uint32_t first = 0, count = 0;  // this model's range in `anims`
    Rig rig;
    std::vector<std::shared_ptr<const gltf::Animation>> clips;
    std::unique_ptr<AnimationController> graph;
  };
  std::vector<Model> models;
  bool autoplay = false;
#endif
  IgnisWorld* cworld = nullptr;
  PhysicsWorld physics;
  bool quit = false;
  uint32_t primitive[5] = {kNoAsset, kNoAsset, kNoAsset, kNoAsset, kNoAsset};
  bool collide_gltf = false;
};

uint32_t host_primitive(void* user, uint32_t kind) {
  auto* h = static_cast<HostState*>(user);
  if (kind > 4) return kNoAsset;
  if (h->primitive[kind] == kNoAsset) {
    h->assets->meshes.push_back(kind == IGNIS_PRIMITIVE_CUBE     ? make_box_mesh(0.5f, 0.5f, 0.5f, 0)
                                : kind == IGNIS_PRIMITIVE_SPHERE ? make_sphere_mesh(0.5f, 32, 0)
                                : kind == IGNIS_PRIMITIVE_CAPSULE ? make_capsule_mesh(0.5f, 0.5f, 32, 0)
                                : kind == IGNIS_PRIMITIVE_PRISM ? make_prism_mesh(0.5f, 0.5f, 6, 0)
                                                                  : make_plane_mesh(1.f, 1.f, 1.f, 0));
    h->primitive[kind] = uint32_t(h->assets->meshes.size() - 1);
  }
  return h->primitive[kind];
}

uint32_t host_mesh_create(void* user, const float* xyz, uint32_t nv, const uint32_t* idx, uint32_t nt) {
  auto* h = static_cast<HostState*>(user);
  if (!xyz || !idx || nv == 0 || nt == 0) return kNoAsset;
  for (uint64_t i = 0; i < uint64_t(nt) * 3; ++i) if (idx[i] >= nv) return kNoAsset;
  MeshData m;
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  for (uint32_t t = 0; t < nt; ++t) {
    const float* p[3] = {xyz + size_t(idx[t * 3]) * 3, xyz + size_t(idx[t * 3 + 1]) * 3, xyz + size_t(idx[t * 3 + 2]) * 3};
    const float e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]}, e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
    float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    for (float& c : n) c = l > 1e-20f ? c / l : 0.f;
    for (int k = 0; k < 3; ++k) {
      Vertex v{};
      for (int a = 0; a < 3; ++a) { v.pos[a] = p[k][a]; v.normal[a] = n[a]; lo[a] = std::min(lo[a], p[k][a]); hi[a] = std::max(hi[a], p[k][a]); }
      m.vertices.push_back(v);
      m.indices.push_back(uint32_t(t * 3 + uint32_t(k)));
    }
  }
  SubMesh s;
  s.index_count = uint32_t(m.indices.size());
  s.material = 0;
  for (int a = 0; a < 3; ++a) { s.bmin[a] = lo[a]; s.bmax[a] = hi[a]; }
  m.submeshes.push_back(s);
  h->assets->meshes.push_back(std::move(m));
  return uint32_t(h->assets->meshes.size() - 1);
}

uint32_t host_material(void* user, const IgnisMaterialDesc* d) {
  if (!d) return kNoAsset;
  auto* h = static_cast<HostState*>(user);
  MaterialData m;
  for (int i = 0; i < 4; ++i) m.base_color[i] = d->base_color[i];
  m.metallic = d->metallic;
  m.roughness = d->roughness;
  for (int i = 0; i < 3; ++i) m.emissive[i] = d->emissive[i];
  if (m.base_color[3] < 0.999f) m.alpha = MaterialAlpha::Blend;
  h->assets->materials.push_back(m);
  return uint32_t(h->assets->materials.size() - 1);
}

IgnisResult host_gltf(void* user, const char* path) {
#ifdef IGNIS_WITH_ASSETS
  auto* h = static_cast<HostState*>(user);
  try {
    gltf::Asset asset = gltf::load_file(path);
    std::vector<std::string> warnings;
    GltfAppend base = append_gltf(*h->assets, asset, &warnings);
    for (const auto& w : warnings) std::fprintf(stderr, "assets: %s\n", w.c_str());
    InstantiateOptions io;
    io.mesh_base = base.mesh_base;
    io.assets = h->assets;
    const std::vector<Entity> nodes = instantiate(cpp_world(h->cworld), asset, -1, io);
    if (h->collide_gltf) {
      std::vector<float> xyz;
      std::vector<uint32_t> idx;
      collision_triangles(asset, -1, &xyz, &idx);
      if (!idx.empty()) {
        const uint32_t id = h->physics.add_mesh(xyz.data(), xyz.size() / 3, idx.data(), idx.size() / 3);
        World& w = cpp_world(h->cworld);
        const Entity e = w.create();
        w.add(e, Transform{});
        Collider c;
        c.shape = uint32_t(ColliderShape::Mesh);
        c.mesh = id;
        w.add(e, c);
        RigidBody rb;
        rb.type = uint32_t(BodyType::Static);
        rb.friction = 0.6f;
        w.add(e, rb);
      }
    }
    const uint32_t first = h->anims.add_asset(asset, nodes);
    if (!asset.animations.empty()) {
      HostState::Model m;
      m.first = first;
      m.count = uint32_t(h->anims.size()) - first;
      m.rig = make_rig(asset, nodes);
      for (uint32_t i = 0; i < m.count; ++i) m.clips.push_back(h->anims.get(first + i)->clip_ptr());
      h->models.push_back(std::move(m));
    }
    if (h->autoplay)
      for (size_t i = first; i < h->anims.size(); ++i) h->anims.get(uint32_t(i))->playing = true;
    return IGNIS_OK;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "cannot load %s: %s\n", path, e.what());
    return IGNIS_ERR_SCENE;
  }
#else
  (void)user; (void)path;
  return IGNIS_ERR_INTERNAL;
#endif
}

#ifdef IGNIS_WITH_ASSETS
uint32_t host_anim_count(void* user) { return uint32_t(static_cast<HostState*>(user)->anims.size()); }
const char* host_anim_name(void* user, uint32_t i) {
  Animator* a = static_cast<HostState*>(user)->anims.get(i);
  return a ? a->clip().name.c_str() : nullptr;
}
float host_anim_duration(void* user, uint32_t i) {
  Animator* a = static_cast<HostState*>(user)->anims.get(i);
  return a ? a->clip().duration : 0.f;
}
IgnisResult host_anim_play(void* user, uint32_t i, uint32_t loop, float speed) {
  Animator* a = static_cast<HostState*>(user)->anims.get(i);
  if (!a) return IGNIS_ERR_INVALID_ARG;
  a->loop = loop != 0;
  a->speed = speed;
  a->time = speed < 0.f ? a->clip().duration : 0.f;
  a->playing = true;
  return IGNIS_OK;
}
uint32_t host_model_count(void* user) { return uint32_t(static_cast<HostState*>(user)->models.size()); }
IgnisResult host_graph_load(void* user, uint32_t model, const char* path) {
  auto* h = static_cast<HostState*>(user);
  if (model >= h->models.size() || !path) return IGNIS_ERR_INVALID_ARG;
  HostState::Model& m = h->models[model];
  try {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error(std::string("cannot open ") + path);
    std::stringstream ss;
    ss << f.rdbuf();
    auto ctl = std::make_unique<AnimationController>(m.rig, m.clips);
    load_animation_graph(*ctl, ss.str());
    if (ctl->current_state() < 0) ctl->start(0);
    for (uint32_t i = 0; i < m.count; ++i) h->anims.get(m.first + i)->playing = false;  // the graph drives this model now
    m.graph = std::move(ctl);
    return IGNIS_OK;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "graph %s: %s\n", path, e.what());
    return IGNIS_ERR_SCENE;
  }
}
IgnisResult host_graph_set_float(void* user, uint32_t model, const char* name, float v) {
  auto* h = static_cast<HostState*>(user);
  if (model >= h->models.size() || !h->models[model].graph || !name) return IGNIS_ERR_INVALID_ARG;
  h->models[model].graph->set_float(name, v);
  return IGNIS_OK;
}
IgnisResult host_graph_trigger(void* user, uint32_t model, const char* name) {
  auto* h = static_cast<HostState*>(user);
  if (model >= h->models.size() || !h->models[model].graph || !name) return IGNIS_ERR_INVALID_ARG;
  h->models[model].graph->trigger(name);
  return IGNIS_OK;
}
IgnisResult host_graph_crossfade(void* user, uint32_t model, const char* state, float seconds) {
  auto* h = static_cast<HostState*>(user);
  if (model >= h->models.size() || !h->models[model].graph || !state) return IGNIS_ERR_INVALID_ARG;
  AnimationController& c = *h->models[model].graph;
  return c.crossfade(c.state_index(state), seconds) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
const char* host_graph_state(void* user, uint32_t model) {
  auto* h = static_cast<HostState*>(user);
  if (model >= h->models.size() || !h->models[model].graph) return nullptr;
  const AnimationController& c = *h->models[model].graph;
  return c.current_state() < 0 ? nullptr : c.state(c.current_state()).name.c_str();
}
IgnisResult host_anim_stop(void* user, uint32_t i) {
  Animator* a = static_cast<HostState*>(user)->anims.get(i);
  if (!a) return IGNIS_ERR_INVALID_ARG;
  a->playing = false;
  return IGNIS_OK;
}
#endif

IgnisResult host_phys_add(void* user, IgnisEntity ie, const IgnisBodyDesc* d) {
  World& w = cpp_world(static_cast<HostState*>(user)->cworld);
  const Entity e{ie.index, ie.generation};
  if (!d || !w.alive(e) || !w.has<Transform>(e)) return IGNIS_ERR_INVALID_ARG;
  Collider c;
  c.shape = d->shape == IGNIS_SHAPE_SPHERE ? uint32_t(ColliderShape::Sphere) : d->shape == IGNIS_SHAPE_CAPSULE ? uint32_t(ColliderShape::Capsule) : uint32_t(ColliderShape::Box);
  for (int i = 0; i < 3; ++i) { c.size[i] = d->size[i]; c.offset[i] = d->offset[i]; }
  w.add(e, c);
  if (d->type != IGNIS_BODY_STATIC) {
    RigidBody rb;
    rb.type = d->type == IGNIS_BODY_KINEMATIC ? uint32_t(BodyType::Kinematic) : uint32_t(BodyType::Dynamic);
    rb.mass = d->mass;
    rb.restitution = d->restitution;
    rb.friction = d->friction;
    w.add(e, rb);
  }
  return IGNIS_OK;
}
void host_phys_gravity(void* user, float x, float y, float z) {
  float* g = static_cast<HostState*>(user)->physics.settings.gravity;
  g[0] = x; g[1] = y; g[2] = z;
}
RigidBody* host_body(void* user, IgnisEntity ie) {
  World& w = cpp_world(static_cast<HostState*>(user)->cworld);
  const Entity e{ie.index, ie.generation};
  return w.alive(e) && w.has<RigidBody>(e) ? w.get<RigidBody>(e) : nullptr;
}
IgnisResult host_phys_impulse(void* user, IgnisEntity e, const float impulse[3]) {
  if (!host_body(user, e)) return IGNIS_ERR_INVALID_ARG;
  apply_impulse(cpp_world(static_cast<HostState*>(user)->cworld), Entity{e.index, e.generation}, impulse);
  return IGNIS_OK;
}
IgnisResult host_phys_set_velocity(void* user, IgnisEntity e, const float v[3]) {
  RigidBody* rb = host_body(user, e);
  if (!rb) return IGNIS_ERR_INVALID_ARG;
  for (int i = 0; i < 3; ++i) rb->linear_velocity[i] = v[i];
  return IGNIS_OK;
}
IgnisResult host_phys_velocity(void* user, IgnisEntity e, float out[3]) {
  RigidBody* rb = host_body(user, e);
  if (!rb) return IGNIS_ERR_INVALID_ARG;
  for (int i = 0; i < 3; ++i) out[i] = rb->linear_velocity[i];
  return IGNIS_OK;
}
uint32_t host_phys_raycast(void* user, const float o[3], const float d[3], float max_distance, IgnisRayHit* out) {
  auto* h = static_cast<HostState*>(user);
  RayHit hit;
  if (!h->physics.raycast(cpp_world(h->cworld), o, d, max_distance, &hit)) return 0;
  if (out) {
    out->entity = {hit.entity.index, hit.entity.generation};
    out->distance = hit.distance;
    for (int i = 0; i < 3; ++i) { out->point[i] = hit.point[i]; out->normal[i] = hit.normal[i]; }
  }
  return 1;
}
IgnisResult host_phys_add_joint(void* user, const IgnisJointDesc* d, IgnisEntity* out) {
  World& w = cpp_world(static_cast<HostState*>(user)->cworld);
  if (!d || d->type > IGNIS_JOINT_CONE) return IGNIS_ERR_INVALID_ARG;
  Joint j;
  j.type = d->type;
  j.a = d->a.index == IGNIS_NO_ENTITY ? Entity{} : Entity{d->a.index, d->a.generation};
  j.b = d->b.index == IGNIS_NO_ENTITY ? Entity{} : Entity{d->b.index, d->b.generation};
  for (int i = 0; i < 3; ++i) { j.anchor_a[i] = d->anchor_a[i]; j.anchor_b[i] = d->anchor_b[i]; j.axis_a[i] = d->axis_a[i]; j.axis_b[i] = d->axis_b[i]; }
  j.limit_min = d->limit_min; j.limit_max = d->limit_max;
  j.motor_speed = d->motor_speed; j.motor_torque = d->motor_torque;
  j.rest_length = d->rest_length; j.frequency = d->frequency; j.damping_ratio = d->damping_ratio;
  j.break_force = d->break_force; j.collide_connected = d->collide_connected;
  const Entity e = w.create();
  w.add(e, j);
  if (out) *out = {e.index, e.generation};
  return IGNIS_OK;
}
IgnisResult host_phys_wake(void* user, IgnisEntity e) {
  auto* h = static_cast<HostState*>(user);
  if (!host_body(user, e)) return IGNIS_ERR_INVALID_ARG;
  h->physics.wake(cpp_world(h->cworld), Entity{e.index, e.generation});
  return IGNIS_OK;
}
uint32_t host_phys_is_sleeping(void* user, IgnisEntity e) {
  auto* h = static_cast<HostState*>(user);
  return h->physics.is_sleeping(cpp_world(h->cworld), Entity{e.index, e.generation}) ? 1 : 0;
}
IgnisResult host_phys_add_mesh(void* user, const float* xyz, uint32_t nv, const uint32_t* idx, uint32_t nt, uint32_t* out) {
  if (!xyz || !idx || !out || nv == 0 || nt == 0) return IGNIS_ERR_INVALID_ARG;
  for (uint64_t i = 0; i < uint64_t(nt) * 3; ++i) if (idx[i] >= nv) return IGNIS_ERR_INVALID_ARG;
  *out = static_cast<HostState*>(user)->physics.add_mesh(xyz, nv, idx, nt);
  return IGNIS_OK;
}
IgnisResult host_phys_add_mesh_body(void* user, IgnisEntity ie, uint32_t mesh, float friction, float restitution) {
  auto* h = static_cast<HostState*>(user);
  World& w = cpp_world(h->cworld);
  const Entity e{ie.index, ie.generation};
  if (!w.alive(e) || !w.has<Transform>(e) || mesh >= h->physics.mesh_count()) return IGNIS_ERR_INVALID_ARG;
  Collider c;
  c.shape = uint32_t(ColliderShape::Mesh);
  c.mesh = mesh;
  w.add(e, c);
  RigidBody rb;
  rb.type = uint32_t(BodyType::Static);
  rb.friction = friction;
  rb.restitution = restitution;
  w.add(e, rb);
  return IGNIS_OK;
}
IgnisResult host_phys_add_hull(void* user, const float* xyz, uint32_t nv, uint32_t* out) {
  if (!xyz || !out || nv < 4) return IGNIS_ERR_INVALID_ARG;
  const uint32_t id = static_cast<HostState*>(user)->physics.add_hull(xyz, nv);
  if (id == UINT32_MAX) return IGNIS_ERR_INVALID_ARG;
  *out = id;
  return IGNIS_OK;
}
IgnisResult host_phys_add_hull_body(void* user, IgnisEntity ie, uint32_t hull, uint32_t type, float mass, float friction, float restitution) {
  auto* h = static_cast<HostState*>(user);
  World& w = cpp_world(h->cworld);
  const Entity e{ie.index, ie.generation};
  if (!w.alive(e) || !w.has<Transform>(e) || hull >= h->physics.hull_count() || type > IGNIS_BODY_KINEMATIC) return IGNIS_ERR_INVALID_ARG;
  Collider c;
  c.shape = uint32_t(ColliderShape::Hull);
  c.mesh = hull;
  w.add(e, c);
  RigidBody rb;
  rb.type = type;
  rb.mass = mass;
  rb.friction = friction;
  rb.restitution = restitution;
  w.add(e, rb);
  return IGNIS_OK;
}
IgnisResult host_phys_set_ccd(void* user, IgnisEntity e, uint32_t enable) {
  RigidBody* rb = host_body(user, e);
  if (!rb) return IGNIS_ERR_INVALID_ARG;
  rb->ccd = enable ? 1 : 0;
  return IGNIS_OK;
}
IgnisResult host_phys_set_filter(void* user, IgnisEntity ie, uint32_t layer, uint32_t mask) {
  World& w = cpp_world(static_cast<HostState*>(user)->cworld);
  const Entity e{ie.index, ie.generation};
  if (!w.alive(e) || !w.has<Collider>(e)) return IGNIS_ERR_INVALID_ARG;
  w.get<Collider>(e)->layer = layer;
  w.get<Collider>(e)->mask = mask;
  return IGNIS_OK;
}
IgnisResult host_phys_set_trigger(void* user, IgnisEntity ie, uint32_t enable) {
  World& w = cpp_world(static_cast<HostState*>(user)->cworld);
  const Entity e{ie.index, ie.generation};
  if (!w.alive(e) || !w.has<Collider>(e)) return IGNIS_ERR_INVALID_ARG;
  w.get<Collider>(e)->trigger = enable ? 1 : 0;
  return IGNIS_OK;
}
uint32_t host_phys_trigger_events(void* user, IgnisTriggerEvent* out, uint32_t max) {
  const auto& evs = static_cast<HostState*>(user)->physics.trigger_events();
  uint32_t n = 0;
  for (const TriggerEvent& ev : evs) {
    if (!out || n >= max) break;
    out[n++] = {{ev.trigger.index, ev.trigger.generation}, {ev.other.index, ev.other.generation}, ev.enter ? 1u : 0u};
  }
  return n;
}
uint32_t host_phys_raycast_mask(void* user, const float o[3], const float d[3], float max_distance, uint32_t mask, IgnisRayHit* out) {
  auto* h = static_cast<HostState*>(user);
  RayHit hit;
  if (!h->physics.raycast(cpp_world(h->cworld), o, d, max_distance, &hit, mask)) return 0;
  if (out) {
    out->entity = {hit.entity.index, hit.entity.generation};
    out->distance = hit.distance;
    for (int i = 0; i < 3; ++i) { out->point[i] = hit.point[i]; out->normal[i] = hit.normal[i]; }
  }
  return 1;
}
IgnisResult host_phys_add_decomposition(void* user, const float* xyz, uint32_t nv, const uint32_t* idx, uint32_t nt, uint32_t resolution, uint32_t max_hulls,
                                        uint32_t* out, uint32_t* out_parts) {
  if (!xyz || !idx || !out || nv == 0 || nt == 0) return IGNIS_ERR_INVALID_ARG;
  for (uint64_t i = 0; i < uint64_t(nt) * 3; ++i) if (idx[i] >= nv) return IGNIS_ERR_INVALID_ARG;
  DecomposeSettings ds;
  if (resolution) ds.resolution = int(resolution);
  if (max_hulls) ds.max_hulls = int(max_hulls);
  size_t parts = 0;
  const uint32_t id = static_cast<HostState*>(user)->physics.add_convex_decomposition(xyz, nv, idx, nt, ds, &parts);
  if (id == UINT32_MAX) return IGNIS_ERR_INVALID_ARG;
  *out = id;
  if (out_parts) *out_parts = uint32_t(parts);
  return IGNIS_OK;
}
IgnisResult host_phys_add_compound_body(void* user, IgnisEntity ie, uint32_t compound, uint32_t type, float mass, float friction, float restitution) {
  auto* h = static_cast<HostState*>(user);
  World& w = cpp_world(h->cworld);
  const Entity e{ie.index, ie.generation};
  if (!w.alive(e) || !w.has<Transform>(e) || compound >= h->physics.compound_count() || type > IGNIS_BODY_KINEMATIC) return IGNIS_ERR_INVALID_ARG;
  Collider c;
  c.shape = uint32_t(ColliderShape::Compound);
  c.mesh = compound;
  w.add(e, c);
  RigidBody rb;
  rb.type = type;
  rb.mass = mass;
  rb.friction = friction;
  rb.restitution = restitution;
  w.add(e, rb);
  return IGNIS_OK;
}
IgnisResult host_phys_set_rolling(void* user, IgnisEntity e, float r) {
  RigidBody* rb = host_body(user, e);
  if (!rb) return IGNIS_ERR_INVALID_ARG;
  rb->rolling_resistance = r > 0 ? r : 0;
  return IGNIS_OK;
}
IgnisResult host_set_morph_weights(void* user, IgnisEntity e, const float* w, uint32_t count) {
  HostState* hs = static_cast<HostState*>(user);
  World& world = cpp_world(hs->cworld);
  const Entity ent{e.index, e.generation};
  if (!w || count > kMaxMorphTargets || !world.alive(ent)) return IGNIS_ERR_INVALID_ARG;
  MorphWeights* mw = world.get<MorphWeights>(ent);
  if (!mw) return IGNIS_ERR_INVALID_ARG;
  for (uint32_t i = 0; i < count; ++i) mw->w[i] = w[i];
  mw->count = count;
  return IGNIS_OK;
}
void host_phys_collide_gltf(void* user, uint32_t enable) { static_cast<HostState*>(user)->collide_gltf = enable != 0; }
void host_quit(void* user) { static_cast<HostState*>(user)->quit = true; }
void host_log(void*, const char* msg) { std::printf("[script] %s\n", msg ? msg : ""); }

IgnisInput read_input(const Window& w, const IgnisInput& prev, float dx, float dy) {
  static const Key keys[IGNIS_KEY_COUNT] = {Key::W, Key::A, Key::S, Key::D, Key::Q, Key::E, Key::Space, Key::Shift, Key::Ctrl,
                                            Key::Up, Key::Down, Key::Left, Key::Right, Key::R, Key::F, Key::Num1, Key::Num2, Key::Num3, Key::Num4};
  IgnisInput in{};
  for (int i = 0; i < IGNIS_KEY_COUNT; ++i) {
    in.key_down[i] = w.key_down(keys[i]) ? 1 : 0;
    in.key_pressed[i] = (in.key_down[i] && !prev.key_down[i]) ? 1 : 0;
  }
  in.mouse_dx = dx;
  in.mouse_dy = dy;
  return in;
}

SceneRenderOptions to_options(const IgnisRenderSettings& r) {
  SceneRenderOptions o;
  o.shadows = r.shadows != 0;
  o.shadow_softness = r.shadow_softness;
  o.ssao = r.ssao != 0;
  o.ssao_radius = r.ssao_radius;
  o.ssao_strength = r.ssao_strength;
  o.bloom = r.bloom != 0;
  o.bloom_threshold = r.bloom_threshold;
  o.bloom_intensity = r.bloom_intensity;
  o.taa = r.taa != 0;
  o.taa_blend = r.taa_blend;
  for (int i = 0; i < 3; ++i) {
    o.env.sky_top[i] = r.sky_top[i];
    o.env.sky_horizon[i] = r.sky_horizon[i];
    o.env.ground[i] = r.ground[i];
  }
  o.env.intensity = r.env_intensity;
  o.env.implicit_sun = r.implicit_sun != 0;
  o.env.draw_background = r.draw_background != 0;
  return o;
}

template <class App>
int run(const Options& opt) {
  std::string err;
  const bool headless = !opt.headless_png.empty();
  std::unique_ptr<Window> window;
  if (!headless) {
    window = Window::create("Ignis - ignis_run", 1280, 720, &err, App::kWindowApi);
    if (!window) { std::fprintf(stderr, "window: %s\n", err.c_str()); return 1; }
  }

  SceneAssets assets;
  assets.materials.push_back(MaterialData{});  // index 0: plain white, the material of the built-in primitives
  IgnisWorld* cworld = ignis_world_create();
  struct WorldGuard { IgnisWorld* w; ~WorldGuard() { ignis_world_destroy(w); } } guard{cworld};
  World& world = cpp_world(cworld);
  HostState hs;
  hs.assets = &assets;
  hs.cworld = cworld;
  IgnisHost host{};
  host.size = sizeof(IgnisHost);
  host.user = &hs;
#ifdef IGNIS_WITH_ASSETS
  host.animation_count = host_anim_count;
  host.animation_name = host_anim_name;
  host.animation_duration = host_anim_duration;
  host.animation_play = host_anim_play;
  host.animation_stop = host_anim_stop;
  host.model_count = host_model_count;
  host.graph_load = host_graph_load;
  host.graph_set_float = host_graph_set_float;
  host.graph_trigger = host_graph_trigger;
  host.graph_crossfade = host_graph_crossfade;
  host.graph_state = host_graph_state;
  hs.autoplay = opt.play;
#endif
  host.mesh_primitive = host_primitive;
  host.create_material = host_material;
  host.load_gltf = host_gltf;
  host.physics_add_body = host_phys_add;
  host.physics_set_gravity = host_phys_gravity;
  host.physics_impulse = host_phys_impulse;
  host.physics_set_velocity = host_phys_set_velocity;
  host.physics_velocity = host_phys_velocity;
  host.physics_raycast = host_phys_raycast;
  host.physics_add_joint = host_phys_add_joint;
  host.physics_wake = host_phys_wake;
  host.physics_is_sleeping = host_phys_is_sleeping;
  host.physics_add_mesh = host_phys_add_mesh;
  host.physics_add_mesh_body = host_phys_add_mesh_body;
  host.physics_collide_gltf = host_phys_collide_gltf;
  host.physics_add_hull = host_phys_add_hull;
  host.physics_add_hull_body = host_phys_add_hull_body;
  host.physics_set_ccd = host_phys_set_ccd;
  host.physics_set_filter = host_phys_set_filter;
  host.physics_set_trigger = host_phys_set_trigger;
  host.physics_trigger_events = host_phys_trigger_events;
  host.physics_raycast_mask = host_phys_raycast_mask;
  host.physics_add_decomposition = host_phys_add_decomposition;
  host.physics_add_compound_body = host_phys_add_compound_body;
  host.mesh_create = host_mesh_create;
  host.physics_set_rolling_resistance = host_phys_set_rolling;
  host.set_morph_weights = host_set_morph_weights;
  host.quit = host_quit;
  host.log = host_log;
  ScriptRuntime rt(cworld, host);
  rt.set_hot_reload(opt.hot_reload);

  if (!opt.scene.empty()) {
    try {
      RenderSettings rs;
      std::memcpy(static_cast<void*>(&rs), &rt.context().render, sizeof rs);
      load_scene_file(world, cpp_schema(cworld), opt.scene, &rs);
      std::memcpy(&rt.context().render, &rs, sizeof rs);  // a scene's "render" block overrides the defaults; scripts may still change them
    } catch (const std::exception& e) {
      std::fprintf(stderr, "cannot load %s: %s\n", opt.scene.c_str(), e.what());
      return 1;
    }
  }
  hs.collide_gltf = opt.collide;
  if (!opt.gltf.empty() && host_gltf(&hs, opt.gltf.c_str()) != IGNIS_OK) return 1;
  hs.collide_gltf = false;
#ifdef IGNIS_WITH_ASSETS
  if (!opt.graph.empty()) {
    if (host_graph_load(&hs, 0, opt.graph.c_str()) != IGNIS_OK) return 1;
    for (const auto& [name, v] : opt.params) host_graph_set_float(&hs, 0, name.c_str(), v);
  }
#endif

  FlyCamera fly;
  const bool use_fly = opt.fly || opt.script.empty();
  {
    const auto* t = world.get<Transform>(Entity{rt.context().camera.index, rt.context().camera.generation});
    std::memcpy(fly.position, t->position, sizeof fly.position);
    const float target[3] = {0, 0.5f, 0};
    fly.look_at(target);
  }
  if (!opt.script.empty() && !rt.load(opt.script, &err)) { std::fprintf(stderr, "script: %s\n", err.c_str()); return 1; }

  std::shared_ptr<EnvironmentMap> envmap;
  if (!opt.hdr.empty()) {
#ifdef IGNIS_WITH_ASSETS
    try { envmap = load_environment_file(opt.hdr); }
    catch (const std::exception& e) { std::fprintf(stderr, "cannot load %s: %s\n", opt.hdr.c_str(), e.what()); return 1; }
#else
    std::fprintf(stderr, "built without IGNIS_ASSETS: --hdr is unavailable\n");
    return 1;
#endif
  }

  App app;
  if (!app.init(window.get(), opt.validation, assets, &err)) { std::fprintf(stderr, "init: %s\n", err.c_str()); return 1; }
  size_t synced_meshes = assets.meshes.size(), synced_materials = assets.materials.size();

  auto last = std::chrono::steady_clock::now();
  IgnisInput prev{};
  int frame = 0;
  const int total = headless ? std::max(opt.frames, 1) : opt.frames;
  SceneRenderStats stats;
  const Entity cam{rt.context().camera.index, rt.context().camera.generation};
  while ((headless || window->pump()) && (total < 0 || frame < total) && !hs.quit) {
    const auto now = std::chrono::steady_clock::now();
    float dt = headless ? 1.f / 60.f : std::chrono::duration<float>(now - last).count();
    last = now;
    IgnisInput in{};
    if (window) {
      float dx = 0, dy = 0;
      window->consume_mouse_delta(dx, dy);
      in = read_input(*window, prev, dx, dy);
      prev = in;
      if (use_fly) {
        FlyCameraInput fi;
        fi.forward = float(in.key_down[IGNIS_KEY_W]) - float(in.key_down[IGNIS_KEY_S]);
        fi.right = float(in.key_down[IGNIS_KEY_D]) - float(in.key_down[IGNIS_KEY_A]);
        fi.up = float(in.key_down[IGNIS_KEY_E] || in.key_down[IGNIS_KEY_SPACE]) - float(in.key_down[IGNIS_KEY_Q] || in.key_down[IGNIS_KEY_CTRL]);
        fi.fast = in.key_down[IGNIS_KEY_SHIFT] != 0;
        fi.look_dx = dx;
        fi.look_dy = dy;
        fly.apply(dt, fi);
        *world.get<Transform>(cam) = fly.transform();
      }
    }
    rt.update(dt, in);
#ifdef IGNIS_WITH_ASSETS
    hs.anims.update(world, dt);
    for (HostState::Model& m : hs.models) if (m.graph) m.graph->update(world, dt);
#endif
    hs.physics.update(world, dt);
    if (rt.context().render.draw_background == 0 && envmap) rt.context().render.draw_background = 0;
    ignis_propagate_transforms(cworld);
    const uint32_t morphed = update_morphs(world, assets, std::getenv("IGNIS_CPU_MORPH") ? 0u : app.gpu_morph_targets());
    if (morphed || assets.meshes.size() != synced_meshes || assets.materials.size() != synced_materials) {
      app.sync();
      synced_meshes = assets.meshes.size();
      synced_materials = assets.materials.size();
    }
    if (!app.acquire()) continue;
    if (headless && frame == total - 1) app.request_readback();
    SceneRenderOptions ro = to_options(rt.context().render);
    ro.clear_color[0] = 0.045f; ro.clear_color[1] = 0.05f; ro.clear_color[2] = 0.06f;
    if (envmap) ro.env.map = envmap.get();
    stats = app.render(world, cam, ro);
    ++frame;
  }
  rt.shutdown();
  if (headless) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!app.read_back(px, w, h) || !write_png_rgba(opt.headless_png, px.data(), w, h)) { std::fprintf(stderr, "could not write %s\n", opt.headless_png.c_str()); return 1; }
    std::printf("wrote %s (%ux%u): %d frames, %u draws, %u lights, %zu entities, script reloads %u, validation messages: %u\n", opt.headless_png.c_str(), w, h, frame,
                stats.draws, stats.lights, world.entity_count(), rt.reload_count(), app.validation_messages());
    return app.validation_messages() == 0 ? 0 : 2;
  }
  std::printf("%d frames, validation messages: %u\n", frame, app.validation_messages());
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--api") && i + 1 < argc) opt.api = argv[++i];
    else if (!std::strcmp(argv[i], "--script") && i + 1 < argc) opt.script = argv[++i];
    else if (!std::strcmp(argv[i], "--scene") && i + 1 < argc) opt.scene = argv[++i];
    else if (!std::strcmp(argv[i], "--gltf") && i + 1 < argc) opt.gltf = argv[++i];
    else if (!std::strcmp(argv[i], "--hdr") && i + 1 < argc) opt.hdr = argv[++i];
    else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) opt.frames = std::atoi(argv[++i]);
    else if (!std::strcmp(argv[i], "--headless") && i + 1 < argc) opt.headless_png = argv[++i];
    else if (!std::strcmp(argv[i], "--validation")) opt.validation = true;
    else if (!std::strcmp(argv[i], "--fly")) opt.fly = true;
    else if (!std::strcmp(argv[i], "--play")) opt.play = true;
    else if (!std::strcmp(argv[i], "--collide")) opt.collide = true;
    else if (!std::strcmp(argv[i], "--graph") && i + 1 < argc) opt.graph = argv[++i];
    else if (!std::strcmp(argv[i], "--param") && i + 1 < argc) {
      const std::string kv = argv[++i];
      const size_t eq = kv.find('=');
      if (eq == std::string::npos || eq == 0) { std::fprintf(stderr, "--param needs name=value\n"); return 1; }
      opt.params.emplace_back(kv.substr(0, eq), std::strtof(kv.c_str() + eq + 1, nullptr));
    }
    else if (!std::strcmp(argv[i], "--no-hot-reload")) opt.hot_reload = false;
    else { std::fprintf(stderr, "unknown argument: %s\n(see the header of samples/run/main.cpp)\n", argv[i]); return 1; }
  }
#if defined(IGNIS_WITH_VULKAN_BACKEND)
  if (opt.api.empty() || opt.api == "vulkan") return run<VulkanApp>(opt);
#endif
#if defined(IGNIS_WITH_D3D12_BACKEND)
  if (opt.api.empty() || opt.api == "d3d12") return run<D3D12App>(opt);
#endif
  std::fprintf(stderr, "backend '%s' is not available in this build\n", opt.api.c_str());
  return 1;
}
