#include "scene/transform.h"

#include "physics/character.h"
#include "physics/physics.h"
#include "script_graph/graph_component.h"
#include "gi/gi_component.h"

#include <algorithm>
#include <vector>

namespace ignis {

Mat4 operator*(const Mat4& a, const Mat4& b) {
  Mat4 r;
  for (int c = 0; c < 4; ++c)
    for (int row = 0; row < 4; ++row) {
      float s = 0;
      for (int k = 0; k < 4; ++k) s += a.at(row, k) * b.at(k, c);
      r.at(row, c) = s;
    }
  return r;
}

namespace {
void quat_mul(const float a[4], const float b[4], float o[4]) {
  o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
  o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
  o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
  o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
}  // namespace

void euler_to_quat(const float e[3], float q[4]) {
  const float qy[4] = {0, std::sin(e[1] * 0.5f), 0, std::cos(e[1] * 0.5f)};
  const float qx[4] = {std::sin(e[0] * 0.5f), 0, 0, std::cos(e[0] * 0.5f)};
  const float qz[4] = {0, 0, std::sin(e[2] * 0.5f), std::cos(e[2] * 0.5f)};
  float t[4];
  quat_mul(qy, qx, t);
  quat_mul(t, qz, q);
}

void quat_to_euler(const float q[4], float e[3]) {
  // Build the rotation matrix of q = qy*qx*qz and read the angles back (R = Ry * Rx * Rz).
  Transform t;
  for (int i = 0; i < 4; ++i) t.rotation[i] = q[i];
  const Mat4 m = compose(t);
  // R[1][2] = -sin(pitch)
  const float sp = -m.at(1, 2);
  e[0] = std::asin(std::min(1.f, std::max(-1.f, sp)));
  if (std::fabs(sp) < 0.99999f) {
    e[1] = std::atan2(m.at(0, 2), m.at(2, 2));
    e[2] = std::atan2(m.at(1, 0), m.at(1, 1));
  } else {  // gimbal lock: fold roll into yaw's partner
    e[1] = std::atan2(-m.at(2, 0), m.at(0, 0));
    e[2] = 0;
  }
}

Mat4 compose(const Transform& t) {
  float x = t.rotation[0], y = t.rotation[1], z = t.rotation[2], w = t.rotation[3];
  float n = std::sqrt(x * x + y * y + z * z + w * w);
  if (n > 1e-12f) { x /= n; y /= n; z /= n; w /= n; } else { x = y = z = 0; w = 1; }
  Mat4 r;
  r.at(0, 0) = (1 - 2 * (y * y + z * z)) * t.scale[0];
  r.at(1, 0) = (2 * (x * y + z * w)) * t.scale[0];
  r.at(2, 0) = (2 * (x * z - y * w)) * t.scale[0];
  r.at(0, 1) = (2 * (x * y - z * w)) * t.scale[1];
  r.at(1, 1) = (1 - 2 * (x * x + z * z)) * t.scale[1];
  r.at(2, 1) = (2 * (y * z + x * w)) * t.scale[1];
  r.at(0, 2) = (2 * (x * z + y * w)) * t.scale[2];
  r.at(1, 2) = (2 * (y * z - x * w)) * t.scale[2];
  r.at(2, 2) = (1 - 2 * (x * x + y * y)) * t.scale[2];
  r.at(0, 3) = t.position[0];
  r.at(1, 3) = t.position[1];
  r.at(2, 3) = t.position[2];
  return r;
}

Transform decompose(const Mat4& m) {
  Transform t;
  for (int i = 0; i < 3; ++i) t.position[i] = m.at(i, 3);
  float sx = std::sqrt(m.at(0, 0) * m.at(0, 0) + m.at(1, 0) * m.at(1, 0) + m.at(2, 0) * m.at(2, 0));
  float sy = std::sqrt(m.at(0, 1) * m.at(0, 1) + m.at(1, 1) * m.at(1, 1) + m.at(2, 1) * m.at(2, 1));
  float sz = std::sqrt(m.at(0, 2) * m.at(0, 2) + m.at(1, 2) * m.at(1, 2) + m.at(2, 2) * m.at(2, 2));
  // determinant of the upper 3x3 tells us about mirroring
  float det = m.at(0, 0) * (m.at(1, 1) * m.at(2, 2) - m.at(1, 2) * m.at(2, 1)) -
              m.at(0, 1) * (m.at(1, 0) * m.at(2, 2) - m.at(1, 2) * m.at(2, 0)) +
              m.at(0, 2) * (m.at(1, 0) * m.at(2, 1) - m.at(1, 1) * m.at(2, 0));
  if (det < 0) sx = -sx;
  t.scale[0] = sx; t.scale[1] = sy; t.scale[2] = sz;
  if (std::fabs(sx) < 1e-12f || sy < 1e-12f || sz < 1e-12f) return t;  // degenerate: keep identity rotation
  float r[3][3];
  for (int row = 0; row < 3; ++row) {
    r[row][0] = m.at(row, 0) / sx;
    r[row][1] = m.at(row, 1) / sy;
    r[row][2] = m.at(row, 2) / sz;
  }
  float tr = r[0][0] + r[1][1] + r[2][2], q[4];  // xyzw
  if (tr > 0) {
    float s = std::sqrt(tr + 1) * 2;
    q[3] = 0.25f * s; q[0] = (r[2][1] - r[1][2]) / s; q[1] = (r[0][2] - r[2][0]) / s; q[2] = (r[1][0] - r[0][1]) / s;
  } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
    float s = std::sqrt(1 + r[0][0] - r[1][1] - r[2][2]) * 2;
    q[3] = (r[2][1] - r[1][2]) / s; q[0] = 0.25f * s; q[1] = (r[0][1] + r[1][0]) / s; q[2] = (r[0][2] + r[2][0]) / s;
  } else if (r[1][1] > r[2][2]) {
    float s = std::sqrt(1 + r[1][1] - r[0][0] - r[2][2]) * 2;
    q[3] = (r[0][2] - r[2][0]) / s; q[0] = (r[0][1] + r[1][0]) / s; q[1] = 0.25f * s; q[2] = (r[1][2] + r[2][1]) / s;
  } else {
    float s = std::sqrt(1 + r[2][2] - r[0][0] - r[1][1]) * 2;
    q[3] = (r[1][0] - r[0][1]) / s; q[0] = (r[0][2] + r[2][0]) / s; q[1] = (r[1][2] + r[2][1]) / s; q[2] = 0.25f * s;
  }
  for (int i = 0; i < 4; ++i) t.rotation[i] = q[i];
  return t;
}

bool invert(const Mat4& mat, Mat4* out) {
  const float* m = mat.m;
  float inv[16];
  inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
  inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
  inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
  inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
  inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
  inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
  inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
  inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
  inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
  inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
  inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
  inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
  inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
  inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
  inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
  inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
  const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
  if (std::fabs(det) < 1e-30f) return false;
  const float id = 1.f / det;
  for (int i = 0; i < 16; ++i) out->m[i] = inv[i] * id;
  return true;
}

Mat4 affine_inverse(const Mat4& m) {
  const float a = m.at(0, 0), b = m.at(0, 1), c = m.at(0, 2);
  const float d = m.at(1, 0), e = m.at(1, 1), f = m.at(1, 2);
  const float g = m.at(2, 0), h = m.at(2, 1), i = m.at(2, 2);
  const float A = e * i - f * h, B = f * g - d * i, C = d * h - e * g;
  float det = a * A + b * B + c * C;
  Mat4 r;
  if (std::fabs(det) < 1e-20f) return r;  // singular: identity rather than NaNs
  const float id = 1.f / det;
  r.at(0, 0) = A * id;               r.at(0, 1) = (c * h - b * i) * id; r.at(0, 2) = (b * f - c * e) * id;
  r.at(1, 0) = B * id;               r.at(1, 1) = (a * i - c * g) * id; r.at(1, 2) = (c * d - a * f) * id;
  r.at(2, 0) = C * id;               r.at(2, 1) = (b * g - a * h) * id; r.at(2, 2) = (a * e - b * d) * id;
  for (int row = 0; row < 3; ++row)
    r.at(row, 3) = -(r.at(row, 0) * m.at(0, 3) + r.at(row, 1) * m.at(1, 3) + r.at(row, 2) * m.at(2, 3));
  return r;
}

Mat4 perspective(float fov_y, float aspect, float n, float f) {
  Mat4 r;
  for (float& v : r.m) v = 0;
  const float t = 1.f / std::tan(fov_y * 0.5f);
  r.at(0, 0) = t / aspect;
  r.at(1, 1) = t;
  r.at(2, 2) = f / (n - f);          // depth 0 at near, 1 at far, looking down -Z
  r.at(2, 3) = (n * f) / (n - f);
  r.at(3, 2) = -1;
  return r;
}

Mat4 orthographic(float height, float aspect, float n, float f) {
  Mat4 r;
  for (float& v : r.m) v = 0;
  r.at(0, 0) = 2.f / (height * aspect);
  r.at(1, 1) = 2.f / height;
  r.at(2, 2) = 1.f / (n - f);
  r.at(2, 3) = n / (n - f);
  r.at(3, 3) = 1;
  return r;
}

Mat4 projection_matrix(const Camera& c, float aspect) {
  return c.projection == uint32_t(Projection::Orthographic) ? orthographic(c.ortho_height, aspect, c.near_plane, c.far_plane)
                                                            : perspective(c.fov_y, aspect, c.near_plane, c.far_plane);
}

PropagateStats propagate_transforms(World& world, JobSystem* jobs) {
  PropagateStats st;
  // Structural changes first (outside iteration): make sure every transformed entity has a WorldMatrix.
  std::vector<Entity> missing;
  const ComponentId wm_id = world.component<WorldMatrix>();
  world.each<Transform>([&](Entity e, Transform&) {
    if (!world.has_raw(e, wm_id)) missing.push_back(e);
  });
  for (Entity e : missing) world.add(e, WorldMatrix{});

  struct Item { Entity e; Transform* t; WorldMatrix* w; int parent = -1; int depth = 0; };
  std::vector<Item> items;
  uint32_t max_index = 0;
  world.each<Transform, WorldMatrix>([&](Entity e, Transform& t, WorldMatrix& w) {
    items.push_back({e, &t, &w});
    max_index = std::max(max_index, e.index);
  });
  st.entities = items.size();
  if (items.empty()) return st;

  std::vector<int> slot(size_t(max_index) + 1, -1);
  for (size_t i = 0; i < items.size(); ++i) slot[items[i].e.index] = int(i);
  const ComponentId parent_id = world.component<Parent>();
  for (size_t i = 0; i < items.size(); ++i) {
    if (!world.has_raw(items[i].e, parent_id)) continue;
    Entity p = static_cast<Parent*>(world.get_raw(items[i].e, parent_id))->entity;
    int s = (p.valid() && p.index <= max_index) ? slot[p.index] : -1;
    if (s < 0 || items[size_t(s)].e != p) { ++st.orphans; continue; }
    items[i].parent = s;
  }

  // Depth by walking up; a walk that revisits a node on its own path found a cycle: cut that link.
  enum : uint8_t { Unseen, Walking, Done };
  std::vector<uint8_t> state(items.size(), Unseen);
  std::vector<int> path;
  for (size_t i = 0; i < items.size(); ++i) {
    if (state[i] == Done) continue;
    path.clear();
    int cur = int(i);
    while (cur >= 0 && state[size_t(cur)] == Unseen) {
      state[size_t(cur)] = Walking;
      path.push_back(cur);
      cur = items[size_t(cur)].parent;
    }
    if (cur >= 0 && state[size_t(cur)] == Walking) {  // cycle: `cur` is on the current path
      // cut the link that closes the loop (the last node on the path points back at cur)
      items[size_t(path.back())].parent = -1;
      ++st.cycles;
      cur = -1;
    }
    int d = cur >= 0 ? items[size_t(cur)].depth + 1 : 0;
    for (size_t k = path.size(); k-- > 0;) {
      items[size_t(path[k])].depth = d++;
      state[size_t(path[k])] = Done;
    }
  }
  // (a cut changes the depth of nodes assigned above only through the path order, which is already consistent)

  size_t max_depth = 0;
  for (auto& it : items) max_depth = std::max(max_depth, size_t(it.depth));
  st.max_depth = max_depth;
  std::vector<std::vector<int>> levels(max_depth + 1);
  for (size_t i = 0; i < items.size(); ++i) levels[size_t(items[i].depth)].push_back(int(i));
  st.roots = levels[0].size();

  for (auto& level : levels) {
    auto work = [&](size_t b, size_t e) {
      for (size_t k = b; k < e; ++k) {
        Item& it = items[size_t(level[k])];
        Mat4 local = compose(*it.t);
        it.w->m = it.parent >= 0 ? items[size_t(it.parent)].w->m * local : local;
      }
    };
    if (jobs && level.size() >= 256) jobs->parallel_for(level.size(), 128, work);
    else work(0, level.size());
  }
  return st;
}

CoreComponents register_core_components(World& world, SceneSchema& schema) {
  CoreComponents c{};
  c.transform = schema.add<Transform>(world, "Transform",
                                      {{"position", FieldType::F32, offsetof(Transform, position), 3},
                                       {"rotation", FieldType::F32, offsetof(Transform, rotation), 4},
                                       {"scale", FieldType::F32, offsetof(Transform, scale), 3}});
  c.parent = schema.add<Parent>(world, "Parent", {{"entity", FieldType::Entity, 0}});
  c.world_matrix = world.component<WorldMatrix>();
  c.camera = schema.add<Camera>(world, "Camera",
                                {{"projection", FieldType::U32, offsetof(Camera, projection)},
                                 {"fov_y", FieldType::F32, offsetof(Camera, fov_y)},
                                 {"ortho_height", FieldType::F32, offsetof(Camera, ortho_height)},
                                 {"near_plane", FieldType::F32, offsetof(Camera, near_plane)},
                                 {"far_plane", FieldType::F32, offsetof(Camera, far_plane)}});
  c.mesh_renderer = schema.add<MeshRenderer>(world, "MeshRenderer",
                                             {{"mesh", FieldType::U32, offsetof(MeshRenderer, mesh)},
                                              {"material", FieldType::U32, offsetof(MeshRenderer, material)}});
  schema.add<SkinRef>(world, "SkinRef", {{"skin", FieldType::U32, offsetof(SkinRef, skin)}});  // (not part of the C ABI's IgnisCore)
  schema.add<MorphWeights>(world, "MorphWeights", {{"w", FieldType::F32, offsetof(MorphWeights, w), kMaxMorphTargets}, {"count", FieldType::U32, offsetof(MorphWeights, count)}});
  c.name = schema.add<Name>(world, "Name", {{"text", FieldType::String, offsetof(Name, text), uint32_t(sizeof(Name::text))}});
  c.light = schema.add<Light>(world, "Light",
                              {{"type", FieldType::U32, offsetof(Light, type)},
                               {"color", FieldType::F32, offsetof(Light, color), 3},
                               {"intensity", FieldType::F32, offsetof(Light, intensity)},
                               {"range", FieldType::F32, offsetof(Light, range)},
                               {"inner_cone", FieldType::F32, offsetof(Light, inner_cone)},
                               {"outer_cone", FieldType::F32, offsetof(Light, outer_cone)},
                               {"cast_shadows", FieldType::U32, offsetof(Light, cast_shadows)}});
  schema.add<RigidBody>(world, "RigidBody",
                        {{"type", FieldType::U32, offsetof(RigidBody, type)},
                         {"mass", FieldType::F32, offsetof(RigidBody, mass)},
                         {"restitution", FieldType::F32, offsetof(RigidBody, restitution)},
                         {"friction", FieldType::F32, offsetof(RigidBody, friction)},
                         {"linear_damping", FieldType::F32, offsetof(RigidBody, linear_damping)},
                         {"angular_damping", FieldType::F32, offsetof(RigidBody, angular_damping)},
                         {"rolling_resistance", FieldType::F32, offsetof(RigidBody, rolling_resistance)},
                         {"linear_velocity", FieldType::F32, offsetof(RigidBody, linear_velocity), 3},
                         {"angular_velocity", FieldType::F32, offsetof(RigidBody, angular_velocity), 3},
                         {"keep_awake", FieldType::U32, offsetof(RigidBody, keep_awake)},
                         {"ccd", FieldType::U32, offsetof(RigidBody, ccd)},
                         {"sleeping", FieldType::U32, offsetof(RigidBody, sleeping)},
                         {"sleep_time", FieldType::F32, offsetof(RigidBody, sleep_time)}});
  schema.add<Joint>(world, "Joint",
                    {{"type", FieldType::U32, offsetof(Joint, type)},
                     {"a", FieldType::Entity, offsetof(Joint, a)},
                     {"b", FieldType::Entity, offsetof(Joint, b)},
                     {"anchor_a", FieldType::F32, offsetof(Joint, anchor_a), 3},
                     {"anchor_b", FieldType::F32, offsetof(Joint, anchor_b), 3},
                     {"axis_a", FieldType::F32, offsetof(Joint, axis_a), 3},
                     {"axis_b", FieldType::F32, offsetof(Joint, axis_b), 3},
                     {"limit_min", FieldType::F32, offsetof(Joint, limit_min)},
                     {"limit_max", FieldType::F32, offsetof(Joint, limit_max)},
                     {"motor_speed", FieldType::F32, offsetof(Joint, motor_speed)},
                     {"motor_torque", FieldType::F32, offsetof(Joint, motor_torque)},
                     {"rest_length", FieldType::F32, offsetof(Joint, rest_length)},
                     {"frequency", FieldType::F32, offsetof(Joint, frequency)},
                     {"damping_ratio", FieldType::F32, offsetof(Joint, damping_ratio)},
                     {"break_force", FieldType::F32, offsetof(Joint, break_force)},
                     {"collide_connected", FieldType::U32, offsetof(Joint, collide_connected)},
                     {"ready", FieldType::U32, offsetof(Joint, ready)},
                     {"ref_b", FieldType::F32, offsetof(Joint, ref_b), 3},
                     {"ref_rot", FieldType::F32, offsetof(Joint, ref_rot), 4}});
  schema.add<Collider>(world, "Collider",
                       {{"shape", FieldType::U32, offsetof(Collider, shape)},
                        {"size", FieldType::F32, offsetof(Collider, size), 3},
                        {"offset", FieldType::F32, offsetof(Collider, offset), 3},
                        {"mesh", FieldType::U32, offsetof(Collider, mesh)},
                        {"layer", FieldType::U32, offsetof(Collider, layer)},
                        {"mask", FieldType::U32, offsetof(Collider, mask)},
                        {"trigger", FieldType::U32, offsetof(Collider, trigger)}});
  schema.add<MeshCollider>(world, "MeshCollider",
                           {{"kind", FieldType::U32, offsetof(MeshCollider, kind)},
                            {"mesh", FieldType::U32, offsetof(MeshCollider, mesh)},
                            {"max_hulls", FieldType::U32, offsetof(MeshCollider, max_hulls)},
                            {"layer", FieldType::U32, offsetof(MeshCollider, layer)},
                            {"mask", FieldType::U32, offsetof(MeshCollider, mask)},
                            {"trigger", FieldType::U32, offsetof(MeshCollider, trigger)}});
  register_character_components(world, schema);
  schema.add<ScriptGraph>(world, "ScriptGraph",
                          {{"file", FieldType::String, offsetof(ScriptGraph, file), uint32_t(sizeof(ScriptGraph::file))},
                           {"enabled", FieldType::U32, offsetof(ScriptGraph, enabled)},
                           {"seed", FieldType::U32, offsetof(ScriptGraph, seed)},
                           {"status", FieldType::U32, offsetof(ScriptGraph, status)}});
  schema.add<GiVolume>(world, "GiVolume",
                       {{"size", FieldType::F32, offsetof(GiVolume, size), 3},
                        {"spacing", FieldType::F32, offsetof(GiVolume, spacing)},
                        {"rays", FieldType::U32, offsetof(GiVolume, rays)},
                        {"probes_per_frame", FieldType::U32, offsetof(GiVolume, probes_per_frame)},
                        {"intensity", FieldType::F32, offsetof(GiVolume, intensity)},
                        {"hysteresis", FieldType::F32, offsetof(GiVolume, hysteresis)},
                        {"enabled", FieldType::U32, offsetof(GiVolume, enabled)},
                        {"cascades", FieldType::U32, offsetof(GiVolume, cascades)},
                        {"follow_camera", FieldType::U32, offsetof(GiVolume, follow_camera)},
                        {"relocate", FieldType::U32, offsetof(GiVolume, relocate)},
                        {"budget_ms", FieldType::F32, offsetof(GiVolume, budget_ms)},
                        {"reflections", FieldType::U32, offsetof(GiVolume, reflections)}});
  return c;
}

}  // namespace ignis
