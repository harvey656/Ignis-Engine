// Turns a World into what a renderer draws: camera matrices + a culled, sorted draw list, and the per-draw constants
// block both backends feed to their shaders (so GLSL and HLSL read identical data).
#pragma once
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "render/env_map.h"
#include "render/scene_assets.h"
#include "scene/transform.h"

namespace ignis {

struct DrawItem {
  uint32_t mesh = 0, submesh = 0, material = 0;
  Mat4 model;
  float view_depth = 0;  // distance along the camera's forward axis (for sorting)
  uint32_t skin_offset = ~0u;  // skinned: first float4 of this entity's joint matrices in SkinPalette::data (~0 = drawn rigid)
  uint32_t lod = 0;            // level of detail to draw (lod_range in render/scene_assets.h); 0 = full detail
  uint64_t key = 0;      // identifies the entity across frames (0 = none); see MotionHistory
  Mat4 prev_model;       // the entity's world matrix on the previous frame (== model when it is new); filled by MotionHistory
};

// Joint matrices of every skin in use this frame, as the vertex stage reads them: per joint 3 float4 = the rows of the 3x4 affine
// matrix  jointWorld * inverseBind  (maps bind-pose positions straight to world space).
struct SkinPalette {
  std::vector<uint32_t> offset;  // per SkinInstance: first float4 of its joints in `data`, or ~0u if no entity uses it
  std::vector<uint32_t> joints;  // per SkinInstance: joint count
  std::vector<float> data;       // this frame
  std::vector<float> prev;       // previous frame, same layout (MotionHistory fills it; equals `data` until then)
};
// Needs WorldMatrix on the joint entities (run propagate_transforms first). Only skins referenced by a SkinRef are computed.
SkinPalette build_skin_palette(World& world, const SceneAssets& assets);

// Material `index` of a frame: the assets' own, or one of the per-frame extra materials (tinted copies made for mesh particles) that follow them.
inline const MaterialData& material_at(const SceneAssets& a, const std::vector<MaterialData>& extra, uint32_t index) {
  return index < a.materials.size() ? a.materials[index] : extra[index - a.materials.size()];
}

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
  float lod_scale = 1.f;   // multiplies every object's screen size before the LOD pick (> 1 keeps detail longer)
  int force_lod = -1;      // >= 0: every submesh draws this LOD (clamped to what it has); for previews and tests
};
// Screen size (bounding-sphere diameter / viewport height) of a mesh drawn with `model` (union of its submeshes' bounds), and the LOD it gets in `view`.
float screen_size(const MeshData& mesh, const Mat4& model, const ViewSpec& view);
uint32_t view_lod(const MeshData& mesh, const SubMesh& sm, float screen, const ViewSpec& view);
// Builds a ViewSpec from a Camera entity (needs Camera + WorldMatrix); returns false if it is not a usable camera.
bool view_from_camera(World& world, Entity camera, float aspect, ViewSpec* out);

DrawList build_draw_list(World& world, const SceneAssets& assets, const ViewSpec& view, const SkinPalette* palette = nullptr);

// The six frustum planes of a view-projection (clip depth [0,1]) as (nx, ny, nz, d), normalised, pointing inwards: a point is inside when dot(n, p) + d >= 0 for all six.
void frustum_planes_normalized(const Mat4& view_proj, float out[6][4]);

struct ParticleFrame;  // render/particle_view.h

