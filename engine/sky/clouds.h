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
// The cloud type (`Clouds::type`, 0 stratus .. 3 cumulonimbus, fractions blend; cloud_type_params()) sets how high the cloud rises over a point:
//   top = top_min + top_shape * shape        (in deck thicknesses; cumulus: top = shape, domes taller where the cloud is denser)
// and the volume fills the deck from its base to `top`. A tileable 3D noise (cloud_detail_noise(): Perlin-Worley and Worley, 32^3 in a 2D
// atlas) erodes it into billows (`billow` of the type) and frays the edges (`detail`); cumulonimbus also spread out under the top (`anvil`).
// Extinction is up to density * kCloudSigma per metre. Shadows and the sun's dimming (cloud_transmittance()) use the column: top * shape-fade.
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
  float type = 2.f;             // CloudType, fractions blend: 0 stratus, 1 stratocumulus, 2 cumulus, 3 cumulonimbus (a Weather sets it)
  uint32_t resolution = 0;      // CloudResolution: 0 full, 1 half, 2 quarter (the clouds are drawn at that size and scaled up)
  uint32_t temporal = 0;        // 1: blend each frame's clouds with the last ones (smooth, fewer samples needed; trails a little when the view turns fast)
};
enum class CloudResolution : uint32_t { Full = 0, Half = 1, Quarter = 2 };
enum class CloudType : uint32_t { Stratus = 0, Stratocumulus = 1, Cumulus = 2, Cumulonimbus = 3 };
// What a type does to the volume (also in the shaders' cloudType()): the top of the cloud over a point is top_min + top_shape * shape
// (in deck thicknesses), `billow` how deeply the 3D noise carves it, `anvil` how much it spreads out under the top.
struct CloudTypeParams { float top_min, top_shape, billow, anvil; };
CloudTypeParams cloud_type_params(float type);   // type clamped to 0..3, rows blended linearly
struct CloudComponents { ComponentId clouds; };
CloudComponents register_cloud_components(World& world, SceneSchema& schema);

inline constexpr float kCloudTileMetres = 12000.f;   // the pattern's period at scale 1
inline constexpr float kCloudSigma = 0.03f;          // extinction per metre at density 1 and full shape
inline constexpr float kCloudShadowLod = 2.f;        // mip level the shadows (and the sun dimming) read: soft edges
inline constexpr uint64_t kCloudNoiseId = 0xC10D0001ull;

// 128 x 128 RGBA8 (not sRGB) with mips, tileable. r: the shape (gradient + cellular noise, equalised); g: cellular; b, a: detail. Built once.
const TextureData& cloud_noise();
// Tileable 3D noise, kCloud3DSize^3 RGBA8, its z slices laid out in a kCloud3DCols x kCloud3DRows atlas, each slice with a one-texel border
// copied from the opposite edge so bilinear lookups wrap (read mip 0 only). r: Perlin-Worley (billows); g, b: Worley fBm (4 and 8 cells
// per tile); a: Perlin fBm. Uploaded with cloud_noise(), under the same id.
inline constexpr uint32_t kCloud3DSize = 32, kCloud3DCols = 8, kCloud3DRows = 4;
inline constexpr uint32_t kCloud3DSlice = kCloud3DSize + 2;   // with the border
inline constexpr float kCloud3DTiles = 12.f;                  // the 3D noise repeats this many times across the 2D pattern's tile
const TextureData& cloud_detail_noise();
// The 3D noise at p (in units of its period, wrapping), trilinear, as the shaders' cloud3D(); rgba 0..1.
void cloud_detail_sample(const float p[3], float out[4]);

// A sanitised copy of the component plus the drift, as the shaders use it.
struct CloudParams {
  CloudMode mode = CloudMode::Off;
  float coverage = 0.f, sigma = 0.f, base = 1500.f, thickness = 1200.f, inv_tile = 1.f / kCloudTileMetres, detail = 0.f, shadow = 0.f;
  uint32_t quality = 2;   // 0..3
  float type = 2.f;       // 0..3
  uint32_t resolution = 0;   // 0..2
  bool temporal = false;
  float offset[2] = {0.f, 0.f};   // metres the pattern has drifted
};
CloudParams cloud_params_from(const Clouds& c, const float offset[2]);

// The shape (0..1) at (x, z) reading mip `lod` (integer levels), as the shaders compute it.
float cloud_shape(const CloudParams& p, float x, float z, int lod = 0);
// How much of the deck's thickness the cloud fills over a point of shape `shape` (0..1): the column shadows and the sun's dimming use.
float cloud_column(const CloudParams& p, float shape);
// Transmittance of the deck for light arriving along -to_light at point p (to_light unit, towards the light), as the shaders' shadows.
float cloud_transmittance(const CloudParams& p, const float pos[3], const float to_light[3]);
// What the deck does to the sky's light at pos (the ambient light on the ground): `cover` 0..1, the share of the sky's light (cosine-weighted
// over the upper half of the sky) the clouds hide; `through` how much of the light on the clouds reaches their bases (their brightness seen from
// below, per unit of that light; ~0.15 thin .. ~0.01 under a thick storm deck). Both 0 without clouds. The shaders blend the ambient light from
// above towards the cloud bases by `cover`, and use `through` for the bases' brightness (also in reflections).
void cloud_sky_cover(const CloudParams& p, const float pos[3], float* cover, float* through);

}  // namespace ignis::sky
