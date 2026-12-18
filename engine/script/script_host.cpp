#include "script/script_host.h"

#include <filesystem>
#include "physics/character.h"
#include "ai/ai_scene.h"
#include "net/determinism.h"
#include "net/p2p.h"
#include "net/session.h"
#include "script/script_runtime.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/sprite.h"
#endif

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "nav/nav_scene.h"
#include "brush/brush_scene.h"
#include "physics/hull.h"
#include "scene/prefab_spawn.h"
#include "scene/transform.h"
#ifdef IGNIS_WITH_ASSETS
#include "asset/image.h"
#include "asset/instantiate.h"
#include "asset/scene_assets_gltf.h"
#include "asset/import_settings.h"
#endif

namespace ignis {
namespace {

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
    ImportSettings used;
    gltf::Asset asset = load_model(path, &used);
    std::vector<std::string> warnings;
    GltfAppend base = append_gltf(*h->assets, asset, &warnings);
    for (const auto& w : warnings) std::fprintf(stderr, "assets: %s\n", w.c_str());
    InstantiateOptions io;
    io.mesh_base = base.mesh_base;
    io.mesh_collider = mesh_collider_kind(used);
    io.collider_hulls = used.collision_hulls;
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
// ---- audio ----
void host_log(void*, const char* msg);
audio::AudioHost* host_audio(void* user) { return static_cast<HostState*>(user)->audio.get(); }
uint32_t host_audio_play(void* user, const char* sound, const float* pos, float volume, float pitch) {
  audio::AudioHost* a = host_audio(user);
  if (!a || !sound) return 0;
  audio::PlayOverrides ov;
  ov.volume = volume > 0.f ? volume : 1.f;
  ov.pitch = pitch > 0.f ? pitch : 1.f;
  ov.spatial = pos ? 1 : 0;
  audio::PlayParams p;
  std::string err;
  if (!a->bank.prepare(sound, &p, ov, &err)) { host_log(nullptr, ("audio: " + err).c_str()); return 0; }
  if (pos) std::memcpy(p.pos, pos, sizeof p.pos);
  const uint32_t id = a->engine.play(p, &err);
  if (!id) host_log(nullptr, ("audio: " + err).c_str());
  return id;
}
IgnisResult host_audio_stop(void* user, uint32_t voice, float fade) {
  audio::AudioHost* a = host_audio(user);
  if (!a) return IGNIS_ERR_INVALID_ARG;
  a->engine.stop(voice, fade >= 0.f ? fade : 0.02f);
  return IGNIS_OK;
}
uint32_t host_audio_is_playing(void* user, uint32_t voice) {
  audio::AudioHost* a = host_audio(user);
  return a && a->engine.is_playing(voice) ? 1u : 0u;
}
IgnisResult host_audio_set_voice(void* user, uint32_t voice, const float* pos, const float* vel, float volume, float pitch) {
  audio::AudioHost* a = host_audio(user);
  if (!a) return IGNIS_ERR_INVALID_ARG;
  audio::VoiceUpdate u;
  if (pos) { u.mask |= audio::VoiceUpdate::Pos; std::memcpy(u.pos, pos, sizeof u.pos); }
  if (vel) { u.mask |= audio::VoiceUpdate::Vel; std::memcpy(u.vel, vel, sizeof u.vel); }
  if (volume >= 0.f) { u.mask |= audio::VoiceUpdate::Volume; u.volume = volume; }
  if (pitch >= 0.f) { u.mask |= audio::VoiceUpdate::Pitch; u.pitch = pitch; }
  a->engine.update_voice(voice, u);
  return IGNIS_OK;
}
IgnisResult host_audio_set_bus(void* user, const char* bus, float volume_db, uint32_t mute) {
  audio::AudioHost* a = host_audio(user);
  if (!a || !bus) return IGNIS_ERR_INVALID_ARG;
  const bool ok = a->engine.set_bus_volume_db(bus, volume_db) & a->engine.set_bus_mute(bus, mute != 0);
  return ok ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
// ---- terrain ----
uint32_t host_terrain_height(void* user, float x, float z, float* out_y, float* out_normal) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.terrain || !hs.cworld || !out_y) return 0;
  return hs.terrain->height_at(cpp_world(hs.cworld), x, z, out_y, out_normal) ? 1u : 0u;
}
uint32_t host_terrain_raycast(void* user, const float origin[3], const float dir[3], float max_distance, IgnisRayHit* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.terrain || !hs.cworld || !origin || !dir || !out) return 0;
  terrain::TerrainHit hit;
  if (!hs.terrain->raycast(cpp_world(hs.cworld), origin, dir, max_distance, &hit)) return 0;
  out->entity = {hit.terrain.index, hit.terrain.generation};
  out->distance = hit.t;
  for (int i = 0; i < 3; ++i) { out->point[i] = hit.point[i]; out->normal[i] = hit.normal[i]; }
  return 1;
}
// ---- sky and weather ----
uint32_t host_sky_info(void* user, IgnisSkyInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.sky || !out || !hs.sky->active()) return 0;
  const sky::SkyState& s = hs.sky->state();
  *out = IgnisSkyInfo{};
  out->year = s.now.year;
  out->month = s.now.month;
  out->day = s.now.day;
  out->hours = float(s.now.hours);
  for (int i = 0; i < 3; ++i) {
    out->sun_dir[i] = s.sun_dir[i];
    out->moon_dir[i] = s.moon_dir[i];
    out->light[i] = s.moon_drives_light ? s.moon_ground[i] : s.sun_ground[i];
  }
  out->sun_elevation = s.celestial.sun_elevation;
  out->moon_elevation = s.celestial.moon_elevation;
  out->moon_phase = s.celestial.moon_illuminated;
  out->night = s.moon_drives_light ? 1u : 0u;
  out->star_visibility = s.star_visibility;
  out->cloud_coverage = s.clouds.mode == sky::CloudMode::Off ? 0.f : s.clouds.coverage;
  out->cloud_transmittance = s.cloud_transmittance;
  out->weather_progress = s.weather_active ? s.weather_progress : 1.f;
  out->wind = s.weather_active ? s.weather_values.wind : 0.f;
  std::memcpy(out->weather, s.weather, sizeof out->weather);
  out->weather[sizeof out->weather - 1] = 0;
  return 1;
}
IgnisResult host_sky_set_time(void* user, float hours) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.sky || !hs.cworld) return IGNIS_ERR_INVALID_ARG;
  return hs.sky->set_clock(cpp_world(hs.cworld), hours) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
IgnisResult host_sky_set_time_speed(void* user, float speed) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.sky || !hs.cworld || !std::isfinite(speed)) return IGNIS_ERR_INVALID_ARG;
  bool found = false;
  cpp_world(hs.cworld).each<sky::Sky>([&](Entity, sky::Sky& s) {
    if (!found) { s.time_speed = speed; found = true; }
  });
  return found ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
// ---- Lumina GI (docs/GLOBAL_ILLUMINATION.md#scripts) ----
uint32_t host_gi_info(void* user, IgnisGiInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!out || !hs.gi || !hs.gi->frame()) return 0;
  const GiSystem::Stats& s = hs.gi->stats();
  *out = {};
  out->probes = s.probes;
  out->active_probes = s.active_probes;
  out->levels = s.levels;
  out->quality = uint32_t(hs.gi->quality());
  out->reflections = s.reflections ? 1u : 0u;
  out->triangles = uint32_t(s.triangles);
  out->probe_updates = s.probe_updates;
  out->last_ms = s.last_ms;
  return 1;
}
uint32_t host_gi_sample(void* user, const float p[3], const float n[3], float out[4]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!out) return 0;
  out[0] = out[1] = out[2] = out[3] = 0.f;
  if (!p || !n || !hs.gi) return 0;
  float cov = 0.f;
  const gi::V3 e = hs.gi->sample({p[0], p[1], p[2]}, {n[0], n[1], n[2]}, &cov);
  out[0] = e.x;
  out[1] = e.y;
  out[2] = e.z;
  out[3] = cov;
  return cov > 0.f ? 1u : 0u;
}
IgnisResult host_gi_set_quality(void* user, uint32_t quality) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.gi || quality > 3) return IGNIS_ERR_INVALID_ARG;
  hs.gi->set_quality(GiQuality(quality));
  return IGNIS_OK;
}
IgnisResult host_gi_reset(void* user) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.gi) return IGNIS_ERR_INVALID_ARG;
  hs.gi->reset();
  return IGNIS_OK;
}
IgnisResult host_weather_set(void* user, const char* preset, float seconds) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.sky || !hs.cworld || !preset) return IGNIS_ERR_INVALID_ARG;
  return hs.sky->set_weather(cpp_world(hs.cworld), preset, seconds) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
