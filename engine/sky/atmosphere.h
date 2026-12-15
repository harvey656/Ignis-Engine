// Lumina's physical atmosphere: Rayleigh + Mie scattering and ozone absorption over a spherical planet, after Hillaire, "A Scalable and
// Production Ready Sky and Atmosphere Rendering Technique" (EGSR 2020). This is the CPU model: it builds the transmittance and
// multiple-scattering tables (the GPU uses the same layout), and raymarches sky radiance, which drives the sun's colour at the ground,
// the ambient light (spherical harmonics) and the tests the GPU sky is checked against.
//
// Units: distances in km, coefficients per km. Radiance is relative to `illuminance`: an illuminance of 3 (this engine's bright sun) gives
// a noon sky of roughly 0.05..0.1 per steradian, so sun and sky stay in the proportions they have outdoors.
#pragma once
#include <cstdint>
#include <vector>

namespace ignis::sky {

struct AtmosphereParams {
  float bottom_radius = 6360.f, top_radius = 6460.f;
  float rayleigh_scattering[3] = {5.802e-3f, 13.558e-3f, 33.1e-3f};
  float rayleigh_scale_height = 8.f;
  float mie_scattering = 3.996e-3f, mie_absorption = 0.444e-3f;
  float mie_scale_height = 1.2f;
  float mie_g = 0.8f;
  float ozone_absorption[3] = {0.650e-3f, 1.881e-3f, 0.085e-3f};
  float ozone_center = 25.f, ozone_width = 15.f;  // tent profile: full at the centre, zero at centre +- width
  float ground_albedo[3] = {0.3f, 0.3f, 0.3f};
  bool operator==(const AtmosphereParams&) const = default;
};

struct Medium {
  float rayleigh[3], mie, extinction[3];
};
Medium medium_at(const AtmosphereParams& a, float height_km);

// Distance along a ray from radius r with cosine mu (to the zenith) to the top of the atmosphere / the ground (< 0: missed).
float distance_to_top(const AtmosphereParams& a, float r, float mu);
float distance_to_ground(const AtmosphereParams& a, float r, float mu);

float rayleigh_phase(float cos_theta);
float mie_phase(float cos_theta, float g);  // Cornette-Shanks

// Lookup tables. The texel layouts match the shaders: transmittance (u: mu, v: r) after Bruneton's mapping, multiple scattering
// (u: cos sun zenith from -1 to 1, v: height from the ground to the top).
struct AtmosphereLuts {
  static constexpr uint32_t kTransW = 256, kTransH = 64, kMsSize = 32;
  std::vector<float> transmittance;  // kTransW * kTransH * 3, rows bottom (ground) .. top
  std::vector<float> multiscatter;   // kMsSize * kMsSize * 3
  AtmosphereParams params;
  bool valid() const { return !transmittance.empty(); }
};
void build_luts(const AtmosphereParams& a, AtmosphereLuts* out);
void lut_transmittance_uv(const AtmosphereParams& a, float r, float mu, float* u, float* v);
void sample_transmittance(const AtmosphereLuts& l, float r, float mu, float out[3]);   // to the top of the atmosphere
void sample_multiscatter(const AtmosphereLuts& l, float r, float mu_sun, float out[3]);
// Brute-force transmittance (numeric integration), for the tests.
void transmittance_reference(const AtmosphereParams& a, float r, float mu, float out[3]);

struct SkyLight {
  float dir[3] = {0, 1, 0};        // towards the light (unit)
  float illuminance[3] = {3, 3, 3}; // above the atmosphere
};

// Radiance seen from `height_km` above the ground along `view` (unit), scattered from up to two lights (sun and moon), out to
// `max_km` (the top of the atmosphere / the ground when that is nearer). `transmittance` (optional) receives what reaches the eye from
// behind the segment. The ground's own reflection is added when the ray hits it and `include_ground` is set. Sun / moon discs are not.
void sky_radiance(const AtmosphereLuts& l, float height_km, const float view[3], const SkyLight* lights, uint32_t light_count, float max_km,
                  bool include_ground, float out[3], float transmittance[3] = nullptr, uint32_t steps = 32);

// In-scattered radiance per km (S) and extinction (ext) at `p` (km, relative to the planet's centre) for light seen along `view`.
void inscatter_point(const AtmosphereLuts& l, const float p[3], const float view[3], const SkyLight* lights, uint32_t light_count, float S[3], float ext[3]);

// Light from `light` that reaches a point `height_km` up (sun colour at the ground): illuminance * transmittance, zero below the horizon.
void light_at(const AtmosphereLuts& l, float height_km, const SkyLight& light, float out[3]);

// Irradiance / pi from the whole sky (and the lit ground below the horizon) as 9 RGB spherical-harmonic coefficients, in the layout
// EnvironmentMap::sh uses (sh[3i + c], basis render/env_map.h sh_basis, cosine lobe applied). `res` = directions along the elevation.
void sky_ambient_sh(const AtmosphereLuts& l, float height_km, const SkyLight* lights, uint32_t light_count, float out_sh[27], uint32_t res = 16);

}  // namespace ignis::sky
