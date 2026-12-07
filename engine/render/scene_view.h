// Turns a World into what a renderer draws: camera matrices + a culled, sorted draw list, and the per-draw constants
// block both backends feed to their shaders (so GLSL and HLSL read identical data).
#pragma once
#include <functional>
#include <vector>

#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/transform.h"

namespace ignis {

struct DrawItem {
  uint32_t mesh = 0, submesh = 0, material = 0;
  Mat4 model;
  float view_depth = 0;  // distance along the camera's forward axis (for sorting)
};

struct DrawList {
  Mat4 view, proj, view_proj;
  float camera_position[3] = {0, 0, 0};
  bool has_camera = false;
  std::vector<DrawItem> opaque;  // opaque + alpha-masked, grouped by material then front-to-back
  std::vector<DrawItem> blend;   // alpha-blended, back-to-front
  size_t culled = 0;             // submeshes rejected by frustum culling
};

// An explicit camera (the editor's viewport camera is not an entity).
struct ViewSpec {
  Mat4 view, proj;
  float position[3] = {0, 0, 0};
};
// Builds a ViewSpec from a Camera entity (needs Camera + WorldMatrix); returns false if it is not a usable camera.
bool view_from_camera(World& world, Entity camera, float aspect, ViewSpec* out);

DrawList build_draw_list(World& world, const SceneAssets& assets, const ViewSpec& view);

// Entities need a WorldMatrix (run propagate_transforms first). `camera` must have Camera + WorldMatrix; if it is not
// valid or lacks them, has_camera is false and the lists are empty. A MeshRenderer whose material is not kNoAsset
// overrides every submesh's own material. Out-of-range mesh/material indices are skipped.
DrawList build_draw_list(World& world, const SceneAssets& assets, Entity camera, float aspect);

// Procedural environment: a three-colour sky gradient used for ambient diffuse and glossy reflections (no textures).
struct Environment {
  float sky_top[3] = {0.20f, 0.34f, 0.62f};
  float sky_horizon[3] = {0.62f, 0.68f, 0.76f};
  float ground[3] = {0.16f, 0.14f, 0.12f};
  float intensity = 1.f;
  bool implicit_sun = true;  // a scene without lights gets a default directional light so it is not black
};

struct SceneRenderOptions {
  float clear_color[3] = {0.05f, 0.07f, 0.12f};
  bool draw_scene = true;  // false: only clear (no usable camera)
  Environment env;
  bool shadows = true;
};

struct SceneRenderStats {
  uint32_t draws = 0;
  uint32_t culled = 0;
  uint32_t opaque = 0, blend = 0;
  uint32_t lights = 0;
  bool shadow = false;  // a shadow map was rendered
};

// ---- GPU data shared by both backends ------------------------------------------------------------------------------------
// Per-draw block, 96 bytes: pushed as Vulkan push constants / D3D12 root constants.
struct DrawConstants {
  float model[12];   // world matrix as 4 columns of xyz: world = c0*x + c1*y + c2*z + c3
  float normal[9];   // 3x3 world normal matrix, column-major (x column, y column, z column)
  uint32_t material; // index into the scene block's material table
  uint32_t pad[2];
};
static_assert(sizeof(DrawConstants) == 96);
DrawConstants make_draw_constants(const DrawItem& item, uint32_t material);

// Per-frame "scene block": an array of float4 (read as a storage buffer on Vulkan, a root SRV on D3D12) with this layout.
// Indices are in float4 units. Integers are stored as raw bits in the float lanes.
namespace sceneblock {
constexpr uint32_t kViewProj = 0;       // 4 float4: column-major clip-from-world
constexpr uint32_t kCamera = 4;         // xyz position
constexpr uint32_t kEnvTop = 5;         // rgb * intensity
constexpr uint32_t kEnvHorizon = 6;
constexpr uint32_t kEnvGround = 7;
constexpr uint32_t kShadowViewProj = 8;  // 4 float4: light clip-from-world (directional shadow)
constexpr uint32_t kCounts = 12;         // uint: light_count, shadow_slot (bindless texture slot, ~0 = none), shadow_light, 0
constexpr uint32_t kShadowParams = 13;   // 1/size, depth bias, normal bias (world units), size
constexpr uint32_t kLights = 14;         // kMaxLights x kLightStride float4
constexpr uint32_t kMaxLights = 16;
constexpr uint32_t kLightStride = 4;     // [0] position.xyz range | [1] direction.xyz (travel) type | [2] colour*intensity | [3] spot scale, spot offset
constexpr uint32_t kMaterials = 80;
constexpr uint32_t kMaterialStride = 5;  // [0] base colour | [1] emissive.rgb normal_scale | [2] metallic roughness cutoff occlusion
                                         // [3] uint tex base, mr, normal, occlusion | [4] uint tex emissive, flags, 0, 0
constexpr uint32_t kFlagAlphaMask = 1u << 0, kFlagUnlit = 1u << 1, kFlagNormalMap = 1u << 2, kFlagWrapShift = 4;  // bits 4..5: WrapMode
constexpr uint32_t kShadowMapSize = 2048;
constexpr uint32_t kMaxBlockMaterials = 12000;
}  // namespace sceneblock

struct SceneLight {
  uint32_t type = 0;  // LightType
  float position[3] = {0, 0, 0}, direction[3] = {0, 0, -1};  // direction = way the light travels
  float radiance[3] = {1, 1, 1};                              // colour * intensity
  float range = 0, spot_scale = 0, spot_offset = 1;
  bool shadow = false;
};
// Lights in the world (at most kMaxLights, brightest-first is not attempted: entity order). Zero lights + env.implicit_sun
// yields one default sun.
std::vector<SceneLight> gather_lights(World& world, const Environment& env, bool want_shadows);

// Orthographic light-space matrix (clip depth [0,1]) covering the shadow casters near the camera. False if no casters.
bool compute_shadow_matrix(World& world, const SceneAssets& assets, const float travel_dir[3], const float camera_pos[3], Mat4* view_proj);
// Every mesh instance that casts a shadow (opaque and alpha-masked materials), unculled.
std::vector<DrawItem> build_shadow_casters(World& world, const SceneAssets& assets);

// Writes the whole scene block. `texture_slot(material, texture_index)` maps a SceneAssets texture index (or -1) to the
// bindless slot the renderer uses for it with that material's wrap mode; it must return a valid white slot for -1.
struct SceneBlockInputs {
  const DrawList* list = nullptr;
  const SceneAssets* assets = nullptr;
  const std::vector<SceneLight>* lights = nullptr;
  const Environment* env = nullptr;
  bool shadow = false;
  Mat4 shadow_view_proj;
  uint32_t shadow_slot = ~0u;
  uint32_t shadow_light = 0;
};
void pack_scene_block(const SceneBlockInputs& in, const std::function<uint32_t(const MaterialData&, int)>& texture_slot, std::vector<float>* out);

}  // namespace ignis