// Global wind for vertex sway (materials with wind_strength > 0): four float4 in the scene block. [0] unit horizontal direction x, z, 0, speed (m/s) |
// [1] gust strength (0..1 of the speed), gust speed (rad/s), gust scale (rad/m along the wind), time (s) | [2] turbulence (0..1 of the speed), turbulence scale (rad/m), 0, 0 |
// [3] shelter map: origin x, origin z, cell size (m), base float4 index (uint bits; written by pack_scene_block). [2].zw (uint bits) hold the map size. All zero = still air. The CPU twin of the shader's field is terrain::wind_at (terrain/wind.h).
struct WindFrame {
  float v[16] = {};
  // Shelter map (optional): map_nx * map_nz float2 = horizontal wind (m/s per m/s of free stream) at foliage height, bilinear in the shader.
  std::vector<float> map;
  uint32_t map_nx = 0, map_nz = 0;
};
// Physical sky (Lumina, sky/sky.h): fourteen float4 in the scene block at sceneblock::kSky. With it the background is the sky (sun disc, moon with its phase, stars)
// and lit surfaces fade into the air with distance (aerial perspective). [0] unit direction to the sun, cos of its angular radius | [1] sun disc radiance, flags (uint
// bits; written by pack_scene_block: 1 = sky on) | [2] direction to the moon, cos of its angular radius | [3] moon disc radiance, twinkle clock (s) | [4] sky-view slot, aerial slot (uint
// bits; written by pack_scene_block), km of atmosphere per world metre, aerial table range (km) | [5..7] xyz: star rotation columns (equatorial -> world), [5].w star
// brightness, [6].w the share of the sky's light the clouds hide (ambient), [7].w how bright the cloud bases are per unit of the light on the clouds. The two tables are RGBA16F images: the sky view (kSkyViewW x kSkyViewH; u = azimuth as in an equirect map, v = 0.5 + 0.5 sign(l) sqrt(|l| / (pi / 2)) with l
// the elevation) and the aerial perspective (kAerialSlices slices of kAerialDirs x kAerialDirs side by side; directions as the sky view, slice s at
// range * ((s + 1) / kAerialSlices)^2; rgb in-scattered light, a transmittance).
// Clouds (sky/clouds.h): [8] mode (0 off, 1 layer, 2 volume), coverage, extinction per metre, noise slot (uint bits; written by pack_scene_block) |
// [9] base height (world m), thickness (m), 1 / pattern tile (1/m), shadow strength | [10] drift offset x, z (m), detail erosion, quality (0..3) |
// [11] ambient light on the clouds (rgb), 3D noise slot (uint bits; written by pack_scene_block, ~0u: none) | [12] light reaching the clouds (rgb: the
// sun's or the moon's), cloud type (0..3) | [13] unit direction to that light, haze (dims the stars; 1 normal).
struct SkyFrame {
  static constexpr uint32_t kSkyViewW = 192, kSkyViewH = 108, kAerialDirs = 32, kAerialSlices = 16;
  uint64_t lut_id = 0;                      // changes whenever the tables are rewritten: renderers upload them again
  const TextureData* view_lut = nullptr;    // kSkyViewW x kSkyViewH
  const TextureData* aerial_lut = nullptr;  // kAerialDirs * kAerialSlices x kAerialDirs
  const TextureData* cloud_noise = nullptr; // tileable cloud noise (RGBA8 with mips, wrapping), uploaded once per cloud_noise_id
  const TextureData* cloud_detail = nullptr; // the 3D noise atlas (sky/clouds.h cloud_detail_noise()), uploaded with cloud_noise under its id
  uint64_t cloud_noise_id = 0;
  uint32_t cloud_resolution = 0;   // the clouds' own pass (Clouds.resolution, .temporal): 0 full, 1 half, 2 quarter size;
  bool cloud_temporal = false;     // with temporal, it blends with its last frame. Full size without temporal: the sky pass marches them.
  float light_shafts = 0.f;        // strength of the light shafts post pass (Sky.light_shafts), 0 off
  float v[56] = {};
};

// Adds the frame's mesh particles to the draw list as unkeyed items (frustum culled; one per submesh). Particles whose colour is not white get a tinted
// copy of their material, appended to `extra_materials` (indices follow assets.materials, see material_at); copies are shared between equal colours.
// Call before the list is jittered / sorted for anything else; the blend list is re-sorted back-to-front.
void append_particle_meshes(DrawList* list, const SceneAssets& assets, const ParticleFrame& frame, std::vector<MaterialData>* extra_materials);