// ---- brushes and BSP visibility (docs/BRUSHES.md, "Scripts") ----
const brush::BspTree* bsp_tree_of(HostState& hs) {
  if (!hs.cworld) return nullptr;
  World& w = cpp_world(hs.cworld);
  const uint64_t sig = brush::brushes_signature(w);
  if (!hs.bsp.built || sig != hs.bsp.signature) {
    auto tree = std::make_shared<brush::BspTree>();
    hs.bsp.tree = brush::build_world_bsp(w, tree.get()) ? tree : nullptr;
    hs.bsp.signature = sig;
    hs.bsp.built = true;
  }
  return hs.bsp.tree.get();
}

namespace {
bool finite3(const float* v) { return v && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

Mat4 world_matrix_of(World& w, Entity e) {
  if (const WorldMatrix* m = w.get<WorldMatrix>(e)) return m->m;
  if (const Transform* t = w.get<Transform>(e)) return compose(*t);
  return Mat4{};
}
}  // namespace

uint32_t host_brush_spawn(void* user, uint32_t shape, const float mn[3], const float mx[3], uint32_t op, IgnisEntity* out, uint32_t max_out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || shape >= uint32_t(brush::BrushShape::Count) || op > 1 || !finite3(mn) || !finite3(mx)) return 0;
  float lo[3], hi[3], c[3], neg[3];
  for (int a = 0; a < 3; ++a) {
    lo[a] = std::min(mn[a], mx[a]);
    hi[a] = std::max(mn[a], mx[a]);
    if (hi[a] - lo[a] < 1e-3f || hi[a] - lo[a] > 1e5f) return 0;
    c[a] = 0.5f * (lo[a] + hi[a]);
    neg[a] = -c[a];
  }
  std::vector<brush::Brush> shape_brushes = brush::make_shape(brush::BrushShape(shape), lo, hi);
  if (shape_brushes.empty()) return 0;
  World& w = cpp_world(hs.cworld);
  uint32_t order = 0;   // after every brush already there, so a subtraction carves them and an addition fills what they carved
  bool any = false;
  w.each<brush::Brush>([&](Entity, brush::Brush& b) { order = std::max(order, b.order); any = true; });
  if (any) ++order;
  for (brush::Brush& b : shape_brushes) {
    brush::translate_brush(b, neg);   // the entity sits at the centre of the box
    b.op = op;
    b.order = order++;
  }
  const std::vector<Entity> made = brush::spawn_brushes(w, shape_brushes, c, op ? "brush (subtract)" : "brush");
  for (uint32_t i = 0; out && i < max_out && i < made.size(); ++i) out[i] = IgnisEntity{made[i].index, made[i].generation};
  return uint32_t(made.size());
}

uint32_t host_brush_info(void* user, IgnisEntity ie, IgnisBrushInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !out) return 0;
  World& w = cpp_world(hs.cworld);
  const Entity e{ie.index, ie.generation};
  const brush::Brush* b = w.alive(e) ? w.get<brush::Brush>(e) : nullptr;
  if (!b) return 0;
  *out = IgnisBrushInfo{};
  out->faces = b->face_count;
  out->op = b->op;
  out->order = b->order;
  out->collide = b->collide;
  float lmn[3], lmx[3];
  if (brush::brush_bounds(*b, lmn, lmx)) {
    const Mat4 m = world_matrix_of(w, e);
    for (int a = 0; a < 3; ++a) { out->min[a] = 1e30f; out->max[a] = -1e30f; }
    for (int k = 0; k < 8; ++k) {
      const float p[3] = {(k & 1) ? lmx[0] : lmn[0], (k & 2) ? lmx[1] : lmn[1], (k & 4) ? lmx[2] : lmn[2]};
      for (int a = 0; a < 3; ++a) {
        const float v = m.at(a, 0) * p[0] + m.at(a, 1) * p[1] + m.at(a, 2) * p[2] + m.at(a, 3);
        out->min[a] = std::min(out->min[a], v);
        out->max[a] = std::max(out->max[a], v);
      }
    }
  }
  return 1;
}

IgnisResult host_brush_set_material(void* user, IgnisEntity ie, uint32_t face, uint32_t material) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld) return IGNIS_ERR_INVALID_ARG;
  World& w = cpp_world(hs.cworld);
  const Entity e{ie.index, ie.generation};
  brush::Brush* b = w.alive(e) ? w.get<brush::Brush>(e) : nullptr;
  if (!b || (face != 0xFFFFFFFFu && face >= b->face_count)) return IGNIS_ERR_INVALID_ARG;
  if (material != IGNIS_NO_ASSET && (!hs.assets || material >= hs.assets->materials.size())) return IGNIS_ERR_INVALID_ARG;
  for (uint32_t f = 0; f < b->face_count && f < brush::kMaxBrushFaces; ++f)
    if (face == 0xFFFFFFFFu || f == face) b->materials[f] = material;
  return IGNIS_OK;
}

uint32_t host_bsp_info(void* user, IgnisBspInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  const brush::BspTree* t = bsp_tree_of(hs);
  if (!t || !out) return 0;
  const brush::BspStats& st = t->stats();
  *out = IgnisBspInfo{};
  out->leaves = st.leaves;
  out->empty_leaves = st.empty_leaves;
  out->solid_leaves = st.solid_leaves;
  out->portals = st.portals;
  out->areas = st.areas;
  out->leaked_areas = st.leaked_areas;
  t->bounds(out->min, out->max);
  out->average_visible = float(st.average_visible);
  out->build_ms = float(st.tree_ms + st.vis_ms);
  return 1;
}

uint32_t host_bsp_locate(void* user, const float p[3], IgnisBspPoint* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!out) return 0;
  *out = IgnisBspPoint{-1, 0, 0xFFFFFFFFu, 0, 0};
  const brush::BspTree* t = bsp_tree_of(hs);
  if (!t || !finite3(p)) return 0;
  const int32_t leaf = t->leaf_at(p);
  if (leaf < 0) return 0;
  const brush::BspLeaf& l = t->leaves()[size_t(leaf)];
  out->leaf = leaf;
  out->solid = l.solid ? 1u : 0u;
  if (!l.solid) {
    out->area = l.area;
    out->visible_leaves = t->visible_count(uint32_t(leaf));
    out->leaked = l.area < t->areas().size() && t->areas()[l.area].leaked ? 1u : 0u;
  }
  return 1;
}

uint32_t host_bsp_can_see(void* user, const float from[3], const float to[3]) {
  auto& hs = *static_cast<HostState*>(user);
  const brush::BspTree* t = bsp_tree_of(hs);
  if (!t || !finite3(from) || !finite3(to)) return 1;
  const int32_t a = t->leaf_at(from), b = t->leaf_at(to);
  if (a < 0 || b < 0) return 1;   // outside the tree's box: nothing is known
  return t->leaf_sees(uint32_t(a), uint32_t(b)) ? 1u : 0u;
}

uint32_t host_bsp_box_visible(void* user, const float from[3], const float mn[3], const float mx[3]) {
  auto& hs = *static_cast<HostState*>(user);
  const brush::BspTree* t = bsp_tree_of(hs);
  if (!t || !finite3(from) || !finite3(mn) || !finite3(mx)) return 1;
  const int32_t a = t->leaf_at(from);
  if (a < 0) return 1;
  if (t->leaves()[size_t(a)].solid) return 0;
  float lo[3], hi[3];
  for (int k = 0; k < 3; ++k) { lo[k] = std::min(mn[k], mx[k]); hi[k] = std::max(mn[k], mx[k]); }
  return t->box_visible(uint32_t(a), lo, hi) ? 1u : 0u;
}

// ---- character controllers ----
// ---- material graphs ----------------------------------------------------------------------------------------------------------------
void graph_resolve(HostState& hs) {
#ifdef IGNIS_WITH_ASSETS
  hs.graph_textures.set_loader(load_image_rgba);
#endif
  std::vector<std::string> problems;
  hs.graph_textures.resolve(*hs.assets, &problems);
  for (const std::string& p : problems) std::fprintf(stderr, "material graph: %s\n", p.c_str());
}

uint32_t host_graph_load(void* user, const char* path) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.assets || !path || !*path) return kNoAsset;
  std::error_code ec;
  const std::string key = std::filesystem::weakly_canonical(std::filesystem::path(path), ec).generic_string();
  if (auto it = hs.graph_files.find(key); it != hs.graph_files.end()) return it->second;
  matgraph::Graph g;
  std::string err;
  if (!matgraph::load(path, &g, &err)) { std::fprintf(stderr, "material graph %s: %s\n", path, err.c_str()); return kNoAsset; }
  MaterialGraphAsset a;
  a.name = path;
  a.compiled = matgraph::compile(g);
  for (const matgraph::Diagnostic& d : a.compiled.errors) std::fprintf(stderr, "material graph %s: node %u: %s\n", path, d.node, d.message.c_str());
  hs.assets->material_graphs.push_back(std::move(a));
  const uint32_t idx = uint32_t(hs.assets->material_graphs.size() - 1);
  hs.graph_files[key] = idx;
  graph_resolve(hs);
  return idx;
}

