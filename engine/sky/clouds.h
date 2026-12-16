// Clouds (Lumina / weather part 2): a cloud deck drawn with the physical sky, drifting with the wind, casting shadows and dimming the sun.
//
// Two ways to draw it (`Clouds::mode`): a flat layer (one noise lookup per sky pixel: cheap) or a volume raymarched through the deck
// (shaped, lit and self-shadowed: costs more). Both use the same tileable noise texture (cloud_noise()) and the same shape, so the
// clouds sit in the same places in either mode, and the shadows on the ground and the dimming of the sun match what is drawn.
//
// The shape at a point (x, z) of the deck, identical in the shaders and in cloud_shape():
//   n     = noise(((x, z) + offset) / tile, lod)          bilinear, wrapping; lod = mip level
//   shape = clamp((n.r - (1 - coverage)) / max(coverage, 0.05), 0, 1)
// n.r is equalised (evenly spread over 0..1), so a coverage of c clouds about c of the sky.
// The volume rises from the base to `shape` of the deck's thickness (domes: taller where the cloud is denser), its edges eroded by the detail
// channels. Extinction is shape * density * kCloudSigma per metre.
#pragma once
#include <cstdint>

#include "core/ecs.h"
#include "render/scene_assets.h"
#include "scene/scene.h"

namespace ignis::sky {

enum class CloudMode : uint32_t { Off = 0, Layer = 1, Volume = 2 };

struct Clouds {
  uint32_t mode = 2;            // CloudMode: 0 off, 1 flat layer (cheap), 2 volumetric
  float coverage = 0.45f;       // 0 clear .. 1 overcast
  float density = 1.f;          // multiple of a typical cumulus' extinction
  float altitude = 1500.f;      // base of the deck, metres above the world's y = 0
  float thickness = 1200.f;     // metres
  float scale = 1.f;            // size of the cloud features (1: the pattern repeats every 12 km)
  float detail = 0.5f;          // erosion of the edges (volumetric), 0..1
  float wind_scale = 3.f;       // drift with the scene's Wind, times its speed (winds aloft are stronger)
  float wind_direction = 0.f;   // own drift, degrees like Wind (0 = +X, 90 = +Z), added to the Wind's
  float wind_speed = 0.f;       // m/s
  float shadow = 1.f;           // cloud shadows on the ground, 0..1 (0: the clouds dim the driven light evenly instead)
  uint32_t quality = 2;         // volumetric samples per pixel: 0 low (32), 1 medium (48), 2 high (64), 3 epic (128)
};
struct CloudComponents { ComponentId clouds; };
CloudComponents register_cloud_components(World& world, SceneSchema& schema);

inline constexpr float kCloudTileMetres = 12000.f;   // the pattern's period at scale 1
inline constexpr float kCloudSigma = 0.03f;          // extinction per metre at density 1 and full shape
inline constexpr float kCloudShadowLod = 2.f;        // mip level the shadows (and the sun dimming) read: soft edges
inline constexpr uint64_t kCloudNoiseId = 0xC10D0001ull;

// 128 x 128 RGBA8 (not sRGB) with mips, tileable. r: the shape (gradient + cellular noise, equalised); g: cellular; b, a: detail. Built once.
const TextureData& cloud_noise();

// A sanitised copy of the component plus the drift, as the shaders use it.
struct CloudParams {
  CloudMode mode = CloudMode::Off;
  float coverage = 0.f, sigma = 0.f, base = 1500.f, thickness = 1200.f, inv_tile = 1.f / kCloudTileMetres, detail = 0.f, shadow = 0.f;
  uint32_t quality = 2;   // 0..3
  float offset[2] = {0.f, 0.f};   // metres the pattern has drifted
};
CloudParams cloud_params_from(const Clouds& c, const float offset[2]);

// The shape (0..1) at (x, z) reading mip `lod` (integer levels), as the shaders compute it.
float cloud_shape(const CloudParams& p, float x, float z, int lod = 0);
// Transmittance of the deck for light arriving along -to_light at point p (to_light unit, towards the light), as the shaders' shadows.
float cloud_transmittance(const CloudParams& p, const float pos[3], const float to_light[3]);

}  // namespace ignis::sky