// Remembers each entity's world matrix from the previous frame, so the depth pre-pass can write per-pixel motion vectors
// (object motion as well as camera motion). Entities that were not drawn last frame get prev_model == model (no motion).
class MotionHistory {
 public:
  // Fills prev_model for opaque + blend items and (if given) palette->prev, then remembers this frame's matrices and joints.
  void apply(DrawList* list, SkinPalette* palette = nullptr);
  void reset() { prev_.clear(); prev_skin_.clear(); }

 private:
  std::unordered_map<uint64_t, Mat4> prev_;
  std::unordered_map<uint32_t, std::vector<float>> prev_skin_;  // by SkinInstance index
};

// Entities need a WorldMatrix (run propagate_transforms first). `camera` must have Camera + WorldMatrix; if it is not
// valid or lacks them, has_camera is false and the lists are empty. A MeshRenderer whose material is not kNoAsset
// overrides every submesh's own material. Out-of-range mesh/material indices are skipped.
DrawList build_draw_list(World& world, const SceneAssets& assets, Entity camera, float aspect);

// Lighting environment: a three-colour sky gradient, or an HDR image (prefiltered, see render/env_map.h) when `map` is set.
// Both give diffuse irradiance and glossy reflections; `draw_background` also paints them behind the scene.
struct Environment {
  float sky_top[3] = {0.20f, 0.34f, 0.62f};
  float sky_horizon[3] = {0.62f, 0.68f, 0.76f};
  float ground[3] = {0.16f, 0.14f, 0.12f};
  float intensity = 1.f;
  bool implicit_sun = true;  // a scene without lights gets a default directional light so it is not black
  const EnvironmentMap* map = nullptr;  // not owned; must outlive the frame. Overrides the gradient for lighting.
  float rotation = 0.f;                 // radians about +Y (map only)
  bool draw_background = false;         // paint the sky / map instead of the clear colour
  // With implicit_sun: the default light's travel direction and colour * intensity (sun_override_set), e.g. from the physical sky.
  bool sun_override_set = false;
  float sun_override_dir[3] = {0, -1, 0}, sun_override_radiance[3] = {0, 0, 0};
};

struct ParticleFrame;  // render/particle_view.h

inline constexpr float kAutoExposureKey = 0.18f;  // the scene luminance auto exposure maps to exposure 1

// Lumina GI (gi/gi.h, gi/gi_system.h): up to four nested probe volumes (cascades); seven float4 in the scene block at sceneblock::kGi. Surfaces inside them take
// their diffuse ambient light from the probes instead of the sky / environment (the finest level that covers them, blending into the next one near its edge
// and back to the environment beyond the outermost). [0] flags (uint bits; 1 = on, written by pack_scene_block; 2 = rough reflections from the probes; 4 = specular occlusion), levels (uint), irradiance atlas slot, distance
// atlas slot (uint bits; written by pack_scene_block) | [1] probe counts xyz of every level (uint bits), intensity | [2] level 0 spacing xyz (m; level c has 2^c
// times it), sampling bias (x the level's smallest spacing) | [3 + c] level c's first probe position xyz, 0. The atlases are RGBA16F images
// (gi::ProbeVolume), the levels one above the other: irradiance 8 x 8 texels a probe (rgb, a = 0: probe not used, else 2 + relocation offset y / spacing y),
// distance 16 x 16 (r mean, g mean of squares, b / a relocation offset x / z over the spacing); probe (x, y, z) of level c is the tile in column
// x + y * counts.x, row z + c * counts.z.
struct GiFrame {
  uint64_t id = 0;                         // changes whenever the atlases are rewritten: renderers upload them again
  const TextureData* irradiance = nullptr;
  const TextureData* distance = nullptr;
  float v[28] = {};
};