IgnisResult host_material_set_graph(void* user, uint32_t material, uint32_t graph) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.assets || material >= hs.assets->materials.size() || (graph != kNoAsset && graph >= hs.assets->material_graphs.size())) return IGNIS_ERR_INVALID_ARG;
  MaterialData& m = hs.assets->materials[material];
  m.graph = graph == kNoAsset ? -1 : int(graph);
  m.graph_params.clear();
  m.graph_textures.clear();
  return IGNIS_OK;
}

IgnisResult host_material_set_param(void* user, uint32_t material, const char* name, const float value[4]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.assets || !name || !value) return IGNIS_ERR_INVALID_ARG;
  return set_graph_param(*hs.assets, material, name, value) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}

uint32_t host_material_get_param(void* user, uint32_t material, const char* name, float out[4]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.assets || !name || !out) return 0;
  return get_graph_param(*hs.assets, material, name, out) ? 1u : 0u;
}

IgnisResult host_material_set_texture(void* user, uint32_t material, const char* name, const char* path) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.assets || !name) return IGNIS_ERR_INVALID_ARG;
  if (!set_graph_texture(*hs.assets, material, name, path ? path : "")) return IGNIS_ERR_INVALID_ARG;
  graph_resolve(hs);
  return IGNIS_OK;
}

IgnisResult host_character_add(void* user, IgnisEntity ie, float radius, float height, uint32_t player) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld) return IGNIS_ERR_INVALID_ARG;
  World& w = cpp_world(hs.cworld);
  const Entity e{ie.index, ie.generation};
  if (!w.alive(e) || !w.get<Transform>(e) || !std::isfinite(radius) || !std::isfinite(height)) return IGNIS_ERR_INVALID_ARG;
  CharacterController c;
  if (const CharacterController* old = w.get<CharacterController>(e)) c = *old;
  if (radius > 0) c.radius = radius;
  if (height > 0) c.height = std::max(height, 2.f * c.radius);
  c.player = player ? 1u : 0u;
  if (w.get<CharacterController>(e)) *w.get<CharacterController>(e) = c;
  else w.add<CharacterController>(e, c);
  if (!w.get<Collider>(e)) w.add<Collider>(e, character_collider(c));
  return IGNIS_OK;
}

IgnisResult host_character_move(void* user, IgnisEntity ie, const float move[3], uint32_t run, uint32_t jump) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld) return IGNIS_ERR_INVALID_ARG;
  World& w = cpp_world(hs.cworld);
  const Entity e{ie.index, ie.generation};
  CharacterController* c = w.alive(e) ? w.get<CharacterController>(e) : nullptr;
  if (!c || (move && !finite3(move))) return IGNIS_ERR_INVALID_ARG;
  for (int k = 0; k < 3; ++k) c->move[k] = move ? move[k] : 0.f;
  c->run = run ? 1u : 0u;
  if (jump) c->jump = 1;
  return IGNIS_OK;
}

uint32_t host_character_info(void* user, IgnisEntity ie, IgnisCharacterInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !out) return 0;
  World& w = cpp_world(hs.cworld);
  const Entity e{ie.index, ie.generation};
  const CharacterController* c = w.alive(e) ? w.get<CharacterController>(e) : nullptr;
  const Transform* t = c ? w.get<Transform>(e) : nullptr;
  if (!c || !t) return 0;
  *out = IgnisCharacterInfo{};
  for (int k = 0; k < 3; ++k) { out->position[k] = t->position[k]; out->velocity[k] = c->velocity[k]; out->ground_normal[k] = c->ground_normal[k]; }
  out->grounded = c->grounded;
  out->yaw = c->yaw;
  out->pitch = c->pitch;
  return 1;
}

// ---- the clouds' settings: the first sky's Clouds component and Sky.light_shafts ----
namespace {
template <typename F>
bool with_sky_clouds(HostState& hs, F&& f) {
  if (!hs.sky || !hs.cworld) return false;
  World& w = cpp_world(hs.cworld);
  bool found = false, done = false;
  w.each<sky::Sky>([&](Entity e, sky::Sky& s) {
    if (found) return;
    found = true;
    if (sky::Clouds* c = w.get<sky::Clouds>(e)) done = f(s, *c);
  });
  return done;
}
}  // namespace
uint32_t host_clouds_get(void* user, IgnisCloudSettings* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!out) return 0;
  return with_sky_clouds(hs, [&](const sky::Sky& s, const sky::Clouds& c) {
           *out = IgnisCloudSettings{c.mode, c.quality, c.resolution, c.temporal, c.coverage, c.density, c.type, s.light_shafts};
           return true;
         })
             ? 1u
             : 0u;
}
IgnisResult host_clouds_set(void* user, const IgnisCloudSettings* in) {
  auto& hs = *static_cast<HostState*>(user);
  if (!in || !std::isfinite(in->coverage) || !std::isfinite(in->density) || !std::isfinite(in->type) || !std::isfinite(in->light_shafts))
    return IGNIS_ERR_INVALID_ARG;
  return with_sky_clouds(hs, [&](sky::Sky& s, sky::Clouds& c) {
           c.mode = in->mode;
           c.quality = in->quality;
           c.resolution = in->resolution;
           c.temporal = in->temporal;
           c.coverage = in->coverage;
           c.density = in->density;
           c.type = in->type;
           s.light_shafts = in->light_shafts;
           return true;
         })
             ? IGNIS_OK
             : IGNIS_ERR_INVALID_ARG;
}
// ---- input actions and named keys ----
uint32_t host_input_action(void* user, const char* name, uint32_t* flags) {
  auto& hs = *static_cast<HostState*>(user);
  uint32_t f = 0;
  const bool found = name && hs.input && hs.input->action(name, &f);
  if (flags) *flags = f;
  return found ? 1u : 0u;
}
uint32_t host_input_key(void* user, const char* key, uint32_t* flags) {
  auto& hs = *static_cast<HostState*>(user);
  const InputKey k = key ? parse_input_key(key) : InputKey::None;
  if (flags) *flags = (k != InputKey::None && hs.input) ? hs.input->key(k) : 0u;
  return k != InputKey::None ? 1u : 0u;
}
// ---- entity lookup and picking ----
IgnisResult host_find_entity(void* user, const char* name, IgnisEntity* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !name || !out) return IGNIS_ERR_INVALID_ARG;
  bool found = false;
  cpp_world(hs.cworld).each<Name>([&](Entity e, Name& n) {
    if (!found && std::strncmp(n.text, name, sizeof n.text) == 0 && std::strlen(name) < sizeof n.text) { *out = {e.index, e.generation}; found = true; }
  });
  return found ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
