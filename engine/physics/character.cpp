#include "physics/character.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace ignis {

namespace {

struct V { float x = 0, y = 0, z = 0; };
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float len(V a) { return std::sqrt(dot(a, a)); }
inline V load(const float* p) { return {p[0], p[1], p[2]}; }
inline void store(V a, float* p) { p[0] = a.x; p[1] = a.y; p[2] = a.z; }

constexpr float kSkin = 0.002f;  // contacts shallower than this are left alone

struct Mover {
  World& world;
  const PhysicsWorld& physics;
  Entity self;
  const CharacterController& c;
  Collider probe;
  const std::vector<Entity>& near;
  std::vector<ProbeContact>& contacts;
  float cos_slope;

  void touching(V feet) {
    contacts.clear();
    Transform t;
    store(feet, t.position);
    physics.probe_contacts(world, probe, t, c.mask, self, &contacts, &near);
  }
  bool walkable(const ProbeContact& pc) const { return pc.normal[1] >= cos_slope; }
  bool blocked(V feet) {
    touching(feet);
    for (const ProbeContact& pc : contacts) if (pc.depth > kSkin) return true;
    return false;
  }
  // Pushes `feet` out of everything it overlaps (deepest first, a few rounds) and removes the parts of `vel` that go into what it hit.
  // Walkable ground lifts the character straight up (so it does not slide down slopes it stands on); steeper surfaces push sideways only
  // (so walking into them cannot climb them). Returns true if a wall (non-walkable contact) was hit; *ground gets the best ground normal.
  bool resolve(V& feet, V& vel, V* ground, bool* on_ground) {
    bool wall = false;
    for (int iter = 0; iter < 6; ++iter) {
      touching(feet);
      const ProbeContact* deepest = nullptr;
      for (const ProbeContact& pc : contacts)
        if (pc.depth > kSkin && (!deepest || pc.depth > deepest->depth)) deepest = &pc;
      if (!deepest) break;
      V n = load(deepest->normal);
      const float depth = deepest->depth - kSkin * 0.5f;
      if (walkable(*deepest)) {
        feet.y += depth / std::max(n.y, 0.2f);
        if (vel.y < 0) vel.y = 0;
        if (on_ground) *on_ground = true;
        if (ground && n.y > ground->y) *ground = n;
      } else {
        if (n.y > 0) {  // too steep: acts as a wall sideways
          const float h = std::sqrt(n.x * n.x + n.z * n.z);
          n = h > 1e-4f ? V{n.x / h, 0, n.z / h} : V{0, 1, 0};
          feet = feet + n * (depth / std::max(h, 0.3f));
        } else {
          feet = feet + n * depth;  // walls and ceilings
        }
        const float into = dot(vel, n);
        if (into < 0) vel = vel - n * into;
        wall = true;
      }
    }
    return wall;
  }
  // Moves down from `feet` by up to `dist` in small pieces until something walkable is touched; false (feet unchanged) if nothing is.
  bool drop(V& feet, float dist, V* ground) {
    const int n = std::max(1, int(std::ceil(dist / (c.radius * 0.25f))));
    const float piece = dist / float(n);
    V p = feet;
    for (int i = 0; i < n; ++i) {
      p.y -= piece;
      touching(p);
      bool hit = false, walk = false;
      for (const ProbeContact& pc : contacts)
        if (pc.depth > kSkin) { hit = true; if (walkable(pc)) walk = true; }
      if (hit) {
        if (!walk) return false;
        V v{};
        bool g = false;
        resolve(p, v, ground, &g);
        if (!g) return false;
        feet = p;
        return true;
      }
    }
    return false;
  }
  // Ground under the feet within a small distance: walkable contact of the capsule lowered a little.
  bool ground_check(V feet, V* normal) {
    touching(feet - V{0, 0.05f, 0});
    bool g = false;
    for (const ProbeContact& pc : contacts)
      if (pc.depth > kSkin && walkable(pc)) {
        if (!g || pc.normal[1] > normal->y) *normal = load(pc.normal);
        g = true;
      }
    return g;
  }
};

}  // namespace

CharacterComponents register_character_components(World& world, SceneSchema& schema) {
  CharacterComponents c{};
#define F(name, type) {#name, FieldType::type, uint32_t(offsetof(CharacterController, name)), 1}
#define A(name, type, n) {#name, FieldType::type, uint32_t(offsetof(CharacterController, name)), n}
  c.controller = schema.add<CharacterController>(
      world, "CharacterController",
      {F(radius, F32), F(height, F32), F(step_height, F32), F(max_slope, F32), F(gravity, F32), F(jump_speed, F32), F(walk_speed, F32), F(run_speed, F32),
       F(acceleration, F32), F(air_control, F32), F(mask, U32), A(move, F32, 3), F(run, U32), F(jump, U32), A(velocity, F32, 3), F(grounded, U32),
       A(ground_normal, F32, 3), F(player, U32), F(camera, U32), F(camera_distance, F32), F(eye_height, F32), F(yaw, F32), F(pitch, F32)});
#undef A
#undef F
  return c;
}