struct SceneRenderOptions {
  float clear_color[3] = {0.05f, 0.07f, 0.12f};
  bool draw_scene = true;  // false: only clear (no usable camera)
  Environment env;
  bool shadows = true;
  // Soft shadows (PCSS): 0 = fixed 3x3 PCF. > 0 widens the penumbra with blocker distance: a directional light's penumbra is
  // softness * 0.1 m per metre between blocker and receiver; a point / spot light gets a radius of softness * 0.5 m.
  float shadow_softness = 0.f;
  // Screen-space ambient occlusion: darkens ambient light in creases (world-space radius in metres, strength 0..1).
  bool ssao = false;
  float ssao_radius = 0.6f, ssao_strength = 1.f;
  // Bloom: bright pixels (HDR luminance above `threshold`) bleed light; `intensity` scales what is added back before tone mapping.
  bool bloom = false;
  float bloom_threshold = 1.f, bloom_intensity = 0.35f;
  // Tone mapping controls (defaults change nothing): exposure scales the light before the ACES curve, contrast / saturation grade after it, vignette darkens the corners (0..1).
  float exposure = 1.f, contrast = 1.f, saturation = 1.f, vignette = 0.f;
  // Auto exposure (eye adaptation): the HDR image is metered on the GPU (centre-weighted log average luminance) and the exposure
  // eases towards the value that brings it to the key (kAutoExposureKey), within [ae_min_ev, ae_max_ev] stops, plus ae_bias stops.
  // Darker scenes are lifted only about half of the way (in stops), so nights stay darker than days. It darkens at `ae_speed` (1/s) and
  // brightens at half that. Multiplies `exposure`. Nothing is read back to the CPU.
  bool auto_exposure = false;
  float ae_min_ev = -4.f, ae_max_ev = 6.f, ae_bias = 0.f, ae_speed = 1.5f;
  // Seconds since the previous frame, for the adaptation; 0: jump straight to the target (still captures, tests).
  float frame_dt = 0.f;
  // Depth of field: a gather blur of the HDR image driven by the depth pre-pass. Pixels within `dof_range` metres of `dof_focus` stay sharp; the blur grows with the
  // distance from that band up to `dof_blur` pixels (the sky counts as infinitely far). Opaque geometry only: transparent surfaces keep the depth behind them.
  bool dof = false;
  float dof_focus = 10.f, dof_range = 2.f, dof_blur = 8.f;
  // Temporal anti-aliasing: sub-pixel jitter + history resolve with neighbourhood clamping. The depth pre-pass writes per-pixel
  // motion vectors (camera and object motion, from each entity's previous world matrix), so moving objects keep their detail.
  // Not tracked: skinned/animated vertices, and objects that change mesh or were not drawn on the previous frame (no history).
  bool taa = false;
  float taa_blend = 0.1f;  // weight of the current frame (lower = smoother, more ghosting)
  // Particles drawn in the forward pass after the meshes (see render/particle_view.h). Copied by add_passes(); may be null.
  const ParticleFrame* particles = nullptr;
  // Wind for vertex sway, copied by add_passes(); may be null (still air).
  const WindFrame* wind = nullptr;
  float time = 0.f;   // seconds since start: material graphs' Time and Panner nodes (with a wind frame, its time is used)
  const SkyFrame* sky = nullptr;  // physical sky (needs env.draw_background for the background); null: the gradient / environment map
  const GiFrame* gi = nullptr;    // Lumina GI probes (diffuse ambient light); null: none
  // Clustered submeshes (SubMesh::cluster_count > 0, see cluster/cluster.h): the renderer picks the cut of each hierarchy on the GPU so that no cluster is off by
  // more than `cluster_pixels` on screen (shadow views use the main camera's detail). Off: the full-detail level is drawn.
  bool clusters = true;
  // Mesh levels of detail (SubMesh::lod_count > 0): copied into the view's ViewSpec::lod_scale / force_lod by add_passes().
  float lod_scale = 1.f;
  int force_lod = -1;
  float cluster_pixels = 1.f;
  // Occlusion culling (render/occlusion.h): called on the opaque draw list after frustum culling, may remove hidden items. Not owned; null = none.
  class OcclusionCuller* occlusion = nullptr;
  // GPU-built Hi-Z: each frame's depth buffer is reduced to a max-depth pyramid on the GPU (compute), and the next frame's cluster cull pass tests every cluster against it
  // (clustered meshes only; needs `clusters`). Costs no CPU rasterisation and sees every opaque draw, but is one frame late: something that was hidden last frame and is
  // uncovered by this frame's motion shows up one frame later. Takes the place of the CPU pyramid of `occlusion` for the cluster test (whole-item culling still uses it).
  bool gpu_hiz = false;
  // With gpu_hiz: remove the one-frame lag. Clusters that only the previous frame's pyramid hides are queued; once a depth pre-pass has drawn the rest of this frame, a pyramid is
  // built from it and the queued clusters are tested again with this frame's matrices, the survivors drawn in the same frame. Costs the pre-pass (also used by SSAO / TAA / soft
  // particles) and one more small compute pass; the pre-pass itself does not contain the rescued clusters, so SSAO / TAA see them as background for that frame.
  bool hiz_two_phase = false;
};