uint32_t host_find_entities(void* user, const char* prefix, IgnisEntity* out, uint32_t max) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !out || max == 0) return 0;
  const size_t pl = prefix ? std::strlen(prefix) : 0;
  uint32_t n = 0;
  cpp_world(hs.cworld).each<Name>([&](Entity e, Name& nm) {
    if (n < max && std::strncmp(nm.text, prefix ? prefix : "", pl) == 0) out[n++] = {e.index, e.generation};
  });
  return n;
}
uint32_t host_entity_name(void* user, IgnisEntity e, char* out, uint32_t capacity) {
  auto& hs = *static_cast<HostState*>(user);
  if (capacity) out[0] = 0;
  if (!hs.cworld || !out || capacity == 0) return 0;
  World& w = cpp_world(hs.cworld);
  const Entity ent{e.index, e.generation};
  if (!w.alive(ent)) return 0;
  const Name* n = w.get<Name>(ent);
  if (!n) return 0;
  const size_t len = strnlen(n->text, sizeof n->text);
  const size_t copy = std::min<size_t>(len, capacity - 1);
  std::memcpy(out, n->text, copy);
  out[copy] = 0;
  return uint32_t(len);
}
IgnisResult host_screen_ray(void* user, IgnisEntity camera, float x, float y, uint32_t vw, uint32_t vh, float origin[3], float dir[3]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !origin || !dir || vw == 0 || vh == 0) return IGNIS_ERR_INVALID_ARG;
  World& w = cpp_world(hs.cworld);
  const Entity ce{camera.index, camera.generation};
  if (!w.alive(ce)) return IGNIS_ERR_INVALID_ARG;
  const Camera* cam = w.get<Camera>(ce);
  if (!cam) return IGNIS_ERR_INVALID_ARG;
  Mat4 m;
  if (const WorldMatrix* wm = w.get<WorldMatrix>(ce)) m = wm->m;
  else if (const Transform* t = w.get<Transform>(ce)) m = compose(*t);
  else return IGNIS_ERR_INVALID_ARG;
  const float nx = 2.f * x / float(vw) - 1.f, ny = 1.f - 2.f * y / float(vh), aspect = float(vw) / float(vh);
  float o[3] = {0, 0, 0}, d[3] = {0, 0, -1};   // camera space: looks down -Z, +Y up
  if (cam->projection == uint32_t(Projection::Orthographic)) {
    o[0] = nx * cam->ortho_height * 0.5f * aspect;
    o[1] = ny * cam->ortho_height * 0.5f;
  } else {
    const float th = std::tan(cam->fov_y * 0.5f);
    d[0] = nx * th * aspect;
    d[1] = ny * th;
  }
  for (int r = 0; r < 3; ++r) {
    origin[r] = m.m[r] * o[0] + m.m[4 + r] * o[1] + m.m[8 + r] * o[2] + m.m[12 + r];
    dir[r] = m.m[r] * d[0] + m.m[4 + r] * d[1] + m.m[8 + r] * d[2];
  }
  const float l = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
  if (!(l > 1e-12f)) return IGNIS_ERR_INVALID_ARG;
  for (int r = 0; r < 3; ++r) dir[r] /= l;
  return IGNIS_OK;
}
IgnisResult host_phys_angular_velocity(void* user, IgnisEntity e, float out[3]) {
  RigidBody* rb = host_body(user, e);
  if (!rb || !out) return IGNIS_ERR_INVALID_ARG;
  for (int i = 0; i < 3; ++i) out[i] = rb->angular_velocity[i];
  return IGNIS_OK;
}
IgnisResult host_phys_set_angular_velocity(void* user, IgnisEntity e, const float w[3]) {
  RigidBody* rb = host_body(user, e);
  if (!rb || !w) return IGNIS_ERR_INVALID_ARG;
  for (int i = 0; i < 3; ++i) rb->angular_velocity[i] = w[i];
  return IGNIS_OK;
}
// ---- prefabs ----
uint32_t host_spawn_prefab(void* user, const char* path, const IgnisTransform* root, IgnisEntity* out, uint32_t max) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !hs.assets || !path) return 0;
  const SceneSchema& schema = cpp_schema(hs.cworld);
  CoreComponents core{};
  core.transform = schema.find("Transform"); core.parent = schema.find("Parent"); core.world_matrix = schema.find("WorldMatrix"); core.camera = schema.find("Camera");
  core.mesh_renderer = schema.find("MeshRenderer"); core.name = schema.find("Name"); core.light = schema.find("Light");
  PrefabSpawnOptions o;
  if (root) {
    for (int i = 0; i < 3; ++i) { o.root.position[i] = root->position[i]; o.root.scale[i] = root->scale[i]; }
    for (int i = 0; i < 4; ++i) o.root.rotation[i] = root->rotation[i];
  }
  o.material_count = uint32_t(hs.assets->materials.size());
  o.meshes = [&](uint32_t builtin, const std::string&) { return builtin < 3 ? host_primitive(user, builtin) : kNoAsset; };
  std::vector<Entity> made;
  std::string err;
  if (!spawn_prefab_file(cpp_world(hs.cworld), schema, core, path, o, &made, &err)) {
    host_log(nullptr, ("spawn_prefab: " + err).c_str());
    return 0;
  }
  uint32_t n = 0;
  for (Entity e : made) { if (out && n < max) out[n] = {e.index, e.generation}; if (n < max || !out) ++n; }
  return n;
}
// ---- inverse kinematics ----
Entity ik_entity(IgnisEntity e) { Entity r; r.index = e.index; r.generation = e.generation; return r; }
uint32_t host_ik_add_two_bone(void* user, const IgnisIkTwoBone* c) {
  auto& hs = *static_cast<HostState*>(user);
  if (!c) return 0;
  TwoBoneIk ik;
  ik.root = ik_entity(c->root); ik.mid = ik_entity(c->mid); ik.end = ik_entity(c->end);
  for (int i = 0; i < 3; ++i) { ik.target[i] = c->target[i]; ik.pole[i] = c->pole[i]; }
  ik.use_pole = c->use_pole != 0;
  ik.weight = c->weight;
  World& w = cpp_world(hs.cworld);
  if (!w.alive(ik.root) || !w.alive(ik.mid) || !w.alive(ik.end)) return 0;
  return hs.ik.add(ik);
}
uint32_t host_ik_add_look_at(void* user, IgnisEntity joint, const float target[3], const float* axis, float weight, float max_angle) {
  auto& hs = *static_cast<HostState*>(user);
  if (!target || !cpp_world(hs.cworld).alive(ik_entity(joint))) return 0;
  LookAtIk ik;
  ik.joint = ik_entity(joint);
  for (int i = 0; i < 3; ++i) ik.target[i] = target[i];
  if (axis) for (int i = 0; i < 3; ++i) ik.axis[i] = axis[i];
  ik.weight = weight; ik.max_angle = max_angle;
  return hs.ik.add(ik);
}
IgnisResult host_ik_set_target(void* user, uint32_t handle, const float target[3], const float* pole, float weight) {
  auto& hs = *static_cast<HostState*>(user);
  if (!target) return IGNIS_ERR_INVALID_ARG;
  return hs.ik.set_target(handle, target, pole, weight) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
IgnisResult host_ik_remove(void* user, uint32_t handle) {
  return static_cast<HostState*>(user)->ik.remove(handle) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}

// ---- navigation ----
nav::Filter nav_filter_of(HostState& hs, const IgnisNavFilter* f) {
  nav::Filter out = hs.nav->default_filter();
  if (!f) return out;
  out.include = f->include; out.exclude = f->exclude;
  for (int i = 0; i < 8; ++i) out.cost[i] = std::max(0.01f, f->cost[i]);
  return out;
}
bool nav_ok(HostState& hs) { return hs.nav && hs.nav->ready(); }
uint32_t host_nav_find_path(void* user, const float start[3], const float end[3], const IgnisNavFilter* filter, IgnisNavPoint* out, uint32_t max, uint32_t* complete) {
  auto& hs = *static_cast<HostState*>(user);
  if (complete) *complete = 0;
  if (!nav_ok(hs) || !start || !end || !out || max == 0) return 0;
  nav::Path path;
  if (!hs.nav->mesh.find_path(start, end, nav_filter_of(hs, filter), &path)) return 0;
  if (complete) *complete = path.complete ? 1u : 0u;
  uint32_t n = 0;
  for (const nav::PathPoint& p : path.points) {
    if (n >= max) break;
    std::memcpy(out[n].p, p.p, sizeof(out[n].p));
    out[n].flag = p.flag; out[n].area = p.area;
    ++n;
  }
  return n;
}
uint32_t host_nav_nearest_point(void* user, const float p[3], const float* extent, float out[3]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!nav_ok(hs) || !p || !out) return 0;
  const float def[3] = {2.f, 4.f, 2.f};
  nav::PolyRef r;
  return hs.nav->mesh.nearest_poly(p, extent ? extent : def, hs.nav->default_filter(), &r, out) ? 1u : 0u;
}
uint32_t host_nav_raycast(void* user, const float start[3], const float end[3], const IgnisNavFilter* filter, float* t, float hit[3], float normal[3]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!nav_ok(hs) || !start || !end) return 0;
  const nav::RayResult r = hs.nav->mesh.raycast(start, end, nav_filter_of(hs, filter));
  if (t) *t = r.t;
  if (hit) std::memcpy(hit, r.point, sizeof(r.point));
  if (normal) std::memcpy(normal, r.normal, sizeof(r.normal));
  return r.hit ? 1u : 0u;
}
uint32_t host_nav_random_point(void* user, const float center[3], float radius, uint32_t seed, float out[3]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!nav_ok(hs) || !center || !out) return 0;
  static thread_local uint32_t state = 0x9E3779B9u;
  state ^= seed * 2654435761u + 0x7F4A7C15u;
  if (state == 0) state = 1;
  nav::PolyRef r;
  return hs.nav->mesh.random_point(center, radius, &state, hs.nav->default_filter(), &r, out) ? 1u : 0u;
}
IgnisResult host_nav_move_to(void* user, IgnisEntity agent, const float dest[3]) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.nav || !dest) return IGNIS_ERR_INVALID_ARG;
  nav::NavAgent* a = cpp_world(hs.cworld).get<nav::NavAgent>(Entity{agent.index, agent.generation});
  if (!a) return IGNIS_ERR_INVALID_ARG;
  std::memcpy(a->destination, dest, sizeof(a->destination));
  a->move = 1;
  return IGNIS_OK;
}
IgnisResult host_nav_stop(void* user, IgnisEntity agent) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.nav) return IGNIS_ERR_INVALID_ARG;
  nav::NavAgent* a = cpp_world(hs.cworld).get<nav::NavAgent>(Entity{agent.index, agent.generation});
  if (!a) return IGNIS_ERR_INVALID_ARG;
  a->move = 0;
  return IGNIS_OK;
}
uint32_t host_nav_agent_info(void* user, IgnisEntity agent, IgnisNavAgentInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.nav || !out) return 0;
  World& w = cpp_world(hs.cworld);
  const Entity e{agent.index, agent.generation};
  const nav::NavAgent* a = w.get<nav::NavAgent>(e);
  const Transform* t = w.get<Transform>(e);
  if (!a || !t) return 0;
  out->state = a->state; out->partial = a->partial; out->remaining = a->remaining;
  std::memcpy(out->velocity, a->velocity, sizeof(out->velocity));
  std::memcpy(out->position, t->position, sizeof(out->position));
  return 1;
}
uint32_t host_nav_add_obstacle(void* user, const float centre[3], const float half[3], const float* rotation, uint32_t cylinder) {
  auto& hs = *static_cast<HostState*>(user);
  if (!nav_ok(hs) || !centre || !half) return 0;
  nav::Volume v;
  v.shape = cylinder ? nav::VolumeShape::Cylinder : nav::VolumeShape::Box;
  std::memcpy(v.centre, centre, sizeof(v.centre));
  std::memcpy(v.half, half, sizeof(v.half));
  if (rotation) std::memcpy(v.rot, rotation, sizeof(v.rot));
  v.area = nav::kAreaNone;
  return hs.nav->mesh.add_obstacle(v);
}
IgnisResult host_nav_remove_obstacle(void* user, uint32_t handle) {
  auto& hs = *static_cast<HostState*>(user);
  return hs.nav && hs.nav->mesh.remove_obstacle(handle) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
// ---- game AI ----
ai::Value ai_value_of(const IgnisAiValue& v) {
  switch (v.type) {
    case 1: return ai::Value::boolean(v.number != 0);
    case 2: return ai::Value::number(v.number);
    case 3: return ai::Value::vec3(v.vec[0], v.vec[1], v.vec[2]);
    case 4: return ai::Value::ent(ai::AISystem::key_of(Entity{v.entity.index, v.entity.generation}));
    case 5: { char t[sizeof(v.text)]; std::memcpy(t, v.text, sizeof(t)); t[sizeof(t) - 1] = 0; return ai::Value::text(t); }
    default: return ai::Value();
  }
}
uint32_t host_ai_bb_get(void* user, IgnisEntity agent, const char* key, IgnisAiValue* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.ai || !key || !out) return 0;
  const ai::Blackboard* bb = hs.ai->blackboard(Entity{agent.index, agent.generation});
  const ai::Value* v = bb ? bb->get(key) : nullptr;
  if (!v) return 0;
  std::memset(out, 0, sizeof(*out));
  switch (v->type) {
    case ai::Value::Type::Bool: out->type = 1; out->number = v->n; break;
    case ai::Value::Type::Number: out->type = 2; out->number = v->n; break;
    case ai::Value::Type::Vec3: out->type = 3; std::memcpy(out->vec, v->v, sizeof(out->vec)); break;
    case ai::Value::Type::Entity: { const Entity e = ai::AISystem::entity_of(v->entity); out->type = 4; out->entity = {e.index, e.generation}; break; }
    case ai::Value::Type::Text: out->type = 5; std::strncpy(out->text, v->s.c_str(), sizeof(out->text) - 1); break;
    default: return 0;
  }
  return 1;
}
IgnisResult host_ai_bb_set(void* user, IgnisEntity agent, const char* key, const IgnisAiValue* value) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.ai || !key || !value || !key[0]) return IGNIS_ERR_INVALID_ARG;
  ai::Blackboard* bb = hs.ai->blackboard(Entity{agent.index, agent.generation});
  if (!bb) return IGNIS_ERR_INVALID_ARG;
  bb->set(key, ai_value_of(*value));
  return IGNIS_OK;
}
IgnisResult host_ai_bb_erase(void* user, IgnisEntity agent, const char* key) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.ai || !key) return IGNIS_ERR_INVALID_ARG;
  ai::Blackboard* bb = hs.ai->blackboard(Entity{agent.index, agent.generation});
  return bb && bb->erase(key) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
