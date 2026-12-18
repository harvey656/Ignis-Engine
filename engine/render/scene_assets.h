// Backend-neutral, CPU-side renderable content: meshes, textures (with mip chains) and materials. Both GPU renderers
// (Vulkan, D3D12) upload exactly this, so content from glTF files and procedural content take the same path.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/ecs.h"
#include "render/material_graph.h"
#include "scene/transform.h"

namespace ignis {

struct Vertex {
  float pos[3];
  float normal[3];
  float uv[2];
};
static_assert(sizeof(Vertex) == 32);

// Skinning data for one vertex (a second vertex stream next to Vertex): up to four influences; weights sum to 1.
struct SkinVertex {
  uint16_t joints[4];  // indices into the skin's joint list
  float weights[4];
};
static_assert(sizeof(SkinVertex) == 24);

struct SubMesh {
  uint32_t first_index = 0;
  uint32_t index_count = 0;
  int32_t base_vertex = 0;
  uint32_t material = 0;  // index into SceneAssets::materials
  float bmin[3] = {0, 0, 0}, bmax[3] = {0, 0, 0};  // object-space bounds (bind pose; skinned submeshes are never frustum-culled)
  bool skinned = false;  // vertices carry SkinVertex data (MeshData::skin) and follow the joints of the entity's SkinRef
  // Cluster hierarchy (cluster/cluster.h, clusterize()): MeshData::clusters[cluster_first, +cluster_count) are this submesh's clusters (0 = a plain submesh).
  // first_index / index_count then cover only the finest level (the whole mesh at full detail), which is what a renderer without GPU culling draws.
  uint32_t cluster_first = 0, cluster_count = 0;
  // Levels of detail (asset/mesh_lod.h): MeshData::lods[lod_first + l - 1] is LOD l (l = 1..lod_count). They index the same vertices as the full submesh
  // (base_vertex applies), so a LOD is only an index range; draw lists pick one per frame by screen size (pick_lod) and renderers draw lod_range().
  uint32_t lod_first = 0, lod_count = 0;
};

// One level of detail of a submesh: a range of MeshData::indices, used while the object covers less than `screen_size` of the viewport height.
struct LodRange {
  uint32_t first_index = 0, index_count = 0;
  float screen_size = 0.f;   // decreasing with the level: LOD l is drawn below lods[l - 1].screen_size (and above the next one's)
  float error = 0.f;         // object-space geometric error the simplification reached (informational)
};

// One cluster of a clustered submesh as the culling shader reads it (48 bytes; same layout in GLSL / HLSL): bounding sphere + error of the cluster and of its
// parent group, and its triangles (absolute index range in MeshData::indices). See cluster/cluster.h for how the cut is chosen.
struct ClusterInfo {
  float center[3], radius;
  float parent_center[3], parent_radius;
  float error, parent_error;
  uint32_t first_index, index_count;
};
static_assert(sizeof(ClusterInfo) == 48, "ClusterInfo is read by shaders");

// One morph target of a whole mesh: deltas for every vertex of MeshData::vertices (xyz each; normals may be empty = unchanged).
struct MorphTargetData {
  std::vector<float> dpos, dnorm;
  float dmax[3] = {-1, 0, 0};  // largest |dpos| per axis (dmax[0] < 0: not computed yet; update_morphs fills it for the GPU path's bounds)
};

struct MeshData {
  std::vector<Vertex> vertices;
  std::vector<SkinVertex> skin;   // empty, or one per vertex (valid for the submeshes flagged `skinned`)
  std::vector<uint32_t> indices;  // triangle list, CCW front faces
  std::vector<SubMesh> submeshes;
  std::vector<ClusterInfo> clusters;  // see SubMesh::cluster_first; empty for ordinary meshes
  std::vector<uint8_t> cluster_level; // CPU only, parallel to `clusters` (when filled): hierarchy level of each cluster, 0 = original triangles; clusterize() fills it
  // Morphing (CPU): with targets present, `vertices` is rewritten by update_morphs() from `base` (the unmorphed vertices) and the
  // weights of the entity's MorphWeights; every rewrite bumps `revision`, which makes the renderers upload the vertices again.
  std::vector<MorphTargetData> morphs;
  std::vector<Vertex> base;
  std::vector<float> morph_applied;  // the weights `vertices` currently reflect (empty: none applied yet); with morph_gpu: the weights to apply on the GPU
  bool morph_gpu = false;            // update_morphs(gpu=true) ran for this mesh: `vertices` is NOT rewritten, the renderer blends `base` + `morphs` itself
  std::vector<float> morph_base_bounds;  // 6 floats per submesh: bounds of the unmorphed mesh (GPU path)
  // Lightmap UVs (glTF TEXCOORD_1; asset/lightmap_uv.h): 2 floats per vertex, or empty. CPU-side only (no shader reads them yet); dropped by
  // anything that rebuilds the vertices (streaming, clustering keeps them).
  std::vector<float> uv1;
  std::vector<LodRange> lods;         // see SubMesh::lod_first; empty without LODs
  uint32_t revision = 0;
  // Bump together with `revision` when the triangles / clusters / submesh ranges were replaced (not just the vertex positions): renderers then re-create the buffers even if
  // the counts happen to match. Procedural and streamed meshes that reuse an asset slot do this.
  uint32_t layout_revision = 0;
};

// The LOD (0 = full detail) submesh `sm` uses when the object covers `screen` of the viewport height (diameter of its bounding sphere / viewport height).
inline uint32_t pick_lod(const MeshData& m, const SubMesh& sm, float screen) {
  uint32_t l = 0;
  while (l < sm.lod_count && sm.lod_first + l < m.lods.size() && screen < m.lods[sm.lod_first + l].screen_size) ++l;
  return l;
}
// The index range to draw for submesh `sm` at LOD `lod` (out-of-range levels fall back to full detail).
inline void lod_range(const MeshData& m, const SubMesh& sm, uint32_t lod, uint32_t* first_index, uint32_t* index_count) {
  if (lod > 0 && lod <= sm.lod_count && sm.lod_first + lod - 1 < m.lods.size()) {
    *first_index = m.lods[sm.lod_first + lod - 1].first_index;
    *index_count = m.lods[sm.lod_first + lod - 1].index_count;
  } else {
    *first_index = sm.first_index;
    *index_count = sm.index_count;
  }
}
// Drops every LOD of a mesh (call before rewriting its indices).
inline void clear_lods(MeshData& m) {
  m.lods.clear();
  for (SubMesh& sm : m.submeshes) sm.lod_first = sm.lod_count = 0;
}

// Applies every entity's MorphWeights to its mesh (MeshRenderer::mesh must be a mesh with morph targets; instantiate() makes one per
// such node). Meshes whose weights did not change are left alone. Returns how many meshes were rewritten. Call once per frame before
// rendering. Bounds of the submeshes follow the morphed vertices.
struct SceneAssets;
// With `gpu_max_targets` > 0 (renderer.gpu_morph_targets()), meshes with at most that many targets: the vertices are left alone: only `morph_applied` / `revision` change and the submesh bounds are widened
// conservatively (by the sum of |weight| * largest delta), and the renderer blends on the GPU.
uint32_t update_morphs(World& world, SceneAssets& assets, uint32_t gpu_max_targets = 0);

// Block-compressed formats (4x4 texel blocks, asset/texture_process.h): BC1 (RGB + 1-bit alpha, 8 bytes per block), BC3 (RGBA, 16), BC4 (R, 8),
// BC5 (RG, 16; normal maps, z rebuilt in the shader), BC7 (RGBA, 16). `srgb` applies to BC1 / BC3 / BC7.
enum class TextureFormat : uint8_t { RGBA8 = 0, BC1 = 1, BC3 = 2, BC4 = 3, BC5 = 4, BC7 = 5 };
inline uint32_t texture_block_bytes(TextureFormat f) { return f == TextureFormat::BC1 || f == TextureFormat::BC4 ? 8u : 16u; }
inline bool is_block_compressed(TextureFormat f) { return f != TextureFormat::RGBA8; }
const char* texture_format_name(TextureFormat f);

struct TextureData {
  uint32_t width = 0, height = 0;
  bool srgb = true;
  TextureFormat format = TextureFormat::RGBA8;   // half_float textures are always uncompressed
  bool half_float = false;  // mips hold RGBA16F (8 bytes per texel, HDR data such as environment maps); `srgb` is ignored
  uint32_t revision = 0;  // bump after rewriting `mips` in place (same size / format): renderers upload the texture again
  std::vector<std::vector<uint8_t>> mips;  // RGBA8 (RGBA16F if half_float, 4x4 blocks row by row if block compressed); mips[0] is width x height, each next level is halved (min 1)
  uint32_t mip_width(size_t level) const { return width >> level ? width >> level : 1; }
  uint32_t mip_height(size_t level) const { return height >> level ? height >> level : 1; }
  // Bytes of one level as stored in `mips`.
  size_t level_bytes(size_t level) const {
    if (is_block_compressed(format)) return size_t((mip_width(level) + 3) / 4) * ((mip_height(level) + 3) / 4) * texture_block_bytes(format);
    return size_t(mip_width(level)) * mip_height(level) * (half_float ? 8u : 4u);
  }
};

// Builds the full mip chain with a box filter (averaging in linear space when `srgb`).
TextureData make_texture(const uint8_t* rgba, uint32_t width, uint32_t height, bool srgb);

enum class MaterialAlpha : uint8_t { Opaque, Mask, Blend };
enum class WrapMode : uint8_t { Repeat, Clamp, Mirror };

// glTF metallic-roughness material. Texture indices refer to SceneAssets::textures (-1 = none): `texture` is the sRGB base
// colour map; `mr_texture` (G = roughness, B = metallic), `normal_texture` (tangent space), `occlusion_texture` (R) are
// linear; `emissive_texture` is sRGB.
struct MaterialData {
  float base_color[4] = {1, 1, 1, 1};
  int texture = -1;
  float metallic = 0.f, roughness = 0.8f;  // factors (multiply the map)
  float emissive[3] = {0, 0, 0};
  int mr_texture = -1, normal_texture = -1, occlusion_texture = -1, emissive_texture = -1;
  float normal_scale = 1.f, occlusion_strength = 1.f;
  WrapMode wrap = WrapMode::Repeat;
  MaterialAlpha alpha = MaterialAlpha::Opaque;
  float alpha_cutoff = 0.5f;
  bool unlit = false;
  bool double_sided = false;
  // Detail layer (terrain): `detail_texture` is a tileable RGBA texture whose four channels are four patterns (linear, mean 0.5) sampled by world position
  // (triplanar, `detail_scale` repeats per metre); `splat_texture` (RGBA weights over the same uv as `texture`) says how much of each pattern shows. The albedo is
  // multiplied by 1 + detail_strength * (pattern - 0.5) * 2. Both textures must be set and detail_strength > 0 for it to apply.
  int detail_texture = -1, splat_texture = -1;
  float detail_scale = 0.25f, detail_strength = 0.f;
  // Vertex sway in the global wind (see WindFrame): metres of displacement per m/s of wind at full stiffness. The vertex uv encodes the per-vertex stiffness (v) and the
  // per-instance phase (u, within the 8 texel palette block); see terrain/scatter.h. 0 = off.
  float wind_strength = 0.f;
  // Texture layers (terrain): with layer_count > 0 the albedo and normal come from up to 8 tiling texture pairs blended per pixel by the splat weights
  // (`splat_texture` holds layers 0..3 in r..a, `splat_texture2` layers 4..7), each sampled by world position (triplanar) with `tile` metres per
  // repeat. `texture` and `normal_texture` are then not used; the detail layer is off. A layer with albedo < 0 shows `base_color`.
  struct Layer {
    int albedo = -1, normal = -1;
    float tile = 4.f;             // metres per repeat
    float normal_strength = 1.f;
  };
  static constexpr uint32_t kMaxLayers = 8;
  uint32_t layer_count = 0;
  Layer layers[kMaxLayers];
  int splat_texture2 = -1;
  // Material graph (docs/MATERIALS.md): an index into SceneAssets::material_graphs (-1: none). The graph replaces what its Output node wires;
  // everything above still supplies the rest. `graph_params` overrides the graph's parameter block: one float4 per parameter in slot order
  // (texture parameters: x = index into SceneAssets::textures, -1 = white); missing values are the graph's defaults.
  // A material that uses a graph is one of its instances: `graph_params` (and `graph_textures`) hold this material's own values; set them
  // through set_graph_param() / set_graph_texture(), which fill in the defaults for everything else.
  int graph = -1;
  std::vector<float> graph_params;
  std::map<std::string, std::string> graph_textures;   // texture parameter name -> image file replacing the graph's default (GraphTextures loads it)
};

// A compiled material graph that materials refer to (MaterialData::graph). Renderers build pipelines for it and rebuild them when
// `compiled.hash` changes; a graph that is not `compiled.ok` (or a machine without DXC) draws as the plain material.
struct MaterialGraphAsset {
  std::string name;              // usually the .igmat path
  matgraph::Compiled compiled;
  std::vector<int> textures;     // per parameter (compiled.params order): the default texture's index in SceneAssets::textures, -1 = white (GraphTextures fills it)
};

// One instantiated skin: the joint entities (their world matrices pose the mesh) and the inverse bind matrices.
// Referenced by the SkinRef component; created by instantiate() (asset/instantiate.h).
struct SkinInstance {
  std::vector<Entity> joints;
  std::vector<Mat4> inverse_bind;
};

struct SceneAssets {
  std::vector<SkinInstance> skins;
  std::vector<MeshData> meshes;
  std::vector<TextureData> textures;
  std::vector<MaterialData> materials;
  std::vector<MaterialGraphAsset> material_graphs;
};

// ---- material graph parameters (docs/MATERIALS.md#instances) -------------------------------------------------------------------------
// The parameter of material `material`'s graph called `name`, or null (no such material, graph or parameter).
const matgraph::Param* find_graph_param(const SceneAssets& a, uint32_t material, const std::string& name);
// The material's full parameter block with every value it does not set at the graph's default (textures: the default's index).
std::vector<float> graph_param_block(const SceneAssets& a, uint32_t material);
// Sets a scalar / vector parameter of one material (scalars use v[0]). False for a bad material, a material without a valid graph, an unknown
// name or a texture parameter.
bool set_graph_param(SceneAssets& a, uint32_t material, const std::string& name, const float v[4]);
bool get_graph_param(const SceneAssets& a, uint32_t material, const std::string& name, float out[4]);   // the value the material draws with
// Points a texture parameter of one material at an image file ("": back to the graph's default); GraphTextures::resolve() loads it.
bool set_graph_texture(SceneAssets& a, uint32_t material, const std::string& name, const std::string& path);

// Loads the images material graphs name (texture parameters' defaults, materials' graph_textures) and appends them to SceneAssets::textures,
// once per file and colour space; writes MaterialGraphAsset::textures and the texture slots of materials' parameter blocks. resolve() is cheap
// when nothing changed, so hosts call it every frame. Its textures are appended at the end of the list: detach() takes them away (when other
// code must append in their place, like an import), and the next resolve() loads them again.
class GraphTextures {
 public:
  using Loader = std::function<bool(const std::string& path, std::vector<uint8_t>* rgba, uint32_t* w, uint32_t* h)>;
  void set_loader(Loader l) { loader_ = std::move(l); }
  void set_base_dir(const std::string& dir) { base_ = dir; }   // relative image paths start here
  // Returns how many images it loaded now; problems (files that cannot be read) are appended once each to *problems.
  size_t resolve(SceneAssets& a, std::vector<std::string>* problems = nullptr);
  int load(SceneAssets& a, const std::string& path, bool srgb, std::string* error = nullptr);   // index, -1 on failure (or no loader)
  void detach(SceneAssets& a);
  void reset() { loaded_.clear(); failed_.clear(); first_ = ~size_t(0); }   // forget everything (the asset lists were rebuilt)
  size_t loaded() const { return loaded_.size(); }

 private:
  Loader loader_;
  std::string base_;
  std::map<std::string, int> loaded_;   // resolved path + colour space -> texture index
  std::map<std::string, bool> failed_;
  size_t first_ = ~size_t(0);           // index of the first texture appended
  std::string key(const std::string& path, bool srgb, std::string* full) const;
};

// Procedural content for samples and tests.
MeshData make_box_mesh(float hx, float hy, float hz, uint32_t material);                      // centred on the origin
MeshData make_capsule_mesh(float radius, float half_length, uint32_t segments, uint32_t material);  // axis Y; the cylinder part spans +-half_length
MeshData make_sphere_mesh(float radius, uint32_t segments, uint32_t material);                // UV sphere, segments >= 3
MeshData make_prism_mesh(float radius, float half_height, uint32_t sides, uint32_t material);  // flat-shaded regular prism along Y, a vertex at +X (sides >= 3)
MeshData make_plane_mesh(float width, float depth, float uv_repeat, uint32_t material);       // XZ plane at y=0, normal +Y
TextureData make_checker_texture(uint32_t size, uint32_t cells, const uint8_t a[4], const uint8_t b[4]);

}  // namespace ignis