// What the GPU culling jobs of the last frame did (needs set_cluster_readback(true); see VkSceneRenderer::cull_report). Kinds: 0 clustered main-view draw, 1 plain main-view item
// (whole-item occlusion), 2 clustered shadow caster, 3 plain shadow caster. `empty` = jobs whose every cluster / the item itself was culled.
struct GpuCullReport {
  uint32_t jobs[4] = {0, 0, 0, 0}, empty[4] = {0, 0, 0, 0};
};

struct SceneRenderStats {
  uint32_t draws = 0;
  uint32_t culled = 0;
  uint32_t opaque = 0, blend = 0;
  uint32_t lights = 0;
  bool shadow = false;         // a shadow atlas was rendered
  uint32_t shadow_tiles = 0;   // cascades + spot tiles rendered
  uint32_t shadow_draws = 0;   // caster draws across all tiles
  bool ibl = false;            // an HDR environment map is lighting the scene
  bool ssao = false;           // a depth pre-pass + ambient occlusion passes ran
  bool bloom = false;          // bloom downsample passes ran
  bool taa = false;            // the temporal resolve ran
  bool dof = false;            // the depth-of-field pass ran
  bool gi = false;             // Lumina GI probes lit the scene
  uint32_t post_passes = 0;    // fullscreen passes before tone mapping (ssao, blur, bloom levels)
  uint32_t particles = 0;      // particle instances drawn
  uint32_t occluded = 0;       // opaque draw items removed by SceneRenderOptions::occlusion
  uint32_t cluster_jobs = 0;   // clustered draws culled on the GPU (per view)
  uint32_t mesh_uploads = 0;   // meshes (re)uploaded to the GPU since the previous frame (streaming, edits)
  uint64_t mesh_upload_bytes = 0;  // their vertex + index + cluster + skin bytes
  uint32_t lod_draws = 0;          // opaque + blended items drawn at a coarser level of detail (DrawItem::lod > 0)
  float sync_ms = 0.f;             // CPU time spent in sync() (buffer / texture creation and upload submission) since the previous frame
};

// ---- GPU data shared by both backends ------------------------------------------------------------------------------------
// Per-draw block, 96 bytes: pushed as Vulkan push constants / D3D12 root constants.
struct DrawConstants {
  float model[12];   // world matrix as 4 columns of xyz: world = c0*x + c1*y + c2*z + c3
  float normal[9];   // 3x3 world normal matrix, column-major (x column, y column, z column)
  uint32_t material; // index into the scene block's material table
  uint32_t tile;     // shadow pass: atlas tile whose matrix to use (unused by the forward pass)
  uint32_t aux;      // forward pass: bindless slot of the ambient-occlusion image (~0 = none)
};
static_assert(sizeof(DrawConstants) == 96);

// Depth pre-pass block (104 bytes, pushed like DrawConstants): current and previous world matrix, for motion vectors.
struct PrepassConstants {
  float model[12];
  float prev_model[12];
  uint32_t material;
  uint32_t skin;  // skinned draws: first float4 of the joint matrices in the scene block's palette (~0 = rigid)
};
static_assert(sizeof(PrepassConstants) == 104);
PrepassConstants make_prepass_constants(const DrawItem& item, uint32_t material);  // fills skin from item.skin_offset
DrawConstants make_draw_constants(const DrawItem& item, uint32_t material, uint32_t tile = 0);

