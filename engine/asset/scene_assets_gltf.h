// glTF -> renderable assets (SceneAssets), and the pairing with instantiate().
#pragma once
#include "asset/gltf.h"
#include "render/scene_assets.h"

namespace ignis {

struct GltfAppend {
  uint32_t mesh_base = 0;      // pass as InstantiateOptions::mesh_base
  uint32_t material_base = 0;
  uint32_t texture_base = 0;
};

// Appends the asset's meshes/materials/textures to `out` (glTF mesh i becomes out.meshes[mesh_base + i]). One
// SubMesh per primitive. Used: positions, normals, UV set 0, base-colour factor/texture (sRGB), alpha mode, cutoff,
// double-sided, unlit, the texture's wrapS. Ignored for now (the loader still parses them): vertex colours, tangents,
// UV set 1, KHR_texture_transform, metallic-roughness / normal / occlusion / emissive maps, sampler filters.
// Images that fail to decode are skipped with a message appended to `warnings` (if given); the material then has
// no texture. Throws nothing for content problems.
GltfAppend append_gltf(SceneAssets& out, const gltf::Asset& asset, std::vector<std::string>* warnings = nullptr);

}  // namespace ignis
