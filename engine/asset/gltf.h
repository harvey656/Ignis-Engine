// glTF 2.0 loader (.gltf with embedded/external buffers, and binary .glb) into plain CPU-side data.
//
// What it does: parses the document with the engine's JSON parser, validates every index/offset/range (untrusted
// input: bad files throw GltfError, never read out of bounds), resolves buffers (data: URIs, files next to the model,
// the GLB BIN chunk), and decodes accessors (all component types, normalized ints, byte strides, sparse) into float /
// uint32 arrays. Triangle strips and fans are converted to triangle lists; missing normals are generated.
//
// Supported extensions: KHR_materials_emissive_strength, KHR_materials_unlit, KHR_texture_transform,
// KHR_mesh_quantization, KHR_lights_punctual. A model that *requires* any other extension is rejected.
// Animations (node translation / rotation / scale / morph-weight channels; LINEAR, STEP, CUBICSPLINE) and skins (JOINTS_0 / WEIGHTS_0, inverse bind
// matrices) are parsed into plain data here; asset/animation.h plays them. Not supported yet (reported in Asset::warnings, never
// silently wrong): morph target TANGENT deltas, a second set of joint influences (JOINTS_1), cameras'
// effect on rendering, points/lines primitives, KHR_draco_mesh_compression, KTX2/WebP textures.
//
// Images are kept encoded (PNG/JPEG bytes); decode_image() in asset/image.h turns them into RGBA8.
#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace ignis::gltf {

struct GltfError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

enum class AlphaMode : uint8_t { Opaque, Mask, Blend };

struct TextureTransform {  // KHR_texture_transform; identity by default
  float offset[2] = {0, 0};
  float rotation = 0;
  float scale[2] = {1, 1};
  bool present = false;
};

struct TextureRef {
  int texture = -1;  // index into Asset::textures, -1 = none
  int texcoord = 0;  // which UV set
  float scale = 1;   // normalTexture.scale / occlusionTexture.strength
  TextureTransform transform;
  bool valid() const { return texture >= 0; }
};

struct Material {
  std::string name;
  float base_color[4] = {1, 1, 1, 1};
  float metallic = 1, roughness = 1;
  float emissive[3] = {0, 0, 0};  // already multiplied by KHR_materials_emissive_strength
  AlphaMode alpha_mode = AlphaMode::Opaque;
  float alpha_cutoff = 0.5f;
  bool double_sided = false;
  bool unlit = false;
  TextureRef base_color_tex, metal_rough_tex, normal_tex, occlusion_tex, emissive_tex;
};

// One morph target of a primitive: per-vertex deltas added (times the target's weight) to the base attributes. Empty = no change.
struct MorphTarget {
  std::vector<float> positions;  // xyz per vertex (POSITION deltas), empty or vertex_count * 3
  std::vector<float> normals;    // xyz per vertex (NORMAL deltas), empty or vertex_count * 3
};

struct Primitive {
  std::vector<float> positions;  // xyz
  std::vector<float> normals;    // xyz (generated flat if the file has none)
  std::vector<float> tangents;   // xyzw, empty if absent
  std::vector<float> uv0, uv1;   // uv, empty if absent
  std::vector<float> colors;     // rgba (VEC3 colours are expanded with alpha 1), empty if absent
  std::vector<uint16_t> joints;  // JOINTS_0: 4 indices into Skin::joints per vertex, empty if the primitive is not skinned
  std::vector<float> weights;    // WEIGHTS_0: 4 per vertex, renormalised to sum 1 (all-zero vertices get weight 1 on joint 0)
  std::vector<uint32_t> indices; // triangle list; always present (generated 0..n-1 for non-indexed input)
  std::vector<MorphTarget> targets;  // morph targets (every primitive of a mesh has the same number)
  int material = -1;             // -1 = default material
  bool normals_generated = false;
  // Levels of detail made at import (asset/mesh_lod.h): index lists over the same vertices, coarser with each entry. Not read from or written to glTF files.
  struct Lod { std::vector<uint32_t> indices; float screen_size = 0.f; float error = 0.f; };
  std::vector<Lod> lods;
  size_t vertex_count() const { return positions.size() / 3; }
};

struct Mesh {
  std::string name;
  std::vector<Primitive> primitives;
  std::vector<float> weights;  // default morph weights, one per target (empty = all zero)
  size_t target_count() const { return primitives.empty() ? 0 : primitives[0].targets.size(); }
};

struct Sampler {
  // GL enums as in the spec (0 = unset => implementation default)
  uint32_t mag_filter = 0, min_filter = 0, wrap_s = 10497, wrap_t = 10497;  // 10497 = REPEAT
};

struct Image {
  std::string name;
  std::string mime;            // "image/png", "image/jpeg", or empty if unspecified
  std::vector<uint8_t> data;   // encoded file bytes
};

struct Texture {
  int image = -1;
  int sampler = -1;  // -1 = default sampler
};