// Per-frame "scene block": an array of float4 (read as a storage buffer on Vulkan, a root SRV on D3D12) with this layout.
// Indices are in float4 units. Integers are stored as raw bits in the float lanes.
namespace sceneblock {
constexpr uint32_t kViewProj = 0;        // 4 float4: column-major clip-from-world
constexpr uint32_t kCamera = 4;          // xyz position
constexpr uint32_t kCameraFwd = 5;       // xyz forward (view-depth axis for cascade selection)
constexpr uint32_t kEnvTop = 6;          // rgb * intensity
constexpr uint32_t kEnvHorizon = 7;
constexpr uint32_t kEnvGround = 8;
constexpr uint32_t kCounts = 9;          // uint: light_count, shadow atlas bindless slot (~0 = none), sun light index, spot light index
constexpr uint32_t kShadowParams = 10;   // cascade_count, tile size, atlas width, atlas height
constexpr uint32_t kCascadeSplits = 11;  // xyz: far view-distance of cascade 0..2; w (uint): shadowing point light index (~0 none)
constexpr uint32_t kEnvParams = 12;      // uint env slot (~0 = gradient), float max mip, float rotation, uint flags (bit0 map, bit1 background)
constexpr uint32_t kEnvSH = 13;          // 7 float4 = 27 floats: 9 rgb SH coefficients (irradiance / pi, * intensity)
constexpr uint32_t kSkyInv = 20;         // 4 float4: world-from-clip (background rays)
constexpr uint32_t kShadowVP = 24;       // kMaxShadowTiles x 4 float4: light clip-from-world per atlas tile
constexpr uint32_t kTileParams = 64;     // kMaxShadowTiles float4: near, far, perspective (0/1), texel size (m, or m per metre if perspective)
constexpr uint32_t kTileRects = 74;      // kMaxShadowTiles float4: x, y, size (atlas pixels)
constexpr uint32_t kLights = 84;         // kMaxLights x kLightStride float4
constexpr uint32_t kMaxLights = 16;
constexpr uint32_t kLightStride = 4;     // [0] position.xyz range | [1] direction.xyz (travel) type | [2] colour*intensity | [3] spot scale, spot offset, shadow tile (-1 none)
constexpr uint32_t kPost = 148;          // x previous-frame skin palette base (float4 index, uint bits), y ambient-occlusion strength, z shadow softness (PCSS), w skin palette base
constexpr uint32_t kMotion = 149;         // 8 float4: unjittered view-projection of this frame (4), then of the previous frame (4)
constexpr uint32_t kWind = 157;          // 4 float4: see WindFrame
constexpr uint32_t kSky = 161;          // 14 float4: see SkyFrame
constexpr uint32_t kGi = 175;           // 7 float4: see GiFrame
constexpr uint32_t kMaterials = 182;
constexpr uint32_t kMaterialStride = 7;  // [0] base colour | [1] emissive.rgb normal_scale | [2] metallic roughness cutoff occlusion
                                         // [3] uint tex base, mr, normal, occlusion | [4] uint tex emissive, flags, detail, splat | [5] detail_scale, detail_strength, wind_strength, layer table
                                         // [6] uint material-graph parameter block (float4 index), graph index (~0u: none), 0, 0
constexpr uint32_t kFlagAlphaMask = 1u << 0, kFlagUnlit = 1u << 1, kFlagNormalMap = 1u << 2, kFlagDetail = 1u << 3, kFlagWrapShift = 4,  // bits 4..5: WrapMode
                         kFlagWind = 1u << 6, kFlagLayers = 1u << 7;
// Texture layers of a material with kFlagLayers: material vec4 [5].w (uint) is the index of its table: [0] uint layer count, splat slot (layers 0..3),
// splat slot (layers 4..7, ~0u: none), 0 | then per layer: uint albedo slot (~0u: none), uint normal slot (~0u: none), 1 / tile (1/m), normal strength.
constexpr uint32_t kMaxBlockMaterials = 12000;
// Shadow atlas (4096 x 1536): row 0 holds 1024^2 tiles (sun cascades 0..2, spot at slot 3); row 1 holds the six 512^2 faces of
// the shadowing point light's cube (+X, -X, +Y, -Y, +Z, -Z).
constexpr uint32_t kShadowTileSize = 1024;
constexpr uint32_t kPointTileSize = 512;
constexpr uint32_t kShadowAtlasW = 4096;
constexpr uint32_t kShadowAtlasH = 1536;
constexpr uint32_t kMaxShadowTiles = 10;
constexpr uint32_t kMaxCascades = 3;
}  // namespace sceneblock