IgnisResult host_ai_emit_sound(void* user, const float pos[3], float loudness, IgnisEntity source) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.ai || !pos || !(loudness > 0)) return IGNIS_ERR_INVALID_ARG;
  hs.ai->emit_sound(pos, loudness, source.index == ~0u ? Entity{} : Entity{source.index, source.generation});
  return IGNIS_OK;
}
uint32_t host_ai_agent_info(void* user, IgnisEntity agent, IgnisAiAgentInfo* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.ai || !out) return 0;
  World& w = cpp_world(hs.cworld);
  const Entity e{agent.index, agent.generation};
  const ai::AIAgent* a = w.get<ai::AIAgent>(e);
  if (!a) return 0;
  std::memset(out, 0, sizeof(*out));
  out->status = a->status;
  out->target = {~0u, 0};
  out->since_seen = -1.f;
  if (const ai::AIPerception* p = w.get<ai::AIPerception>(e)) {
    out->visible = p->visible; out->heard = p->heard; out->has_target = p->target.valid() ? 1u : 0u;
    if (p->target.valid()) out->target = {p->target.index, p->target.generation};
    std::memcpy(out->last_seen, p->last_seen, sizeof(out->last_seen));
    std::memcpy(out->last_heard, p->last_heard, sizeof(out->last_heard));
    out->distance = p->distance; out->since_seen = p->since_seen;
  }
  return 1;
}
IgnisResult host_ai_set_tree(void* user, IgnisEntity agent, const char* file, const char* tree) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.ai || !tree) return IGNIS_ERR_INVALID_ARG;
  ai::AIAgent* a = cpp_world(hs.cworld).get<ai::AIAgent>(Entity{agent.index, agent.generation});
  if (!a) return IGNIS_ERR_INVALID_ARG;
  if (file) { std::strncpy(a->file, file, sizeof(a->file) - 1); a->file[sizeof(a->file) - 1] = 0; }
  std::strncpy(a->tree, tree, sizeof(a->tree) - 1);
  a->tree[sizeof(a->tree) - 1] = 0;
  return IGNIS_OK;
}
// ---- multiplayer ----
uint32_t host_net_mode(void* user) {
  auto& hs = *static_cast<HostState*>(user);
  return !hs.net ? 0u : hs.net->is_server() ? 1u : 2u;
}
uint32_t host_net_stats(void* user, IgnisNetStats* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !out) return 0;
  const net::SessionStats s = hs.net->stats();
  std::memset(out, 0, sizeof(*out));
  out->mode = hs.net->is_server() ? 1u : 2u;
  out->connected = s.connected ? 1u : 0u;
  out->client_id = hs.net->client_id();
  out->clients = s.clients;
  out->entities = s.entities;
  out->rtt = float(s.rtt); out->loss = float(s.loss);
  out->bytes_in = float(s.bytes_in_per_second); out->bytes_out = float(s.bytes_out_per_second);
  return 1;
}
uint32_t host_net_client_id(void* user) { auto& hs = *static_cast<HostState*>(user); return hs.net ? hs.net->client_id() : 0u; }
IgnisResult host_net_replicate(void* user, IgnisEntity e, uint32_t owner) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !hs.net->is_server()) return IGNIS_ERR_INVALID_ARG;
  World& w = cpp_world(hs.cworld);
  const Entity ent{e.index, e.generation};
  if (!w.alive(ent)) return IGNIS_ERR_INVALID_ARG;
  if (net::NetIdentity* id = w.get<net::NetIdentity>(ent)) { id->owner = owner; return IGNIS_OK; }
  net::NetIdentity id;
  id.owner = owner;
  w.add(ent, id);
  return IGNIS_OK;
}
uint32_t host_net_id_of(void* user, IgnisEntity e) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net) return 0;
  const Entity ent{e.index, e.generation};
  return hs.net->is_server() ? hs.net->server()->net_id_of(ent) : hs.net->client()->net_id_of(ent);
}
IgnisEntity host_net_entity(void* user, uint32_t net_id) {
  auto& hs = *static_cast<HostState*>(user);
  IgnisEntity none{~0u, 0};
  if (!hs.net) return none;
  const Entity e = hs.net->is_server() ? hs.net->server()->entity_of(net_id) : hs.net->client()->entity_of(net_id);
  return e.valid() ? IgnisEntity{e.index, e.generation} : none;
}
uint32_t host_net_owner(void* user, IgnisEntity e) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net) return 0;
  const net::NetIdentity* id = cpp_world(hs.cworld).get<net::NetIdentity>(Entity{e.index, e.generation});
  return id ? id->owner : 0u;
}
IgnisResult host_net_rpc_on(void* user, const char* name) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !hs.net_rt || !name || !name[0]) return IGNIS_ERR_INVALID_ARG;
  ScriptRuntime* rt = hs.net_rt;
  const std::string n = name;
  hs.net->on_rpc(n, [rt, n](uint32_t from, const uint8_t* d, size_t size) { rt->net_rpc(n.c_str(), from, d, uint32_t(size)); });
  return IGNIS_OK;
}
IgnisResult host_net_rpc(void* user, const char* name, const uint8_t* data, uint32_t size, uint32_t target, uint32_t reliable) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !name || !name[0] || (size && !data) || size > 60000) return IGNIS_ERR_INVALID_ARG;
  static const uint8_t none = 0;
  return hs.net->call(name, data ? data : &none, size, target, reliable ? net::Channel::Reliable : net::Channel::Unreliable) ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}
