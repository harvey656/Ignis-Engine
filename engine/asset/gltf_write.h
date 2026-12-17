// Writing glTF 2.0: one mesh as a self-contained .gltf (buffers and images as data: URIs), so meshes the engine builds (brushes converted to a static
// mesh, see docs/BRUSHES.md) can be saved with a project and loaded again like any imported model.
#pragma once
#include <string>

#include "render/scene_assets.h"

namespace ignis::gltf {

// One node holding one mesh: a primitive per submesh (POSITION, NORMAL, TEXCOORD_0, indices), each with the material its submesh uses, copied from
// `assets` (base colour, metallic, roughness, emissive factors, alpha mode, double-sidedness, unlit, and the base colour texture as a PNG with its wrap
// mode). Skinning, morphs, clusters and other texture maps are not written. Returns false (and sets *error) when the mesh is empty or the file cannot
// be written.
bool write_mesh_gltf(const std::string& path, const MeshData& mesh, const SceneAssets& assets, const std::string& name, std::string* error = nullptr);

}  // namespace ignis::gltf