struct SceneLight {
  uint32_t type = 0;  // LightType
  float position[3] = {0, 0, 0}, direction[3] = {0, 0, -1};  // direction = way the light travels
  float radiance[3] = {1, 1, 1};                              // colour * intensity
  float range = 0, spot_scale = 0, spot_offset = 1, outer_cone = 0;
  bool shadow = false;  // wants a shadow map
};
// Lights in the world (at most kMaxLights, entity order). Zero lights + env.implicit_sun yields one default sun.
std::vector<SceneLight> gather_lights(World& world, const Environment& env, bool want_shadows);

// Appends the frame's particle lights (point lights without shadows) while there is room below sceneblock::kMaxLights.
void append_particle_lights(std::vector<SceneLight>* lights, const ParticleFrame& frame);

struct ShadowTile {
  Mat4 view_proj;
  uint32_t rect[3] = {0, 0, 0};  // atlas x, y, size in pixels
  float near_plane = 0, far_plane = 1, perspective = 0, texel = 0.01f;
};
struct ShadowSetup {
  std::vector<ShadowTile> tiles;  // directional cascades first, then at most one spot tile
  uint32_t cascades = 0;
  float splits[3] = {1e30f, 1e30f, 1e30f};  // far view-distance of each cascade
  int sun_light = -1, spot_light = -1, point_light = -1;  // indices into the light list
  int spot_tile = -1, point_tile = -1;                    // tile index (point: first of six faces)
  bool empty() const { return tiles.empty(); }
};
// Cascaded shadow matrices for a directional light travelling along `travel_dir`: the camera frustum up to
// `max_distance` is split into `cascades` slices (practical split scheme), each fitted with a texel-snapped orthographic
// box that reaches back to the nearest caster. False if there are no casters.
bool compute_cascades(World& world, const SceneAssets& assets, const float travel_dir[3], const ViewSpec& view, uint32_t cascades,
                      float max_distance, ShadowSetup* out);
// Perspective shadow matrix for a spot light.
ShadowTile compute_spot_tile(const SceneLight& light);
// The six cube-face tiles of a point light (+X, -X, +Y, -Y, +Z, -Z), 94 degrees wide so PCF never leaves a face.
void compute_point_tiles(const SceneLight& light, ShadowTile out[6]);
// Picks the first shadowing directional, spot and point lights and builds their tiles (empty if nothing casts shadows).
ShadowSetup build_shadow_setup(World& world, const SceneAssets& assets, const std::vector<SceneLight>& lights, const ViewSpec& view,
                               const std::vector<DrawItem>& casters, bool want);
// Every mesh instance that casts a shadow (opaque and alpha-masked materials), unculled.
// With `lod_view`, casters use the LOD the camera of that view would draw (so shadows match what is seen); without it, full detail.
std::vector<DrawItem> build_shadow_casters(World& world, const SceneAssets& assets, const SkinPalette* palette = nullptr, const ViewSpec* lod_view = nullptr);
// The casters whose bounds intersect the tile's volume.
std::vector<DrawItem> cull_casters(const std::vector<DrawItem>& casters, const SceneAssets& assets, const Mat4& view_proj);