uint32_t host_net_clients(void* user, uint32_t* out, uint32_t max) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !hs.net->is_server()) return 0;
  uint32_t n = 0;
  for (uint32_t c : hs.net->host().connections()) { if (n < max && out) out[n] = c; ++n; }
  return n;
}
IgnisResult host_net_enable_prediction(void* user) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !hs.net_rt) return IGNIS_ERR_INVALID_ARG;
  ScriptRuntime* rt = hs.net_rt;
  hs.net->enable_prediction([rt](World&, Entity e, const uint8_t* in, size_t n, float dt) { rt->net_step({e.index, e.generation}, in, uint32_t(n), dt); });
  return IGNIS_OK;
}
uint32_t host_net_input(void* user, const uint8_t* data, uint32_t size, float dt) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !hs.net->prediction_client() || (size && !data) || size > 255) return 0;
  static const uint8_t none = 0;
  return hs.net->prediction_client()->submit(data ? data : &none, size, dt);
}
IgnisResult host_net_kick(void* user, uint32_t client) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.net || !hs.net->is_server() || !hs.net->host().connected(client)) return IGNIS_ERR_INVALID_ARG;
  hs.net->kick(client);
  return IGNIS_OK;
}
// ---- overlap queries ----
uint32_t write_overlaps(const std::vector<Entity>& found, IgnisEntity* out, uint32_t max) {
  uint32_t n = 0;
  for (Entity e : found) { if (n >= max) break; if (out) out[n] = {e.index, e.generation}; ++n; }
  return n;
}
uint32_t host_phys_overlap_sphere(void* user, const float c[3], float radius, uint32_t mask, IgnisEntity* out, uint32_t max) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !c || !out || max == 0 || !(radius >= 0.f)) return 0;
  Collider probe;
  probe.shape = uint32_t(ColliderShape::Sphere);
  probe.size[0] = radius;
  Transform t;
  for (int i = 0; i < 3; ++i) t.position[i] = c[i];
  return write_overlaps(hs.physics.overlap(cpp_world(hs.cworld), probe, t, mask), out, max);
}
uint32_t host_phys_overlap_box(void* user, const float c[3], const float half[3], const float* rot, uint32_t mask, IgnisEntity* out, uint32_t max) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.cworld || !c || !half || !out || max == 0) return 0;
  Collider probe;
  probe.shape = uint32_t(ColliderShape::Box);
  for (int i = 0; i < 3; ++i) probe.size[i] = std::fabs(half[i]);
  Transform t;
  for (int i = 0; i < 3; ++i) t.position[i] = c[i];
  if (rot) for (int i = 0; i < 4; ++i) t.rotation[i] = rot[i];
  return write_overlaps(hs.physics.overlap(cpp_world(hs.cworld), probe, t, mask), out, max);
}
// ---- particle effects ----
vfx::VfxSystem* host_vfx(void* user) { auto& hs = *static_cast<HostState*>(user); return hs.vfx ? &hs.vfx->system : nullptr; }
Mat4 matrix_arg(const float* m) {
  Mat4 r{};
  if (m) std::memcpy(r.m, m, sizeof r.m);
  return r;
}
uint32_t host_vfx_spawn(void* user, const char* effect, const float* world, uint32_t seed) {
  vfx::VfxSystem* v = host_vfx(user);
  if (!v || !effect) return 0;
  const uint32_t h = v->spawn(effect, matrix_arg(world), seed);
  if (!h) host_log(nullptr, ("vfx: " + v->last_error()).c_str());
  return h;
}
IgnisResult host_vfx_move(void* user, uint32_t h, const float* world) {
  vfx::VfxSystem* v = host_vfx(user);
  if (!v || !world || !v->alive(h)) return IGNIS_ERR_INVALID_ARG;
  v->move(h, matrix_arg(world));
  return IGNIS_OK;
}
IgnisResult host_vfx_burst(void* user, uint32_t h, const char* emitter, uint32_t count) {
  vfx::VfxSystem* v = host_vfx(user);
  if (!v || !v->alive(h)) return IGNIS_ERR_INVALID_ARG;
  v->burst(h, emitter ? emitter : "", count);
  return IGNIS_OK;
}
IgnisResult host_vfx_stop(void* user, uint32_t h) {
  vfx::VfxSystem* v = host_vfx(user);
  if (!v || !v->alive(h)) return IGNIS_ERR_INVALID_ARG;
  v->stop(h);
  return IGNIS_OK;
}
uint32_t host_vfx_is_alive(void* user, uint32_t h) {
  vfx::VfxSystem* v = host_vfx(user);
  return v && v->alive(h) ? 1u : 0u;
}
// ---- runtime UI ----
UiHost* host_ui(void* user) { return static_cast<HostState*>(user)->ui.get(); }
struct UiNode { ui::Context* ctx = nullptr; ui::NodeId id = ui::kNoNode; };
UiNode ui_node(void* user, IgnisEntity canvas, const char* name) {
  UiHost* u = host_ui(user);
  if (!u || !name) return {};
  Entity e{canvas.index, canvas.generation};
  if (!e.valid()) e = u->system.first_canvas();
  ui::Context* ctx = u->system.context(e);
  const ui::UiDocument* doc = u->system.document(e);
  if (!ctx || !doc) return {};
  const ui::NodeId id = doc->find(name);
  return id == ui::kNoNode ? UiNode{} : UiNode{ctx, id};
}
void copy_str(char* dst, size_t cap, const std::string& s) {
  const size_t n = std::min(s.size(), cap - 1);
  std::memcpy(dst, s.data(), n);
  dst[n] = 0;
}
uint32_t host_ui_events(void* user, IgnisUiEvent* out, uint32_t max) {
  UiHost* u = host_ui(user);
  if (!u || !out) return 0;
  uint32_t n = 0;
  for (const ui::UiSystemEvent& e : u->latest) {
    if (n >= max) break;
    IgnisUiEvent& o = out[n++];
    o = IgnisUiEvent{};
    o.canvas = {e.entity.index, e.entity.generation};
    o.type = uint32_t(e.event.type);
    o.value = e.event.value;
    o.index = e.event.index;
    copy_str(o.node, sizeof o.node, e.name);
    copy_str(o.text, sizeof o.text, e.event.text);
  }
  return n;
}
IgnisResult host_ui_set_text(void* user, IgnisEntity canvas, const char* node, const char* text) {
  UiNode n = ui_node(user, canvas, node);
  if (!n.ctx || !text) return IGNIS_ERR_INVALID_ARG;
  const ui::Widget* w = n.ctx->widget(n.id);
  if (!w) n.ctx->tree[n.id].text = text;
  else if (w->kind == ui::WidgetKind::TextField) n.ctx->set_text(n.id, text);
  else if (w->kind == ui::WidgetKind::Button || w->kind == ui::WidgetKind::Toggle || w->kind == ui::WidgetKind::ListItem) n.ctx->set_label(n.id, text);
  else return IGNIS_ERR_INVALID_ARG;
  return IGNIS_OK;
}
IgnisResult host_ui_get_text(void* user, IgnisEntity canvas, const char* node, char* out, uint32_t cap) {
  UiNode n = ui_node(user, canvas, node);
  if (!n.ctx || !out || cap == 0) return IGNIS_ERR_INVALID_ARG;
  const ui::Widget* w = n.ctx->widget(n.id);
  const ui::Tree& t = n.ctx->tree;
  std::string s;
  if (!w) s = t[n.id].text;
  else if (w->kind == ui::WidgetKind::TextField) s = w->text;
  else if (w->part[0] != ui::kNoNode && t.valid(w->part[0]) && (w->kind == ui::WidgetKind::Button || w->kind == ui::WidgetKind::ListItem)) s = t[w->part[0]].text;
  else if (w->kind == ui::WidgetKind::Toggle && t.valid(w->part[2])) s = t[w->part[2]].text;
  else return IGNIS_ERR_INVALID_ARG;
  copy_str(out, cap, s);
  return IGNIS_OK;
}
IgnisResult host_ui_set_value(void* user, IgnisEntity canvas, const char* node, float v) {
  UiNode n = ui_node(user, canvas, node);
  const ui::Widget* w = n.ctx ? n.ctx->widget(n.id) : nullptr;
  if (!w) return IGNIS_ERR_INVALID_ARG;
  switch (w->kind) {
    case ui::WidgetKind::Slider: n.ctx->set_value(n.id, v); return IGNIS_OK;
    case ui::WidgetKind::Toggle: n.ctx->set_checked(n.id, v != 0.f); return IGNIS_OK;
    case ui::WidgetKind::List: n.ctx->select(n.id, int(v)); return IGNIS_OK;
    default: return IGNIS_ERR_INVALID_ARG;
  }
}
IgnisResult host_ui_get_value(void* user, IgnisEntity canvas, const char* node, float* out) {
  UiNode n = ui_node(user, canvas, node);
  const ui::Widget* w = n.ctx ? n.ctx->widget(n.id) : nullptr;
  if (!w || !out) return IGNIS_ERR_INVALID_ARG;
  switch (w->kind) {
    case ui::WidgetKind::Slider: *out = w->value; return IGNIS_OK;
    case ui::WidgetKind::Toggle: *out = w->checked ? 1.f : 0.f; return IGNIS_OK;
    case ui::WidgetKind::List: *out = float(w->selected); return IGNIS_OK;
    default: return IGNIS_ERR_INVALID_ARG;
  }
}
IgnisResult host_ui_set_visible(void* user, IgnisEntity canvas, const char* node, uint32_t visible) {
  UiNode n = ui_node(user, canvas, node);
  if (!n.ctx) return IGNIS_ERR_INVALID_ARG;
  n.ctx->tree[n.id].visible = visible != 0;
  return IGNIS_OK;
}
IgnisResult host_ui_set_enabled(void* user, IgnisEntity canvas, const char* node, uint32_t enabled) {
  UiNode n = ui_node(user, canvas, node);
  if (!n.ctx || !n.ctx->widget(n.id)) return IGNIS_ERR_INVALID_ARG;
  n.ctx->set_enabled(n.id, enabled != 0);
  return IGNIS_OK;
}
uint32_t host_ui_pointer_over(void* user) {
  UiHost* u = host_ui(user);
  return u && u->system.pointer_over_ui() ? 1u : 0u;
}
void host_phys_collide_gltf(void* user, uint32_t enable) { static_cast<HostState*>(user)->collide_gltf = enable != 0; }
void host_quit(void* user) { static_cast<HostState*>(user)->quit = true; }
void host_log(void*, const char* msg) { std::printf("[script] %s\n", msg ? msg : ""); }

}  // namespace