Collider character_collider(const CharacterController& c) {
  Collider col;
  const float r = std::max(c.radius, 0.01f);
  const float h = std::max(c.height, 2.f * r);
  col.shape = uint32_t(ColliderShape::Capsule);
  col.size[0] = r;
  col.size[1] = std::max(h * 0.5f - r, 0.f);
  col.size[2] = 0;
  col.offset[0] = 0;
  col.offset[1] = h * 0.5f;
  col.offset[2] = 0;
  return col;
}

void CharacterSystem::update(World& world, const PhysicsWorld& physics, float dt) {
  std::vector<Entity> ents;
  world.each<CharacterController, Transform>([&](Entity e, CharacterController&, Transform&) { ents.push_back(e); });
  for (Entity e : ents) move(world, physics, e, dt);
}

void CharacterSystem::move(World& world, const PhysicsWorld& physics, Entity e, float dt) {
  CharacterController* cp = world.get<CharacterController>(e);
  Transform* tp = world.get<Transform>(e);
  if (!cp || !tp || !(dt > 0)) return;
  CharacterController& c = *cp;
  dt = std::min(dt, 0.1f);
  V feet = load(tp->position);
  V vel = load(c.velocity);
  if (!std::isfinite(feet.x + feet.y + feet.z)) return;
  if (!std::isfinite(vel.x + vel.y + vel.z)) vel = {};
  const float slope = std::min(std::max(c.max_slope, 0.f), 89.f) * 3.14159265f / 180.f;
  const float step = std::max(c.step_height, 0.f);
  const bool was_grounded = c.grounded != 0;

  // wanted horizontal velocity and acceleration toward it
  V wish{c.move[0], 0, c.move[2]};
  if (!std::isfinite(wish.x + wish.z)) wish = {};
  const float wl = len(wish);
  if (wl > 1) wish = wish * (1.f / wl);
  const V target = wish * (c.run ? c.run_speed : c.walk_speed);
  const float accel = std::max(c.acceleration, 0.f) * (was_grounded ? 1.f : std::clamp(c.air_control, 0.f, 1.f));
  V dh{target.x - vel.x, 0, target.z - vel.z};
  const float dl = len(dh), maxd = accel * dt;
  if (dl > maxd) dh = dh * (maxd / dl);
  vel.x += dh.x;
  vel.z += dh.z;

  bool jumped = false;
  if (c.jump && was_grounded) { vel.y = c.jump_speed; jumped = true; }
  c.jump = 0;
  if (!was_grounded || jumped) vel.y -= c.gravity * dt;
  else vel.y = std::min(vel.y, 0.f);

  // everything the moves this frame can touch, gathered once
  const Collider probe = character_collider(c);
  const float reach = len(vel) * dt + step + c.radius + 0.2f;
  Collider big;
  big.shape = uint32_t(ColliderShape::Sphere);
  big.size[0] = std::max(c.height, 2.f * c.radius) * 0.5f + reach;
  Transform bt;
  bt.position[0] = feet.x; bt.position[1] = feet.y + probe.offset[1]; bt.position[2] = feet.z;
  near_ = physics.overlap(world, big, bt, c.mask, false);
  near_.erase(std::remove(near_.begin(), near_.end(), e), near_.end());
  Mover m{world, physics, e, c, probe, near_, contacts_, std::cos(slope)};

  V ground{0, 1, 0};
  bool grounded = false;
  const V d = vel * dt;
  const int n = std::clamp(int(std::ceil(len(d) / std::max(c.radius * 0.5f, 0.01f))), 1, 32);
  const V piece = d * (1.f / float(n));
  for (int i = 0; i < n; ++i) {
    const V start = feet;
    V try_vel = vel;
    V p = start + piece;
    bool g = false;
    const bool wall = m.resolve(p, try_vel, &ground, &g);
    // blocked by a wall while on the ground: if walkable ground lies just beyond it no higher than step_height (a ray down in front of the
    // capsule finds it), step up onto it. Rays rather than the capsule decide this, because the round bottom of the capsule meets the edge
    // of a ledge at a steep angle.
    if (wall && (was_grounded || grounded) && step > 0) {
      V hd{piece.x, 0, piece.z};
      const float hl = len(hd);
      if (hl > 1e-6f) {
        hd = hd * (1.f / hl);
        const float reach_ahead = c.radius + 0.05f;
        const float o[3] = {start.x + hd.x * reach_ahead, start.y + step + 0.02f, start.z + hd.z * reach_ahead};
        const float down[3] = {0, -1, 0};
        RayHit hit;
        if (physics.raycast(world, o, down, step + 0.01f, &hit, c.mask) && !(hit.entity == e) && hit.normal[1] >= m.cos_slope && hit.distance > 0.001f) {
          const V q{start.x + piece.x, o[1] - hit.distance + kSkin, start.z + piece.z};
          if (!m.blocked(q)) {
            p = q;
            try_vel = vel;
            try_vel.y = std::min(try_vel.y, 0.f);
            g = true;
            ground = load(hit.normal);
          }
        }
      }
    }
    feet = p;
    vel = try_vel;
    grounded = grounded || g;
  }

  // follow the ground down slopes and stairs instead of launching off them
  if (!grounded && was_grounded && !jumped && vel.y <= 0) {
    V q = feet;
    V qground{0, 1, 0};
    if (m.drop(q, step + 0.05f, &qground)) { feet = q; grounded = true; ground = qground; }
  }
  V gn{0, 1, 0};
  if (!jumped && m.ground_check(feet, &gn)) { grounded = true; ground = gn; }
  if (grounded && vel.y < 0) vel.y = 0;
  if (jumped && vel.y > 0) grounded = false;

  store(feet, tp->position);
  store(vel, c.velocity);
  c.grounded = grounded ? 1u : 0u;
  store(grounded ? ground : V{0, 1, 0}, c.ground_normal);
  // face the direction of travel (yaw only)
  if (wl > 0.05f) {
    const float yaw = std::atan2(-wish.x, -wish.z);
    tp->rotation[0] = 0; tp->rotation[1] = std::sin(yaw * 0.5f); tp->rotation[2] = 0; tp->rotation[3] = std::cos(yaw * 0.5f);
  }
}