struct Camera {
  std::string name;
  bool perspective = true;
  float yfov = 0.8f, aspect = 0, znear = 0.1f, zfar = 0;  // zfar 0 = infinite (perspective only)
  float xmag = 1, ymag = 1;                               // orthographic
};

struct Light {  // KHR_lights_punctual
  std::string name;
  int type = 0;  // 0 directional, 1 point, 2 spot
  float color[3] = {1, 1, 1};
  float intensity = 1;
  float range = 0;  // 0 = infinite
  float inner_cone = 0, outer_cone = 0.7853982f;
};

struct Node {
  std::string name;
  int mesh = -1;
  int skin = -1;  // index into Asset::skins (only meaningful together with `mesh`)
  std::vector<float> weights;  // morph weights overriding the mesh's defaults (empty = use the mesh's)
  int camera = -1;
  int light = -1;
  int parent = -1;
  std::vector<int> children;
  float translation[3] = {0, 0, 0};
  float rotation[4] = {0, 0, 0, 1};  // quaternion xyzw
  float scale[3] = {1, 1, 1};
  bool has_matrix = false;           // true: the file gave a matrix, TRS above is then not meaningful
  float local[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};  // column-major local transform, always valid
};

struct Skin {
  std::string name;
  std::vector<int> joints;          // node indices; vertex joint indices refer to positions in this list
  std::vector<float> inverse_bind;  // joints.size() * 16 floats, column-major (identity when the file gives none)
  int skeleton = -1;                // optional root node
};

enum class AnimPath : uint8_t { Translation, Rotation, Scale, Weights };
enum class AnimInterp : uint8_t { Linear, Step, CubicSpline };
struct AnimSampler {
  AnimInterp interp = AnimInterp::Linear;
  int comps = 3;               // 3 (translation, scale), 4 (rotation quaternion xyzw) or the target count (weights)
  bool weights = false;        // a morph-weight sampler: comps values that are plain numbers even when comps == 4
  std::vector<float> times;    // seconds, strictly increasing
  std::vector<float> values;   // comps per key; CubicSpline: 3 * comps per key (in-tangent, value, out-tangent)
};
struct AnimChannel {
  int node = -1;
  AnimPath path = AnimPath::Translation;
  int sampler = -1;  // index into Animation::samplers
};
struct Animation {
  std::string name;
  std::vector<AnimSampler> samplers;
  std::vector<AnimChannel> channels;
  float duration = 0;  // largest sampler time
};

struct Scene {
  std::string name;
  std::vector<int> roots;
};

struct Asset {
  std::vector<Mesh> meshes;
  std::vector<Material> materials;
  std::vector<Texture> textures;
  std::vector<Image> images;
  std::vector<Sampler> samplers;
  std::vector<Camera> cameras;
  std::vector<Light> lights;
  std::vector<Node> nodes;
  std::vector<Skin> skins;
  std::vector<Animation> animations;
  std::vector<Scene> scenes;
  int default_scene = 0;  // index into scenes (0 if the file does not say; scenes may be empty)
  // Texture processing for append_gltf (set from the import settings; not part of the file): TextureCompression, max side (0 = none), renormalise normal mips.
  uint8_t texture_compression = 0;
  uint32_t max_texture_size = 0;
  bool normal_renormalize = false;
  std::vector<std::string> warnings;
  // Files the asset was loaded from, as opened: the model first (load_file), then external buffers, images and (OBJ) material libraries. Not part
  // of the file; the asset cache (asset/asset_cache.h) checks them to know when a cooked copy is stale.
  std::vector<std::string> files_read;
  // Textures already processed for append_gltf (a cooked asset, asset/asset_cache.h): used instead of decoding `image` again for that use.
  struct PreparedTexture {
    int image = -1;
    uint8_t use = 0;          // TextureUse (asset/texture_process.h)
    uint32_t width = 0, height = 0;
    uint8_t format = 0;       // TextureFormat (render/scene_assets.h)
    bool srgb = true, half_float = false;
    std::vector<std::vector<uint8_t>> mips;
  };
  std::vector<PreparedTexture> prepared_textures;

  // World matrices (column-major) for every node reachable from `scene`; unreachable nodes get identity.
  std::vector<float> world_matrices(int scene) const;  // nodes.size() * 16 floats
};

struct LoadOptions {
  // Directory that relative buffer/image URIs resolve against (file loading sets it to the model's directory).
  std::string base_dir;
  bool allow_external_files = true;  // false: only data: URIs and the GLB chunk
  size_t max_bytes = size_t(1) << 30;  // cap on any single buffer/image (guards allocation from hostile files)
};

// Auto-detects .glb (binary) vs .gltf (JSON) by the magic number.
Asset load_memory(const void* data, size_t size, const LoadOptions& opt = {});
Asset load_file(const std::string& path, LoadOptions opt = {});

}  // namespace ignis::gltf