// Writes the whole scene block. `texture_slot(material, texture_index)` maps a SceneAssets texture index (or -1) to the
// bindless slot the renderer uses for it with that material's wrap mode; it must return a valid white slot for -1.
struct SceneBlockInputs {
  const DrawList* list = nullptr;
  const SceneAssets* assets = nullptr;
  const std::vector<MaterialData>* extra_materials = nullptr;  // appended after assets->materials (mesh particles)
  const std::vector<SceneLight>* lights = nullptr;
  const Environment* env = nullptr;
  const ShadowSetup* shadow = nullptr;  // may be null / empty
  uint32_t shadow_slot = ~0u;           // bindless slot of the shadow atlas
  uint32_t env_slot = ~0u;              // bindless slot of the environment map (only used when env->map is set)
  float ao_strength = 1.f;
  float shadow_softness = 0.f;
  const Mat4* unjit_vp = nullptr;  // TAA: this frame's view-projection without jitter (null: list->view_proj)
  const SkinPalette* palette = nullptr;  // joint matrices appended to the block (kPost.w = current base, kPost.x = previous base)
  const WindFrame* wind = nullptr;       // may be null
  const SkyFrame* sky = nullptr;         // may be null
  uint32_t sky_view_slot = ~0u, sky_aerial_slot = ~0u, sky_noise_slot = ~0u, sky_detail_slot = ~0u;   // bindless slots of the sky's tables (only used when sky is set)
  const GiFrame* gi = nullptr;           // may be null
  uint32_t gi_irradiance_slot = ~0u, gi_distance_slot = ~0u;
  const Mat4* prev_vp = nullptr;   // TAA: previous frame's unjittered view-projection (null: same as unjit_vp, i.e. no camera motion)
  float time = 0.f;                // seconds (material graphs' Time node); a wind frame's own time wins
};
void pack_scene_block(const SceneBlockInputs& in, const std::function<uint32_t(const MaterialData&, int)>& texture_slot, std::vector<float>* out);

// ---- post-processing passes (fullscreen, share the scene pipeline layout) -------------------------------------------------
// Pushed as the same 96 bytes as DrawConstants: eight bindless texture slots then sixteen floats (meaning per pass).
struct PostConstants {
  uint32_t tex[8];
  float p[16];
};
static_assert(sizeof(PostConstants) == 96);
// The auto exposure adaptation pass's constants (p0 key, p1 min EV, p2 max EV, p3 bias EV, p4 frame seconds, p5 speed), sanitised.
void auto_exposure_constants(const SceneRenderOptions& o, float p[16]);
// Near / far plane distances of a perspective projection matrix (depth range 0..1); false if it is not one.
bool projection_near_far(const Mat4& proj, float* near_plane, float* far_plane);
constexpr int kBloomLevels = 4;
// Halton low-discrepancy sequence value in [0,1) (index >= 0, base 2 or 3 for TAA jitter).
float halton(uint32_t index, uint32_t base);
// The light shafts pass's constants (shaders/shafts.frag p0..p7) for a sky seen through view_proj on a width x height image: the driven light's
// position (uv, y down), strength, how far off screen it is (0..1), aspect, and the brightest a sky sample counts (rgb). False when there are
// no shafts to draw: none asked for, no sky, the light behind the camera, too far off screen or below the horizon.
bool light_shafts_params(const SkyFrame& sky, const Mat4& view_proj, uint32_t width, uint32_t height, float out[8]);
// Offsets a projection matrix by (jx, jy) in NDC units (sub-pixel jitter), perspective or orthographic.
Mat4 jitter_projection(const Mat4& proj, float jx, float jy);
// Size of bloom level `i` (0 = half resolution) for a w x h target; never smaller than 1x1.
inline void bloom_level_size(uint32_t w, uint32_t h, int level, uint32_t* ow, uint32_t* oh) {
  const uint32_t d = 2u << level;
  *ow = w / d > 1 ? w / d : 1;
  *oh = h / d > 1 ? h / d : 1;
}

}  // namespace ignis