IgnisResult host_load_gltf(HostState& hs, const char* path) { return host_gltf(&hs, path); }
#ifdef IGNIS_WITH_ASSETS
IgnisResult host_load_graph(HostState& hs, uint32_t model, const char* path) { return host_graph_load(&hs, model, path); }
IgnisResult host_set_graph_float(HostState& hs, uint32_t model, const char* name, float v) { return host_graph_set_float(&hs, model, name, v); }
#endif

// Particle sound hooks play through the audio engine once both are enabled (in either order).
static void bind_vfx_audio(HostState& hs) {
  if (!hs.vfx || !hs.audio) return;
  audio::AudioHost* a = hs.audio.get();
  hs.vfx->sounds.play = [a](const std::string& sound, const float pos[3], float volume_db) {
    audio::PlayOverrides ov;
    ov.volume = std::pow(10.f, volume_db / 20.f);
    ov.spatial = 1;
    audio::PlayParams p;
    std::string err;
    if (!a->bank.prepare(sound, &p, ov, &err)) { host_log(nullptr, ("vfx sound: " + err).c_str()); return; }
    std::memcpy(p.pos, pos, sizeof p.pos);
    a->engine.play(p, &err);
  };
}

audio::AudioHost& host_enable_audio(HostState& hs, const audio::EngineConfig& cfg) {
  World& w = cpp_world(hs.cworld);
  audio::register_audio_components(w, cpp_schema(hs.cworld));
  hs.audio = std::make_unique<audio::AudioHost>(w, &hs.physics, cfg);
  bind_vfx_audio(hs);
  return *hs.audio;
}

VfxHost& host_attach_vfx(HostState& hs, World& w) {
  hs.vfx = std::make_unique<VfxHost>(w, &hs.physics);
  bind_vfx_audio(hs);
  return *hs.vfx;
}

VfxHost& host_enable_vfx(HostState& hs) {
  World& w = cpp_world(hs.cworld);
  vfx::register_vfx_components(w, cpp_schema(hs.cworld));
  return host_attach_vfx(hs, w);
}

UiHost& host_enable_ui(HostState& hs, std::shared_ptr<ui::Font> regular, std::shared_ptr<ui::Font> bold) {
  World& w = cpp_world(hs.cworld);
  ui::register_ui_components(w, cpp_schema(hs.cworld));
  hs.ui = std::make_unique<UiHost>(w);
  hs.ui->system.theme = ui::Theme::dark(std::move(regular), std::move(bold));
  return *hs.ui;
}

void VfxHost::build(const Mat4& view, SceneAssets* assets, float dt) {
  vfx::ParticleBuildOptions bo;
  bo.trails = &trails;
  bo.dt = dt;
#ifdef IGNIS_WITH_ASSETS
  if (assets)
    bo.material = [&](const std::string& path) {
      auto it = sprites.find(path);
      if (it != sprites.end()) return it->second;
      std::string err;
      const uint32_t m = add_sprite_material(*assets, path, &err);
      if (m == kNoAsset) error = err;
      sprites[path] = m;
      return m;
    };
  if (assets)
    bo.mesh = [&](const std::string& path) {
      auto it = meshes.find(path);
      if (it != meshes.end()) return it->second;
      uint32_t first = kNoAsset;
      try {
        gltf::Asset asset = load_model(path);
        if (!asset.meshes.empty()) first = append_gltf(*assets, asset).mesh_base;
      } catch (const std::exception& e) {
        error = e.what();
      }
      meshes[path] = first;
      return first;
    };
#else
  (void)assets;
#endif
  vfx::build_particle_frame(system, view, bo, &frame);
}

void host_bridge_ai(HostState& hs, ai::AISystem& sys, ScriptRuntime& rt) {
  hs.ai = &sys;
  sys.set_fallback([&rt](ai::ActionCall& c) {
    const std::string args = c.args.dump(0);
    const Entity e = ai::AISystem::entity_of(c.agent);
    IgnisAiAction a{};
    a.name = c.name.c_str();
    a.args_json = args.c_str();
    a.agent = {e.index, e.generation};
    a.phase = c.phase == ai::Phase::Abort ? 1u : 0u;
    a.first = c.first ? 1u : 0u;
    a.dt = c.dt;
    a.time = c.time;
    const uint32_t r = rt.ai_action(a);
    return r == 1 ? ai::Status::Success : r == 2 ? ai::Status::Running : ai::Status::Failure;
  });
}
// ---- peer-to-peer lockstep ----
uint32_t host_p2p_stats(void* user, IgnisP2PStats* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.p2p || !out) return 0;
  net::P2PSession& s = *hs.p2p;
  std::memset(out, 0, sizeof(*out));
  using Ph = net::P2PSession::Phase;
  out->phase = s.phase() == Ph::Connecting ? 1u : s.phase() == Ph::Lobby ? 2u : s.phase() == Ph::Running ? 3u : s.phase() == Ph::Ended ? 4u : 5u;
  out->slot = s.slot();
  out->players = s.players();
  out->joined = s.joined();
  out->seed = s.seed();
  if (net::LockstepSession* ls = s.lockstep()) {
    const net::LockstepStats st = ls->stats();
    out->frame = st.frame;
    out->confirmed = st.confirmed;
    out->desynced = st.desynced ? 1u : 0u;
    out->desync_frame = st.desync_frame;
    out->desync_player = st.desync_player;
    out->stalled = st.stall_seconds > 0 ? 1u : 0u;
    out->stall_seconds = float(st.stall_seconds);
    out->rollbacks = st.rollbacks;
    out->resimulated = st.resimulated;
  }
  double sum = 0;
  uint32_t n = 0;
  for (uint32_t i = 0; i < s.players(); ++i) {
    double rtt = 0;
    if (i != s.slot() && s.alive(i) && s.rtt_of(i, &rtt)) { sum += rtt; ++n; }
  }
  out->rtt = n ? float(sum / n) : 0.f;
  return 1;
}
IgnisResult host_p2p_input(void* user, const uint8_t* data, uint32_t size) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.p2p || (size && !data) || size > 64) return IGNIS_ERR_INVALID_ARG;
  static const uint8_t none = 0;
  hs.p2p->set_local_input(data ? data : &none, size);
  return IGNIS_OK;
}
uint32_t host_p2p_peer(void* user, uint32_t slot, IgnisP2PPeer* out) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.p2p || !out || slot >= hs.p2p->players()) return 0;
  std::memset(out, 0, sizeof(*out));
  out->alive = hs.p2p->alive(slot) ? 1u : 0u;
  double rtt = 0, loss = 0;
  if (slot != hs.p2p->slot() && hs.p2p->rtt_of(slot, &rtt, &loss)) { out->connected = 1; out->rtt = float(rtt); out->loss = float(loss); }
  return 1;
}
uint64_t host_p2p_world_checksum(void* user, const char* const* components, uint32_t count) {
  auto& hs = *static_cast<HostState*>(user);
  if (!components) return 0;
  const SceneSchema& schema = cpp_schema(hs.cworld);
  std::vector<ComponentId> ids;
  for (uint32_t i = 0; i < count; ++i) {
    if (!components[i]) continue;
    const ComponentId id = schema.find(components[i]);
    if (id != kInvalidComponent) ids.push_back(id);
  }
  return net::world_checksum(cpp_world(hs.cworld), schema, ids);
}
IgnisResult host_p2p_leave(void* user) {
  auto& hs = *static_cast<HostState*>(user);
  if (!hs.p2p) return IGNIS_ERR_INVALID_ARG;
  hs.p2p->leave();
  return IGNIS_OK;
}
IgnisResult host_p2p_start(void* user) {
  auto& hs = *static_cast<HostState*>(user);
  return hs.p2p && hs.p2p->start() ? IGNIS_OK : IGNIS_ERR_INVALID_ARG;
}

