// Render settings that travel with a scene file: post effects, shadows and the procedural sky.
//
//   "render": { "shadows": true, "shadow_softness": 1.5, "ssao": true, "ssao_radius": 0.6, "ssao_strength": 1,
//               "bloom": true, "bloom_threshold": 1, "bloom_intensity": 0.35, "taa": false, "taa_blend": 0.1,
//               "sky_top": [r,g,b], "sky_horizon": [r,g,b], "ground": [r,g,b], "env_intensity": 1,
//               "implicit_sun": true, "draw_background": false,
//               "exposure": 1, "contrast": 1, "saturation": 1, "vignette": 0, "dof": false, "dof_focus": 10, "dof_range": 2, "dof_blur": 8 }
//
// The block is optional at the top level of a scene document. Missing keys keep the value already in the struct (so a
// file can override just a few settings); unknown keys and wrongly typed values throw SceneError. The field order and
// types mirror IgnisRenderSettings (include/ignis/script.h) exactly: the ABI copies between them.
#pragma once
#include <cstddef>
#include <cstdint>

#include "scene/json.h"

namespace ignis {

// Mirrors IgnisPostSettings (it follows the IgnisRenderSettings part in RenderSettings, which the ABI copies separately).
struct PostSettings {
  float exposure = 1.f, contrast = 1.f, saturation = 1.f, vignette = 0.f;
  uint32_t dof = 0;
  float dof_focus = 10.f, dof_range = 2.f, dof_blur = 8.f;
};

struct RenderSettings {
  uint32_t shadows = 1;
  float shadow_softness = 0.f;
  uint32_t ssao = 0;
  float ssao_radius = 0.6f, ssao_strength = 1.f;
  uint32_t bloom = 0;
  float bloom_threshold = 1.f, bloom_intensity = 0.35f;
  uint32_t taa = 0;
  float taa_blend = 0.1f;
  float sky_top[3] = {0.30f, 0.45f, 0.75f}, sky_horizon[3] = {0.75f, 0.80f, 0.90f}, ground[3] = {0.25f, 0.25f, 0.27f};
  float env_intensity = 1.f;
  uint32_t implicit_sun = 1;
  uint32_t draw_background = 0;
  PostSettings post;  // after the IgnisRenderSettings part (see kRenderSettingsAbiSize)
};
// The size of the part of RenderSettings that IgnisRenderSettings mirrors.
inline constexpr size_t kRenderSettingsAbiSize = offsetof(RenderSettings, post);

json::Value render_settings_to_json(const RenderSettings& r);
// Applies the keys present in `v` (an object) on top of `r`. Throws SceneError on unknown keys or wrong types.
void render_settings_from_json(const json::Value& v, RenderSettings& r);

}  // namespace ignis
