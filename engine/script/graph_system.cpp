#include "script/graph_system.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <system_error>

#include "abi/abi_internal.h"
#include "scene/transform.h"
#include "script_graph/graph_component.h"

namespace ignis {

using sg::Ctx;
using sg::NodeDef;
using sg::PinDef;
using sg::Type;
using sg::Value;

struct GraphSystem::Host {
  IgnisScriptContext* ctx = nullptr;
  GraphSystem* sys = nullptr;
  // SpawnShape / AddShape materials, one per colour (and host), so spawning many shapes makes no new materials
  void* materials_user = nullptr;
  std::map<std::array<int, 4>, uint32_t> materials;
};

uint64_t GraphSystem::pack(IgnisEntity e) {
  if (e.index == IGNIS_NO_ENTITY) return 0;
  return ((uint64_t(e.generation) << 32) | e.index) + 1;
}
IgnisEntity GraphSystem::unpack(uint64_t v) {
  if (v == 0) return {IGNIS_NO_ENTITY, 0};
  --v;
  return {uint32_t(v & 0xFFFFFFFFu), uint32_t(v >> 32)};
}

// ---- engine nodes -----------------------------------------------------------------------------------------------------------------------
namespace {
#define HOST_HAS(h, fn) ((h) && offsetof(IgnisHost, fn) < (h)->size && (h)->fn)

GraphSystem::Host& H(Ctx& c) { return *static_cast<GraphSystem::Host*>(c.host()); }
IgnisScriptContext& X(Ctx& c) { return *H(c).ctx; }
const IgnisHost* HO(Ctx& c) { return X(c).host; }

// An Entity input; "none" means the graph's own entity.
IgnisEntity target(Ctx& c, int pin) {
  const uint64_t v = c.in(pin).e;
  return GraphSystem::unpack(v ? v : c.inst.self());
}
IgnisTransform* transform(Ctx& c, IgnisEntity e) {
  IgnisScriptContext& x = X(c);
  if (!x.api || e.index == IGNIS_NO_ENTITY || !x.api->entity_alive(x.world, e)) return nullptr;
  return static_cast<IgnisTransform*>(x.api->component_get(x.world, e, x.core.transform));
}
Value vec(const float* p) { return Value::vec3(p[0], p[1], p[2]); }
void put(float* p, const Value& v) { for (int k = 0; k < 3; ++k) p[k] = std::isfinite(v.v[size_t(k)]) ? v.v[size_t(k)] : 0.f; }

constexpr float kDeg = 3.14159265358979f / 180.f;
// q * v * q^-1 (q normalized)
void rotate(const float q[4], const float v[3], float out[3]) {
  const float x = q[0], y = q[1], z = q[2], w = q[3];
  const float tx = 2 * (y * v[2] - z * v[1]), ty = 2 * (z * v[0] - x * v[2]), tz = 2 * (x * v[1] - y * v[0]);
  out[0] = v[0] + w * tx + (y * tz - z * ty);
  out[1] = v[1] + w * ty + (z * tx - x * tz);
  out[2] = v[2] + w * tz + (x * ty - y * tx);
}
void qmul(const float a[4], const float b[4], float out[4]) {
  const float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                      a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
  const float l = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
  for (int k = 0; k < 4; ++k) out[k] = l > 0 ? r[k] / l : (k == 3 ? 1.f : 0.f);
}
void normalized(const float q[4], float out[4]) {
  const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
  for (int k = 0; k < 4; ++k) out[k] = l > 0 ? q[k] / l : (k == 3 ? 1.f : 0.f);
}
Value euler_deg(const float q[4]) {
  float e[3];
  quat_to_euler(q, e);
  return Value::vec3(e[0] / kDeg, e[1] / kDeg, e[2] / kDeg);
}
void set_euler_deg(float q[4], const Value& v) {
  const float e[3] = {v.v[0] * kDeg, v.v[1] * kDeg, v.v[2] * kDeg};
  euler_to_quat(e, q);
}
int axis(Ctx& c, float x, float y, float z) {
  IgnisTransform* t = transform(c, target(c, 0));
  const float v[3] = {x, y, z};
  float o[3] = {x, y, z}, q[4];
  if (t) { normalized(t->rotation, q); rotate(q, v, o); }
  c.out(0, Value::vec3(o[0], o[1], o[2]));
  return 0;
}
std::string resolve_asset(Ctx& c, const std::string& p) {
  const std::string& base = H(c).sys->base_dir();
  if (p.empty() || base.empty() || std::filesystem::path(p).is_absolute()) return p;
  std::error_code ec;
  const std::filesystem::path full = std::filesystem::path(base) / p;
  return std::filesystem::exists(full, ec) ? full.generic_string() : p;
}
void input_flags(Ctx& c, uint32_t found, uint32_t flags) {
  c.out(0, Value::boolean(found && (flags & IGNIS_INPUT_HELD)));
  c.out(1, Value::boolean(found && (flags & IGNIS_INPUT_PRESSED)));
  c.out(2, Value::boolean(found && (flags & IGNIS_INPUT_RELEASED)));
}
uint32_t action_flags(Ctx& c, const std::string& name) {
  uint32_t f = 0;
  if (!HOST_HAS(HO(c), input_action) || !HO(c)->input_action(HO(c)->user, name.c_str(), &f)) return 0;
  return f;
}

// SpawnShape / AddShape: a primitive mesh with a material of colour `col`, and a body (physics 1 static, 2 dynamic), on entity e
bool add_shape(Ctx& c, IgnisEntity e, int shape, const Value& col, int physics, bool trigger) {
  IgnisScriptContext& x = X(c);
  const IgnisHost* h = HO(c);
  if (!x.api || !x.api->entity_alive(x.world, e) || !HOST_HAS(h, mesh_primitive)) return false;
  shape = std::clamp(shape, 0, 4);
  IgnisMeshRenderer mr{h->mesh_primitive(h->user, uint32_t(shape)), IGNIS_NO_ASSET};
  if (mr.mesh == IGNIS_NO_ASSET) return false;
  if (HOST_HAS(h, create_material)) {
    GraphSystem::Host& hs = H(c);
    if (hs.materials_user != h->user) { hs.materials.clear(); hs.materials_user = h->user; }
    float rgb[3];
    put(rgb, col);
    std::array<int, 4> key{};
    for (int k = 0; k < 3; ++k) key[size_t(k)] = int(std::lround(std::clamp(rgb[k], 0.f, 1.f) * 255.f));
    auto it = hs.materials.find(key);
    if (it == hs.materials.end()) {
      IgnisMaterialDesc md{};
      for (int k = 0; k < 3; ++k) md.base_color[k] = float(key[size_t(k)]) / 255.f;
      md.base_color[3] = 1.f;
      md.roughness = 0.6f;
      it = hs.materials.emplace(key, h->create_material(h->user, &md)).first;
    }
    mr.material = it->second;
  }
  x.api->component_add(x.world, e, x.core.mesh_renderer, &mr);
  if (physics == 1 || physics == 2) {
    if (!HOST_HAS(h, physics_add_body)) return false;
    IgnisBodyDesc b{};
    b.type = physics == 2 ? IGNIS_BODY_DYNAMIC : IGNIS_BODY_STATIC;
    b.mass = 1.f;
    b.restitution = 0.2f;
    b.friction = 0.6f;
    b.shape = shape == 1 ? IGNIS_SHAPE_SPHERE : shape == 3 ? IGNIS_SHAPE_CAPSULE : IGNIS_SHAPE_BOX;
    if (shape == 1) b.size[0] = 0.5f;
    else if (shape == 3) { b.size[0] = 0.5f; b.size[1] = 0.5f; }
    else if (shape == 2) { b.size[0] = 0.5f; b.size[1] = 0.01f; b.size[2] = 0.5f; }
    else { b.size[0] = b.size[1] = b.size[2] = 0.5f; }
    if (h->physics_add_body(h->user, e, &b) != IGNIS_OK) return false;
    if (trigger && HOST_HAS(h, physics_set_trigger)) h->physics_set_trigger(h->user, e, 1);
  }
  return true;
}

PinDef ex(const char* n) { return {n, Type::Exec, {}}; }
PinDef ent(const char* n) { return {n, Type::Entity, Value::entity(0)}; }
PinDef v3(const char* n, float x = 0, float y = 0, float z = 0) { return {n, Type::Vec3, Value::vec3(x, y, z)}; }
PinDef fl(const char* n, float d = 0) { return {n, Type::Float, Value::number(d)}; }
PinDef bo(const char* n, bool d = false) { return {n, Type::Bool, Value::boolean(d)}; }
PinDef st(const char* n, const char* d = "") { return {n, Type::String, Value::string(d)}; }
PinDef in_(const char* n) { return {n, Type::Int, Value::integer(0)}; }

void add(const char* type, const char* cat, const char* help, std::vector<PinDef> ins, std::vector<PinDef> outs, sg::NodeFn fn, bool event = false) {
  sg::register_node({type, cat, help, std::move(ins), std::move(outs), {}, event, fn});
}

void register_all() {
  // events
  add("TriggerEnter", "Events", "Something started overlapping this entity's trigger collider.", {}, {ex("Out"), ent("Other")}, nullptr, true);
  add("TriggerExit", "Events", "Something stopped overlapping this entity's trigger collider.", {}, {ex("Out"), ent("Other")}, nullptr, true);

  // transforms (the entity's own Transform: world space for entities without a parent)
  add("GetPosition", "Transform", "The entity's position (Target: none = this entity).", {ent("Target")}, {v3("Position")}, [](Ctx& c) {
    IgnisTransform* t = transform(c, target(c, 0));
    c.out(0, t ? vec(t->position) : Value::vec3(0, 0, 0));
    return 0;
  });
  add("SetPosition", "Transform", "Moves the entity to Position.", {ex("In"), ent("Target"), v3("Position")}, {ex("Out")}, [](Ctx& c) {
    if (IgnisTransform* t = transform(c, target(c, 1))) put(t->position, c.in(2));
    return 0;
  });
  add("Translate", "Transform", "Moves the entity by Offset (Local: along its own axes).", {ex("In"), ent("Target"), v3("Offset"), bo("Local")}, {ex("Out")},
      [](Ctx& c) {
        if (IgnisTransform* t = transform(c, target(c, 1))) {
          float o[3], q[4];
          put(o, c.in(2));
          if (c.in(3).to_bool()) { const float l[3] = {o[0], o[1], o[2]}; normalized(t->rotation, q); rotate(q, l, o); }
          for (int k = 0; k < 3; ++k) t->position[k] += o[k];
        }
        return 0;
      });
  add("GetRotation", "Transform", "The entity's rotation in degrees (X pitch, Y yaw, Z roll).", {ent("Target")}, {v3("Rotation")}, [](Ctx& c) {
    IgnisTransform* t = transform(c, target(c, 0));
    c.out(0, t ? euler_deg(t->rotation) : Value::vec3(0, 0, 0));
    return 0;
  });
  add("SetRotation", "Transform", "Sets the entity's rotation in degrees (X pitch, Y yaw, Z roll).", {ex("In"), ent("Target"), v3("Rotation")}, {ex("Out")},
      [](Ctx& c) {
        if (IgnisTransform* t = transform(c, target(c, 1))) set_euler_deg(t->rotation, c.in(2));
        return 0;
      });
  add("Rotate", "Transform", "Turns the entity by Degrees about its own axes (X pitch, Y yaw, Z roll).", {ex("In"), ent("Target"), v3("Degrees")}, {ex("Out")},
      [](Ctx& c) {
        if (IgnisTransform* t = transform(c, target(c, 1))) {
          float d[4], q[4];
          set_euler_deg(d, c.in(2));
          normalized(t->rotation, q);
          qmul(q, d, t->rotation);
        }
        return 0;
      });
  add("LookAt", "Transform", "Turns the entity so its forward (-Z) points at Point.", {ex("In"), ent("Target"), v3("Point")}, {ex("Out")}, [](Ctx& c) {
    if (IgnisTransform* t = transform(c, target(c, 1))) {
      const Value p = c.in(2);
      const float dx = p.v[0] - t->position[0], dy = p.v[1] - t->position[1], dz = p.v[2] - t->position[2];
      const float h = std::sqrt(dx * dx + dz * dz);
      if (h > 1e-6f || std::fabs(dy) > 1e-6f) {
        const float e[3] = {std::atan2(dy, h), std::atan2(-dx, -dz), 0.f};
        euler_to_quat(e, t->rotation);
      }
    }
    return 0;
  });
  add("GetScale", "Transform", "The entity's scale.", {ent("Target")}, {v3("Scale", 1, 1, 1)}, [](Ctx& c) {
    IgnisTransform* t = transform(c, target(c, 0));
    c.out(0, t ? vec(t->scale) : Value::vec3(1, 1, 1));
    return 0;
  });
  add("SetScale", "Transform", "Sets the entity's scale.", {ex("In"), ent("Target"), v3("Scale", 1, 1, 1)}, {ex("Out")}, [](Ctx& c) {
    if (IgnisTransform* t = transform(c, target(c, 1))) put(t->scale, c.in(2));
    return 0;
  });
  add("GetForward", "Transform", "The direction the entity faces (its -Z axis).", {ent("Target")}, {v3("Direction")}, [](Ctx& c) { return axis(c, 0, 0, -1); });
  add("GetRight", "Transform", "The entity's right (+X axis).", {ent("Target")}, {v3("Direction")}, [](Ctx& c) { return axis(c, 1, 0, 0); });
  add("GetUp", "Transform", "The entity's up (+Y axis).", {ent("Target")}, {v3("Direction")}, [](Ctx& c) { return axis(c, 0, 1, 0); });

  // entities
  add("FindEntity", "Entity", "The entity with this Name (Found: false if there is none).", {st("Name")}, {ent("Entity"), bo("Found")}, [](Ctx& c) {
    IgnisEntity e{IGNIS_NO_ENTITY, 0};
    const bool ok = HOST_HAS(HO(c), find_entity) && HO(c)->find_entity(HO(c)->user, c.in(0).s.c_str(), &e) == IGNIS_OK;
    c.out(0, Value::entity(ok ? GraphSystem::pack(e) : 0));
    c.out(1, Value::boolean(ok));
    return 0;
  });
  add("GetName", "Entity", "The entity's name (Target: none = this entity).", {ent("Target")}, {st("Name")}, [](Ctx& c) {
    char buf[128] = {};
    if (HOST_HAS(HO(c), entity_name)) HO(c)->entity_name(HO(c)->user, target(c, 0), buf, sizeof buf);
    c.out(0, Value::string(buf));
    return 0;
  });
  add("IsValid", "Entity", "True while Entity exists.", {ent("Entity")}, {bo("Valid")}, [](Ctx& c) {
    const IgnisEntity e = GraphSystem::unpack(c.in(0).e);
    c.out(0, Value::boolean(e.index != IGNIS_NO_ENTITY && X(c).api && X(c).api->entity_alive(X(c).world, e)));
    return 0;
  });
  add("DestroyEntity", "Entity", "Removes the entity (Target: none = this entity).", {ex("In"), ent("Target")}, {ex("Out")}, [](Ctx& c) {
    const IgnisEntity e = target(c, 1);
    if (X(c).api && X(c).api->entity_alive(X(c).world, e)) X(c).api->entity_destroy(X(c).world, e);
    return 0;
  });
  add("SpawnPrefab", "Entity", "Creates a prefab's entities at Position / Rotation (degrees); Entity is its root.",
      {ex("In"), st("Prefab"), v3("Position"), v3("Rotation")}, {ex("Out"), ent("Entity")}, [](Ctx& c) {
        IgnisEntity out[64];
        uint32_t n = 0;
        if (HOST_HAS(HO(c), spawn_prefab)) {
          IgnisTransform root{{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
          put(root.position, c.in(2));
          set_euler_deg(root.rotation, c.in(3));
          const std::string path = resolve_asset(c, c.in(1).s);
          n = HO(c)->spawn_prefab(HO(c)->user, path.c_str(), &root, out, 64);
        }
        if (!n) c.error("cannot spawn prefab \"" + c.in(1).s + "\"");
        c.out(1, Value::entity(n ? GraphSystem::pack(out[0]) : 0));
        return 0;
      });
  add("SpawnShape", "Entity",
      "Creates a primitive (Shape 0 cube, 1 sphere, 2 plane, 3 capsule, 4 prism) at Position with Scale and Color; Physics 0 none, 1 static, "
      "2 dynamic (Mass 1); Trigger: a sensor that reports TriggerEnter / TriggerExit instead of colliding.",
      {ex("In"), in_("Shape"), v3("Position"), v3("Scale", 1, 1, 1), v3("Color", 0.8f, 0.8f, 0.8f), in_("Physics"), bo("Trigger")}, {ex("Out"), ent("Entity")},
      [](Ctx& c) {
        IgnisScriptContext& x = X(c);
        IgnisEntity e{IGNIS_NO_ENTITY, 0};
        if (!x.api || x.api->entity_create(x.world, &e) != IGNIS_OK) { c.error("cannot create an entity"); c.out(1, Value::entity(0)); return 0; }
        IgnisTransform t{{0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1}};
        put(t.position, c.in(2));
        put(t.scale, c.in(3));
        x.api->component_add(x.world, e, x.core.transform, &t);
        if (!add_shape(c, e, int(c.in(1).to_int()), c.in(4), int(c.in(5).to_int()), c.in(6).to_bool())) c.error("cannot make the shape");
        c.out(1, Value::entity(GraphSystem::pack(e)));
        return 0;
      });
  add("AddShape", "Entity", "Gives an entity (Target: none = this entity) a primitive mesh, Color and optionally a body (like SpawnShape).",
      {ex("In"), ent("Target"), in_("Shape"), v3("Color", 0.8f, 0.8f, 0.8f), in_("Physics"), bo("Trigger")}, {ex("Out")}, [](Ctx& c) {
        if (!add_shape(c, target(c, 1), int(c.in(2).to_int()), c.in(3), int(c.in(4).to_int()), c.in(5).to_bool())) c.error("cannot make the shape");
        return 0;
      });
  add("SendEvent", "Entity", "Runs the custom event Name in Target's graph (Target: none = this entity).", {ex("In"), ent("Target"), st("Event", "MyEvent")},
      {ex("Out")}, [](Ctx& c) {
        H(c).sys->send(X(c), target(c, 1), c.in(2).s);
        return 0;
      });
  add("BroadcastEvent", "Entity", "Runs the custom event Name in every graph that has it.", {ex("In"), st("Event", "MyEvent")}, {ex("Out")}, [](Ctx& c) {
    H(c).sys->send(X(c), {IGNIS_NO_ENTITY, 0}, c.in(1).s);
    return 0;
  });

  // input
  add("InputAction", "Input", "An input action of the project (Project Settings > Input): held, pressed this frame, released this frame.", {st("Action", "Jump")},
      {bo("Held"), bo("Pressed"), bo("Released")}, [](Ctx& c) {
        const uint32_t f = action_flags(c, c.in(0).s);
        input_flags(c, 1, f);
        return 0;
      });
  add("InputKey", "Input", "A key by name (\"W\", \"Space\", \"Mouse Left\"...): held, pressed this frame, released this frame.", {st("Key", "Space")},
      {bo("Held"), bo("Pressed"), bo("Released")}, [](Ctx& c) {
        uint32_t f = 0;
        const uint32_t ok = HOST_HAS(HO(c), input_key) ? HO(c)->input_key(HO(c)->user, c.in(0).s.c_str(), &f) : 0;
        input_flags(c, ok, f);
        return 0;
      });
  add("InputAxis", "Input", "-1 while Negative is held, +1 while Positive is held (input actions), 0 for both or neither.", {st("Negative", "MoveLeft"), st("Positive", "MoveRight")},
      {fl("Value")}, [](Ctx& c) {
        const float neg = (action_flags(c, c.in(0).s) & IGNIS_INPUT_HELD) ? 1.f : 0.f, pos = (action_flags(c, c.in(1).s) & IGNIS_INPUT_HELD) ? 1.f : 0.f;
        c.out(0, Value::number(pos - neg));
        return 0;
      });
  add("MouseDelta", "Input", "How far the mouse moved this frame while the right button is held, in pixels.", {}, {fl("X"), fl("Y")}, [](Ctx& c) {
    c.out(0, Value::number(X(c).input.mouse_dx));
    c.out(1, Value::number(X(c).input.mouse_dy));
    return 0;
  });

  // physics
  add("AddImpulse", "Physics", "Pushes a rigid body: changes its velocity by Impulse / mass.", {ex("In"), ent("Target"), v3("Impulse")}, {ex("Out")}, [](Ctx& c) {
    float v[3];
    put(v, c.in(2));
    if (HOST_HAS(HO(c), physics_impulse)) HO(c)->physics_impulse(HO(c)->user, target(c, 1), v);
    return 0;
  });
  add("SetVelocity", "Physics", "Sets a rigid body's velocity (m/s).", {ex("In"), ent("Target"), v3("Velocity")}, {ex("Out")}, [](Ctx& c) {
    float v[3];
    put(v, c.in(2));
    if (HOST_HAS(HO(c), physics_set_velocity)) HO(c)->physics_set_velocity(HO(c)->user, target(c, 1), v);
    return 0;
  });
  add("GetVelocity", "Physics", "A rigid body's velocity (m/s).", {ent("Target")}, {v3("Velocity")}, [](Ctx& c) {
    float v[3] = {0, 0, 0};
    if (HOST_HAS(HO(c), physics_velocity)) HO(c)->physics_velocity(HO(c)->user, target(c, 0), v);
    c.out(0, vec(v));
    return 0;
  });
  add("Raycast", "Physics", "The first collider along a ray from Origin in Direction, up to Max Distance.", {v3("Origin"), v3("Direction", 0, -1, 0), fl("MaxDistance", 100)},
      {bo("Hit"), ent("Entity"), v3("Point"), v3("Normal"), fl("Distance")}, [](Ctx& c) {
        float o[3], d[3];
        put(o, c.in(0));
        put(d, c.in(1));
        IgnisRayHit hit{};
        const bool ok = HOST_HAS(HO(c), physics_raycast) && HO(c)->physics_raycast(HO(c)->user, o, d, c.in(2).to_float(), &hit);
        c.out(0, Value::boolean(ok));
        c.out(1, Value::entity(ok ? GraphSystem::pack(hit.entity) : 0));
        c.out(2, ok ? vec(hit.point) : Value::vec3(0, 0, 0));
        c.out(3, ok ? vec(hit.normal) : Value::vec3(0, 0, 0));
        c.out(4, Value::number(ok ? hit.distance : 0.f));
        return 0;
      });
  add("MoveCharacter", "Physics", "Drives a CharacterController this frame: Move is the wish direction (length 1 = full speed).",
      {ex("In"), ent("Target"), v3("Move"), bo("Run"), bo("Jump")}, {ex("Out")}, [](Ctx& c) {
        float m[3];
        put(m, c.in(2));
        if (HOST_HAS(HO(c), character_move)) HO(c)->character_move(HO(c)->user, target(c, 1), m, c.in(3).to_bool(), c.in(4).to_bool());
        return 0;
      });
  add("CharacterInfo", "Physics", "A CharacterController's state.", {ent("Target")}, {bo("Grounded"), v3("Velocity"), v3("Position")}, [](Ctx& c) {
    IgnisCharacterInfo info{};
    const bool ok = HOST_HAS(HO(c), character_info) && HO(c)->character_info(HO(c)->user, target(c, 0), &info);
    c.out(0, Value::boolean(ok && info.grounded));
    c.out(1, ok ? vec(info.velocity) : Value::vec3(0, 0, 0));
    c.out(2, ok ? vec(info.position) : Value::vec3(0, 0, 0));
    return 0;
  });

  // audio, effects, UI, sky, game
  add("PlaySound", "Audio", "Plays a sound of the sound bank (At Position: from Position in the world, else everywhere).",
      {ex("In"), st("Sound"), bo("AtPosition"), v3("Position"), fl("Volume", 1), fl("Pitch", 1)}, {ex("Out"), in_("Voice")}, [](Ctx& c) {
        float p[3];
        put(p, c.in(3));
        uint32_t voice = 0;
        if (HOST_HAS(HO(c), audio_play))
          voice = HO(c)->audio_play(HO(c)->user, c.in(1).s.c_str(), c.in(2).to_bool() ? p : nullptr, c.in(4).to_float(), c.in(5).to_float());
        c.out(1, Value::integer(voice));
        return 0;
      });
  add("SpawnEffect", "Effects", "Starts a particle effect (.vfx) at Position.", {ex("In"), st("Effect"), v3("Position")}, {ex("Out"), in_("Effect")}, [](Ctx& c) {
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    put(m + 12, c.in(2));
    uint32_t id = 0;
    const std::string path = resolve_asset(c, c.in(1).s);
    if (HOST_HAS(HO(c), vfx_spawn)) id = HO(c)->vfx_spawn(HO(c)->user, path.c_str(), m, uint32_t(c.inst.random01() * 4294967040.f));
    c.out(1, Value::integer(id));
    return 0;
  });
  add("SetUIText", "UI", "Sets the text of a node (by name) of a UiCanvas.", {ex("In"), ent("Canvas"), st("Node"), st("Text")}, {ex("Out")}, [](Ctx& c) {
    if (HOST_HAS(HO(c), ui_set_text)) HO(c)->ui_set_text(HO(c)->user, target(c, 1), c.in(2).s.c_str(), c.in(3).s.c_str());
    return 0;
  });
  add("SetTimeOfDay", "World", "Sets the sky's time of day (hours, 0..24).", {ex("In"), fl("Hours", 12)}, {ex("Out")}, [](Ctx& c) {
    if (HOST_HAS(HO(c), sky_set_time)) HO(c)->sky_set_time(HO(c)->user, c.in(1).to_float());
    return 0;
  });
  add("Quit", "World", "Ends the game after this frame.", {ex("In")}, {}, [](Ctx& c) {
    if (HOST_HAS(HO(c), quit)) HO(c)->quit(HO(c)->user);
    return -1;
  });
  add("DeltaTime", "Context", "Seconds since the previous frame.", {}, {fl("Seconds")}, [](Ctx& c) {
    c.out(0, Value::number(X(c).dt));
    return 0;
  });
}
}  // namespace

void register_engine_nodes() {
  static const bool done = (register_all(), true);
  (void)done;
}

// ---- the system ----------------------------------------------------------------------------------------------------------------------------
GraphSystem::GraphSystem() : host_(std::make_unique<Host>()) {
  register_engine_nodes();
  host_->sys = this;
}
GraphSystem::~GraphSystem() = default;

void GraphSystem::clear() { instances_.clear(); }

sg::Instance* GraphSystem::instance(IgnisEntity e) {
  auto it = instances_.find(pack(e));
  return it == instances_.end() ? nullptr : it->second.inst.get();
}

std::vector<IgnisEntity> GraphSystem::running(const std::string& path) const {
  std::vector<IgnisEntity> out;
  for (const auto& [key, r] : instances_) {
    auto f = files_.find(r.file);
    if (f == files_.end()) continue;
    std::error_code ec;
    if (f->second.path == path || std::filesystem::equivalent(f->second.path, path, ec)) out.push_back(unpack(key));
  }
  return out;
}

void GraphSystem::add_log(IgnisScriptContext& ctx, const std::string& line) {
  if (log_.size() >= 256) log_.erase(log_.begin());
  log_.push_back(line);
  if (HOST_HAS(ctx.host, log)) ctx.host->log(ctx.host->user, line.c_str());
}

std::string GraphSystem::resolve(const std::string& name) const {
  if (base_dir_.empty() || std::filesystem::path(name).is_absolute()) return name;
  std::error_code ec;
  const std::filesystem::path full = std::filesystem::path(base_dir_) / name;
  return std::filesystem::exists(full, ec) ? full.generic_string() : name;
}

namespace {
long long stamp_of(const std::string& path) {
  std::error_code ec;
  const auto t = std::filesystem::last_write_time(path, ec);
  return ec ? 0 : static_cast<long long>(t.time_since_epoch().count());
}
// Loads and compiles; false (logging why) when the file is missing or has errors.
bool build(const std::string& path, const std::string& name, std::shared_ptr<const sg::Program>* out, std::vector<std::string>* lines) {
  sg::Graph g;
  std::string err, warn;
  if (!sg::load(path, &g, &err, &warn)) { lines->push_back("graph " + name + ": " + err); return false; }
  size_t a = 0;
  for (size_t b; (b = warn.find('\n', a)) != std::string::npos; a = b + 1) lines->push_back("graph " + name + ": warning: " + warn.substr(a, b - a));
  auto prog = sg::compile(g);
  for (const sg::Diagnostic& d : prog->warnings) lines->push_back("graph " + name + ": node " + std::to_string(d.node) + ": warning: " + d.message);
  for (const sg::Diagnostic& d : prog->errors) lines->push_back("graph " + name + ": node " + std::to_string(d.node) + ": " + d.message);
  if (!prog->ok) return false;
  *out = std::move(prog);
  return true;
}
}  // namespace

GraphSystem::File* GraphSystem::file(IgnisScriptContext& ctx, const std::string& name) {
  auto it = files_.find(name);
  if (it != files_.end()) return &it->second;
  File& f = files_[name];
  f.path = resolve(name);
  f.stamp = stamp_of(f.path);
  std::vector<std::string> lines;
  f.failed = !build(f.path, name, &f.prog, &lines);
  for (const std::string& l : lines) add_log(ctx, l);
  return &f;
}

void GraphSystem::poll_files(IgnisScriptContext& ctx) {
  for (auto& [name, f] : files_) {
    const std::string path = resolve(name);
    const long long st = stamp_of(path);
    if (st == f.stamp && path == f.path) continue;
    f.path = path;
    f.stamp = st;
    std::vector<std::string> lines;
    std::shared_ptr<const sg::Program> prog;
    const bool ok = build(path, name, &prog, &lines);
    for (const std::string& l : lines) add_log(ctx, l);
    f.failed = !ok;
    if (ok) {
      f.prog = std::move(prog);
      ++reloads_;
      add_log(ctx, "graph " + name + ": reloaded");
    } else if (f.prog) {
      add_log(ctx, "graph " + name + ": keeps running the last version that compiled");
    }
  }
}

uint32_t GraphSystem::send(IgnisScriptContext& ctx, IgnisEntity target, const std::string& name, const std::vector<sg::Value>& args) {
  host_->ctx = &ctx;
  uint32_t n = 0;
  if (target.index != IGNIS_NO_ENTITY) {
    if (sg::Instance* i = instance(target)) n += i->fire(name, args);
    return n;
  }
  std::vector<sg::Instance*> all;
  for (auto& [k, r] : instances_) if (r.started) all.push_back(r.inst.get());
  for (sg::Instance* i : all) n += i->fire(name, args);
  return n;
}

void GraphSystem::update(IgnisScriptContext& ctx) {
  host_->ctx = &ctx;
  if (hot_reload_) {
    since_poll_ += ctx.dt;
    if (since_poll_ >= 0.5) { since_poll_ = 0; poll_files(ctx); }
  }
  World& world = cpp_world(ctx.world);
  struct Seen { uint64_t key; std::string file; uint32_t seed; bool enabled; };
  std::vector<Seen> seen;
  world.each<ScriptGraph>([&](Entity e, ScriptGraph& sgc) {
    sgc.file[sizeof sgc.file - 1] = 0;
    seen.push_back({pack({e.index, e.generation}), sgc.file, sgc.seed, sgc.enabled != 0});
  });
  std::map<uint64_t, uint32_t> status;
  for (const Seen& s : seen) {
    if (!s.enabled || s.file.empty()) { instances_.erase(s.key); status[s.key] = 0; continue; }
    File* f = file(ctx, s.file);
    if (!f->prog) { instances_.erase(s.key); status[s.key] = 2; continue; }
    status[s.key] = f->failed ? 2 : 1;
    auto it = instances_.find(s.key);
    if (it != instances_.end() && it->second.file == s.file && it->second.prog == f->prog) continue;
    Running r;
    r.file = s.file;
    r.prog = f->prog;
    r.inst = std::make_unique<sg::Instance>(f->prog, s.key, s.seed ? s.seed : s.key * 0x9E3779B97F4A7C15ull);
    r.inst->set_host(host_.get());
    const std::string tag = "graph " + s.file + ": ";
    r.inst->set_log([this, tag](const std::string& line) {
      if (host_->ctx) add_log(*host_->ctx, tag + line);
    });
    instances_[s.key] = std::move(r);
  }
  for (auto it = instances_.begin(); it != instances_.end();) {
    if (!status.count(it->first)) it = instances_.erase(it);
    else ++it;
  }
  // write the status back (a graph's Start may destroy entities: look them up again)
  auto write_status = [&] {
    world.each<ScriptGraph>([&](Entity e, ScriptGraph& sgc) {
      auto st = status.find(pack({e.index, e.generation}));
      if (st != status.end()) sgc.status = st->second;
    });
  };
  write_status();
  // Start the new ones, in entity order (the map's), then triggers and Update. Instances are only added or removed above, so the
  // pointers stay valid while graphs run.
  std::vector<Running*> run;
  for (auto& [k, r] : instances_) run.push_back(&r);
  for (Running* r : run) if (!r->started) { r->started = true; r->inst->start(); }
  if (HOST_HAS(ctx.host, physics_trigger_events)) {
    IgnisTriggerEvent evs[256];
    const uint32_t n = ctx.host->physics_trigger_events(ctx.host->user, evs, 256);
    for (uint32_t k = 0; k < n; ++k)
      if (sg::Instance* i = instance(evs[k].trigger)) i->fire(evs[k].enter ? "TriggerEnter" : "TriggerExit", {Value::entity(pack(evs[k].other))});
  }
  for (Running* r : run) r->inst->update(ctx.dt);
}

}  // namespace ignis
