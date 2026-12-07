// Turns a glTF scene into ECS entities (Transform + Parent + MeshRenderer/Camera).
#pragma once
#include <vector>

#include "asset/gltf.h"
#include "scene/transform.h"

namespace ignis {

struct InstantiateOptions {
  uint32_t mesh_base = 0;  // added to glTF mesh indices, so several assets can share one mesh table
};

// One entity per node reachable from `scene` (-1: the asset's default scene, falling back to scene 0). Returns the
// entities indexed by glTF node index (invalid for unreachable nodes). Camera entities get a Camera from the glTF
// camera (orthographic cameras use ymag*2 as height). Run propagate_transforms() afterwards to get world matrices.
std::vector<Entity> instantiate(World& world, const gltf::Asset& asset, int scene = -1, const InstantiateOptions& = {});

}  // namespace ignis
