// Core scene components and the transform-propagation system.
//
//   Transform    local TRS (translation, rotation quaternion xyzw, non-uniform scale); the thing you edit.
//   Parent       hierarchy link. Absent => root. Children are found by scanning Parent, so there is no child list to
//                keep in sync; reparenting is a single component write.
//   WorldMatrix  column-major world transform, written by propagate_transforms(); never edit it by hand.
//   Camera       projection parameters (aspect comes from the render target at view time).
//   MeshRenderer indices into the application's mesh/material tables (see asset/instantiate.h for glTF).
//
// Conventions: right-handed, +Y up, cameras look down -Z, matrices are column-major (m[col*4+row]), clip depth is
// [0,1] with Y up in NDC (a Vulkan backend flips Y in its viewport; D3D12 needs no flip).
#pragma once
#include <cmath>
#include <cstdint>

#include "core/ecs.h"
#include "scene/scene.h"

namespace ignis {

struct Mat4 {
  float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  float& at(int row, int col) { return m[col * 4 + row]; }
  float at(int row, int col) const { return m[col * 4 + row]; }
};
Mat4 operator*(const Mat4& a, const Mat4& b);

struct Transform {
  float position[3] = {0, 0, 0};
  float rotation[4] = {0, 0, 0, 1};  // quaternion xyzw; normalized when composed
  float scale[3] = {1, 1, 1};
};

// Display name shown by tools; fixed capacity (63 characters + NUL).
struct Name {
  char text[64] = {};
};

struct Parent {
  Entity entity;
};

struct WorldMatrix {
  Mat4 m;
};

enum class Projection : uint32_t { Perspective = 0, Orthographic = 1 };

struct Camera {
  uint32_t projection = uint32_t(Projection::Perspective);
  float fov_y = 1.0471976f;      // radians (perspective)
  float ortho_height = 10.f;     // world units visible vertically (orthographic)
  float near_plane = 0.1f;
  float far_plane = 1000.f;
};

constexpr uint32_t kNoAsset = ~0u;
struct MeshRenderer {
  uint32_t mesh = kNoAsset;
  uint32_t material = kNoAsset;  // kNoAsset: use each primitive's own material
};

// Tag: the entity's meshes are not drawn (the editor's outliner eye toggle; never saved).
struct EditorHidden {
  uint8_t unused = 0;
};

// Marks a skinned mesh entity: which SkinInstance (SceneAssets::skins) poses it. The entity's own transform is ignored for
// skinned submeshes (glTF semantics: the joints' world matrices place the vertices).
struct SkinRef {
  uint32_t skin = kNoAsset;
};

// Morph target weights of a mesh entity (glTF morph targets / blend shapes): the rendered vertices are the mesh's base vertices plus
// sum(w[i] * delta[i]). `count` is how many entries are meaningful (the mesh's target count, capped at kMaxMorphTargets). Weights are
// not limited to 0..1. Animated by glTF "weights" channels; instantiate() gives such an entity its own copy of the mesh, so entities
// that share a glTF mesh can be posed independently. See update_morphs() (render/scene_assets.h).
constexpr uint32_t kMaxMorphTargets = 32;
struct MorphWeights {
  float w[kMaxMorphTargets] = {};
  uint32_t count = 0;
};

// Punctual light. Position and direction come from the entity's world matrix (it shines along its -Z axis, like cameras).
// Colour is linear RGB. Intensity: directional = irradiance multiplier (about 3 is bright daylight in this engine's
// exposure); point/spot = intensity, irradiance falls off as intensity / distance^2. `range` (0 = unlimited) fades the
// light smoothly to zero at that distance. Cone angles are half-angles in radians (spot only).
enum class LightType : uint32_t { Directional = 0, Point = 1, Spot = 2 };
struct Light {
  uint32_t type = uint32_t(LightType::Directional);
  float color[3] = {1.f, 1.f, 1.f};
  float intensity = 3.f;
  float range = 0.f;
  float inner_cone = 0.35f;
  float outer_cone = 0.6f;
  uint32_t cast_shadows = 1;  // honoured for the first shadow-casting directional light
};

// Euler angles in radians, applied as yaw (Y), then pitch (X), then roll (Z): q = qy * qx * qz. Round-trips for
// pitch within +-90 degrees; at the poles roll absorbs the ambiguity.
void euler_to_quat(const float euler[3] /* x=pitch, y=yaw, z=roll */, float quat[4]);
void quat_to_euler(const float quat[4], float euler[3]);

Mat4 compose(const Transform& t);                       // T * R * S
Transform decompose(const Mat4& m);                     // TRS part; shear is discarded, negative determinant flips scale.x
bool invert(const Mat4& m, Mat4* out);                  // general 4x4 inverse; false (out untouched) if singular
Mat4 affine_inverse(const Mat4& m);                     // for the view matrix; assumes the last row is (0,0,0,1)
Mat4 perspective(float fov_y, float aspect, float near_plane, float far_plane);
Mat4 orthographic(float height, float aspect, float near_plane, float far_plane);
Mat4 projection_matrix(const Camera& c, float aspect);
inline Mat4 view_matrix(const WorldMatrix& camera_world) { return affine_inverse(camera_world.m); }

struct PropagateStats {
  size_t entities = 0;   // entities with a Transform
  size_t roots = 0;
  size_t orphans = 0;    // Parent points at a dead entity or one without a Transform: treated as a root
  size_t cycles = 0;     // parent cycles broken (one link per cycle is ignored so its entities still get a matrix)
  size_t max_depth = 0;
};

// Recomputes WorldMatrix for every entity with a Transform (adding the component where missing). Parents may appear in
// any order. Work is split per hierarchy depth across `jobs` when given. Must not run during each()/each_parallel().
PropagateStats propagate_transforms(World& world, JobSystem* jobs = nullptr);

// Registers Transform/Parent/WorldMatrix/Camera/MeshRenderer in `world` and gives them scene schemas ("Transform",
// "Parent", "Camera", "MeshRenderer", "Light", "Name"). WorldMatrix is derived data, so it is registered without a schema and saving a
// world needs SaveOptions::allow_unschematized (or call strip_derived first).
struct CoreComponents {
  ComponentId transform, parent, world_matrix, camera, mesh_renderer, name, light;
};
CoreComponents register_core_components(World& world, SceneSchema& schema);

}  // namespace ignis
