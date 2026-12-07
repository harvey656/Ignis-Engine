// Backend-neutral, CPU-side renderable content: meshes, textures (with mip chains) and materials. Both GPU renderers
// (Vulkan, D3D12) upload exactly this, so content from glTF files and procedural content take the same path.
#pragma once
#include <cstdint>
#include <vector>

namespace ignis {

struct Vertex {
  float pos[3];
  float normal[3];
  float uv[2];
};
static_assert(sizeof(Vertex) == 32);

struct SubMesh {
  uint32_t first_index = 0;
  uint32_t index_count = 0;
  int32_t base_vertex = 0;
  uint32_t material = 0;  // index into SceneAssets::materials
  float bmin[3] = {0, 0, 0}, bmax[3] = {0, 0, 0};  // object-space bounds
};

struct MeshData {
  std::vector<Vertex> vertices;
  std::vector<uint32_t> indices;  // triangle list, CCW front faces
  std::vector<SubMesh> submeshes;
};

struct TextureData {
  uint32_t width = 0, height = 0;
  bool srgb = true;
  bool half_float = false;  // mips hold RGBA16F (8 bytes per texel, HDR data such as environment maps); `srgb` is ignored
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
};

struct SceneAssets {
  std::vector<MeshData> meshes;
  std::vector<TextureData> textures;
  std::vector<MaterialData> materials;
};

// Procedural content for samples and tests.
MeshData make_box_mesh(float hx, float hy, float hz, uint32_t material);                      // centred on the origin
MeshData make_sphere_mesh(float radius, uint32_t segments, uint32_t material);                // UV sphere, segments >= 3
MeshData make_plane_mesh(float width, float depth, float uv_repeat, uint32_t material);       // XZ plane at y=0, normal +Y
TextureData make_checker_texture(uint32_t size, uint32_t cells, const uint8_t a[4], const uint8_t b[4]);

}  // namespace ignis