void host_bridge_p2p(HostState& hs, net::P2PSession& session, ScriptRuntime& rt) {
  hs.p2p = &session;
  ScriptRuntime* r = &rt;
  net::P2PSession* s = &session;
  session.set_step([r](uint32_t frame, const std::vector<net::PlayerInput>& in) {
    std::vector<IgnisP2PInput> raw(in.size());
    for (size_t i = 0; i < in.size(); ++i) raw[i] = IgnisP2PInput{in[i].active ? 1u : 0u, uint32_t(in[i].data.size()), in[i].data.data()};
    r->p2p_step(frame, raw.data(), uint32_t(raw.size()));
  });
  session.set_checksum([r] { return r->p2p_checksum(); });
  session.set_state_io(
      [r]() {
        std::vector<uint8_t> buf(4096);
        uint32_t need = r->p2p_save(buf.data(), uint32_t(buf.size()));
        if (need > buf.size()) { buf.resize(need); need = r->p2p_save(buf.data(), uint32_t(buf.size())); }
        buf.resize(std::min<size_t>(need, buf.size()));
        return buf;
      },
      [r](const std::vector<uint8_t>& b) { r->p2p_load(b.data(), uint32_t(b.size())); });
  session.on_desync([r](uint32_t frame, uint32_t player, uint64_t, uint64_t) { r->p2p_event(3, player, frame); });
  session.on_start([r](uint32_t slot, uint32_t players, uint64_t) { r->p2p_event(1, slot, players); });
  session.on_peer_left([r](uint32_t slot, uint32_t frame) { r->p2p_event(2, slot, frame); });
  session.on_peer_joined([r](uint32_t slot, uint32_t frame) { r->p2p_event(5, slot, frame); });
  session.on_end([r, s](const std::string&) { r->p2p_event(4, 0, s->phase() == net::P2PSession::Phase::Failed ? 1u : 0u); });
}

void host_bridge_net(HostState& hs, net::NetSession& session, ScriptRuntime& rt) {
  hs.net = &session;
  hs.net_rt = &rt;
  if (net::ReplicationServer* s = session.server()) {
    s->on_connect = [&rt](uint32_t c) { rt.net_event(1, c, IgnisEntity{~0u, 0}); };
    s->on_disconnect = [&rt](uint32_t c) { rt.net_event(2, c, IgnisEntity{~0u, 0}); };
  } else if (net::ReplicationClient* c = session.client()) {
    c->on_welcome = [&rt, c] { rt.net_event(3, c->client_id(), IgnisEntity{~0u, 0}); };
    c->on_disconnect = [&rt](net::DisconnectReason) { rt.net_event(4, 0, IgnisEntity{~0u, 0}); };
    c->on_spawn = [&rt](Entity e) { rt.net_event(5, 0, IgnisEntity{e.index, e.generation}); };
    c->on_despawn = [&rt](Entity e) { rt.net_event(6, 0, IgnisEntity{e.index, e.generation}); };
  }
}
std::shared_ptr<const brush::BspTree> host_bsp_tree(HostState& hs) {
  bsp_tree_of(hs);
  return hs.bsp.tree;
}

void fill_host(IgnisHost& host, HostState& hs) {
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
  host.audio_play = host_audio_play;
  host.vfx_spawn = host_vfx_spawn;
  host.vfx_move = host_vfx_move;
  host.vfx_burst = host_vfx_burst;
  host.vfx_stop = host_vfx_stop;
  host.vfx_is_alive = host_vfx_is_alive;
  host.ui_events = host_ui_events;
  host.ui_set_text = host_ui_set_text;
  host.ui_get_text = host_ui_get_text;
  host.ui_set_value = host_ui_set_value;
  host.ui_get_value = host_ui_get_value;
  host.ui_set_visible = host_ui_set_visible;
  host.ui_set_enabled = host_ui_set_enabled;
  host.ui_pointer_over = host_ui_pointer_over;
  host.terrain_height = host_terrain_height;
  host.terrain_raycast = host_terrain_raycast;
  host.find_entity = host_find_entity;
  host.find_entities = host_find_entities;
  host.entity_name = host_entity_name;
  host.screen_ray = host_screen_ray;
  host.physics_angular_velocity = host_phys_angular_velocity;
  host.physics_set_angular_velocity = host_phys_set_angular_velocity;
  host.physics_overlap_sphere = host_phys_overlap_sphere;
  host.physics_overlap_box = host_phys_overlap_box;
  host.spawn_prefab = host_spawn_prefab;
  host.ik_add_two_bone = host_ik_add_two_bone;
  host.ik_add_look_at = host_ik_add_look_at;
  host.ik_set_target = host_ik_set_target;
  host.ik_remove = host_ik_remove;
  host.nav_find_path = host_nav_find_path;
  host.nav_nearest_point = host_nav_nearest_point;
  host.nav_raycast = host_nav_raycast;
  host.nav_random_point = host_nav_random_point;
  host.nav_move_to = host_nav_move_to;
  host.nav_stop = host_nav_stop;
  host.nav_agent_info = host_nav_agent_info;
  host.nav_add_obstacle = host_nav_add_obstacle;
  host.nav_remove_obstacle = host_nav_remove_obstacle;
  host.ai_bb_get = host_ai_bb_get;
  host.ai_bb_set = host_ai_bb_set;
  host.ai_bb_erase = host_ai_bb_erase;
  host.ai_emit_sound = host_ai_emit_sound;
  host.ai_agent_info = host_ai_agent_info;
  host.ai_set_tree = host_ai_set_tree;
  host.net_mode = host_net_mode;
  host.net_stats = host_net_stats;
  host.net_client_id = host_net_client_id;
  host.net_replicate = host_net_replicate;
  host.net_id_of = host_net_id_of;
  host.net_entity = host_net_entity;
  host.net_owner = host_net_owner;
  host.net_rpc_on = host_net_rpc_on;
  host.net_rpc = host_net_rpc;
  host.net_clients = host_net_clients;
  host.net_enable_prediction = host_net_enable_prediction;
  host.net_input = host_net_input;
  host.net_kick = host_net_kick;
  host.p2p_stats = host_p2p_stats;
  host.p2p_input = host_p2p_input;
  host.p2p_peer = host_p2p_peer;
  host.p2p_world_checksum = host_p2p_world_checksum;
  host.p2p_leave = host_p2p_leave;
  host.p2p_start = host_p2p_start;
  host.sky_info = host_sky_info;
  host.sky_set_time = host_sky_set_time;
  host.sky_set_time_speed = host_sky_set_time_speed;
  host.weather_set = host_weather_set;
  host.input_action = host_input_action;
  host.input_key = host_input_key;
  host.clouds_get = host_clouds_get;
  host.clouds_set = host_clouds_set;
  host.brush_spawn = host_brush_spawn;
  host.brush_info = host_brush_info;
  host.brush_set_material = host_brush_set_material;
  host.bsp_info = host_bsp_info;
  host.bsp_locate = host_bsp_locate;
  host.bsp_can_see = host_bsp_can_see;
  host.bsp_box_visible = host_bsp_box_visible;
  host.character_add = host_character_add;
  host.character_move = host_character_move;
  host.character_info = host_character_info;
  host.material_graph_load = host_graph_load;
  host.material_set_graph = host_material_set_graph;
  host.material_set_param = host_material_set_param;
  host.material_get_param = host_material_get_param;
  host.material_set_texture = host_material_set_texture;
  host.gi_info = host_gi_info;
  host.gi_sample = host_gi_sample;
  host.gi_set_quality = host_gi_set_quality;
  host.gi_reset = host_gi_reset;
  host.audio_stop = host_audio_stop;
  host.audio_is_playing = host_audio_is_playing;
  host.audio_set_voice = host_audio_set_voice;
  host.audio_set_bus = host_audio_set_bus;
  host.quit = host_quit;
  host.log = host_log;
}

}  // namespace ignis
