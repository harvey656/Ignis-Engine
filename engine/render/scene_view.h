// Turns a World into what a renderer draws: camera matrices + a culled, sorted draw list, and the per-draw constants
// block both backends feed to their shaders (so GLSL and HLSL read identical data).
#pragma once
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

struct SceneRenderOptions {
  float clear_color[3] = {0.05f, 0.07f, 0.12f};
  bool draw_scene = true;  // false: only clear (no usable camera)
};

struct SceneRenderStats {
  uint32_t draws = 0;
  uint32_t culled = 0;
  uint32_t opaque = 0, blend = 0;
};

// Per-draw block, 128 bytes: pushed as Vulkan push constants / D3D12 root constants.
enum DrawFlags : uint32_t {
  kDrawAlphaMask = 1u << 0,
  kDrawUnlit = 1u << 1,
  kDrawWrapShift = 4,  // bits 4..5: WrapMode
};
struct DrawConstants {
  float mvp[16];    // column-major
  float color[4];   // base colour factor
  float normal[9];  // 3x3 world normal matrix, column-major (x column, y column, z column)
  uint32_t texture; // bindless texture slot
  uint32_t flags;
  float cutoff;
};
static_assert(sizeof(DrawConstants) == 128);

DrawConstants make_draw_constants(const DrawList& list, const DrawItem& item, const MaterialData& mat, uint32_t texture_slot);

}  // namespace ignis