bool character_camera(World& world, const PhysicsWorld& physics, Entity e, CharacterCamera mode, Transform* out) {
  const CharacterController* c = world.get<CharacterController>(e);
  const Transform* t = world.get<Transform>(e);
  if (!c || !t || !out) return false;
  const float yaw = c->yaw, pitch = std::clamp(c->pitch, -1.55f, 1.55f);
  const V eye{t->position[0], t->position[1] + c->eye_height, t->position[2]};
  const float cp = std::cos(pitch);
  const V fwd{-std::sin(yaw) * cp, std::sin(pitch), -std::cos(yaw) * cp};
  V pos = eye;
  if (mode == CharacterCamera::ThirdPerson) {
    float dist = std::max(c->camera_distance, 0.f);
    const float back[3] = {-fwd.x, -fwd.y, -fwd.z};
    const float o[3] = {eye.x, eye.y, eye.z};
    RayHit hit;
    // rays from the eye can start inside the character's own collider: ignore hits on it by starting past its radius
    const float skip = c->radius + 0.05f;
    const float o2[3] = {o[0] + back[0] * skip, o[1] + back[1] * skip, o[2] + back[2] * skip};
    if (dist > skip && physics.raycast(world, o2, back, dist - skip, &hit, c->mask) && !(hit.entity == e)) dist = std::max(skip + hit.distance - 0.25f, 0.1f);
    pos = eye - fwd * dist;
  }
  const float sy = std::sin(yaw * 0.5f), cy = std::cos(yaw * 0.5f), sp = std::sin(pitch * 0.5f), cq = std::cos(pitch * 0.5f);
  *out = Transform{};
  store(pos, out->position);
  out->rotation[0] = cy * sp;
  out->rotation[1] = sy * cq;
  out->rotation[2] = -sy * sp;
  out->rotation[3] = cy * cq;
  return true;
}

void apply_character_input(CharacterController& c, const CharacterInput& in) {
  c.yaw -= in.look_dx * in.sensitivity;
  c.pitch = std::clamp(c.pitch - in.look_dy * in.sensitivity, -1.5f, 1.5f);
  const float fx = -std::sin(c.yaw), fz = -std::cos(c.yaw);  // flat forward
  const float rx = std::cos(c.yaw), rz = -std::sin(c.yaw);
  c.move[0] = fx * in.forward + rx * in.right;
  c.move[1] = 0;
  c.move[2] = fz * in.forward + rz * in.right;
  c.run = in.run ? 1u : 0u;
  if (in.jump) c.jump = 1;
}

}  // namespace ignis
