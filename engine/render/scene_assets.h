// Backend-neutral, CPU-side renderable content: meshes, textures (with mip chains) and materials. Both GPU renderers
// (Vulkan, D3D12) upload exactly this, so content from glTF files and procedural content take the same path.
#pragma once
#include <cstdint>
#include <vector>

#include "core/ecs.h"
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
  uint32_t revision = 0;
  // Bump together with `revision` when the triangles / clusters / submesh ranges were replaced (not just the vertex positions): renderers then re-create the buffers even if
  // the counts happen to match. Procedural and streamed meshes that reuse an asset slot do this.
  uint32_t layout_revision = 0;
};

// Applies every entity's MorphWeights to its mesh (MeshRenderer::mesh must be a mesh with morph targets; instantiate() makes one per
// such node). Meshes whose weights did not change are left alone. Returns how many meshes were rewritten. Call once per frame before
// rendering. Bounds of the submeshes follow the morphed vertices.
struct SceneAssets;
// With `gpu_max_targets` > 0 (renderer.gpu_morph_targets()), meshes with at most that many targets: the vertices are left alone: only `morph_applied` / `revision` change and the submesh bounds are widened
// conservatively (by the sum of |weight| * largest delta), and the renderer blends on the GPU.
uint32_t update_morphs(World& world, SceneAssets& assets, uint32_t gpu_max_targets = 0);

struct TextureData {
  uint32_t width = 0, height = 0;
  bool srgb = true;
  bool half_float = false;  // mips hold RGBA16F (8 bytes per texel, HDR data such as environment maps); `srgb` is ignored
  uint32_t revision = 0;  // bump after rewriting `mips` in place (same size / format): renderers upload the texture again
  std::vector<std::vector<uint8_t>> mips;  // RGBA8 (RGBA16F if half_float); mips[0] is width x height, each next level is halved (min 1)
  uint32_t mip_width(size_t level) const { return width >> level ? width >> level : 1; }
  uint32_t mip_height(size_t level) const { return height >> level ? height >> level : 1; }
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
};

// Procedural content for samples and tests.
MeshData make_box_mesh(float hx, float hy, float hz, uint32_t material);                      // centred on the origin
MeshData make_capsule_mesh(float radius, float half_length, uint32_t segments, uint32_t material);  // axis Y; the cylinder part spans +-half_length
MeshData make_sphere_mesh(float radius, uint32_t segments, uint32_t material);                // UV sphere, segments >= 3
MeshData make_prism_mesh(float radius, float half_height, uint32_t sides, uint32_t material);  // flat-shaded regular prism along Y, a vertex at +X (sides >= 3)
MeshData make_plane_mesh(float width, float depth, float uv_repeat, uint32_t material);       // XZ plane at y=0, normal +Y
TextureData make_checker_texture(uint32_t size, uint32_t cells, const uint8_t a[4], const uint8_t b[4]);

}  // namespace ignis
