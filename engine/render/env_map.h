// Image-based lighting data, built on the CPU once per HDR image: a prefiltered equirectangular radiance chain (mip m is
// convolved with a GGX lobe of roughness m/(mips-1), mip 0 is the sharp image used for the background and mirror
// reflections) and 9 spherical-harmonics coefficients of the cosine-convolved irradiance for diffuse lighting.
//
// Equirect convention: row 0 is up (+Y); u = 0.5 is the -Z direction; u grows towards +X (u = 0.75 is +X).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "render/scene_assets.h"

namespace ignis {

struct EnvironmentMap {
  uint64_t id = 0;       // unique per instance: renderers cache the GPU copy by id
  std::string name;
  TextureData texture;   // RGBA16F mip chain: sizes W, W/2, ... (mips() levels)
  // Irradiance / pi for a unit normal n: sum_i sh[3i..3i+2] * Y_i(n), Y = real SH basis (see sh_basis()).
  float sh[27] = {};
  uint32_t mips() const { return uint32_t(texture.mips.size()); }
};

// `rgb` = width*height*3 linear floats, row 0 = top. Any size >= 4x2 (resampled to at most 1024x512 powers of two).
// Throws std::runtime_error on bad input. Takes ~0.5 s for a 1024x512 result.
std::shared_ptr<EnvironmentMap> make_environment_map(const float* rgb, uint32_t width, uint32_t height, const std::string& name);

// Test / default content: gradient sky with an optional sun disc, as linear floats (width x width/2 x 3).
std::vector<float> make_gradient_equirect(uint32_t width, const float top[3], const float horizon[3], const float ground[3],
                                          const float sun_dir[3] = nullptr, const float sun_radiance[3] = nullptr, float sun_cos = 0.998f);

void dir_to_equirect(const float d[3], float* u, float* v);
void equirect_to_dir(float u, float v, float d[3]);
void sh_basis(const float n[3], float out[9]);  // the 9 real SH functions in the order the shaders use
// Evaluates the irradiance/pi for normal n (rgb out).
void eval_sh_irradiance(const EnvironmentMap& env, const float n[3], float rgb[3]);

uint16_t float_to_half(float f);
float half_to_float(uint16_t h);

}  // namespace ignis
