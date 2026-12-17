// Turns a glTF scene into ECS entities (Transform + Parent + MeshRenderer/Camera).
#pragma once
#include <vector>

#include "asset/gltf.h"
#include "render/scene_assets.h"
#include "scene/transform.h"

namespace ignis {

struct InstantiateOptions {
  uint32_t mesh_base = 0;  // added to glTF mesh indices, so several assets can share one mesh table
  // >= 0: every unskinned mesh node gets a MeshCollider of this kind (MeshColliderKind, physics/physics.h), with `collider_hulls` parts when decomposed
  int mesh_collider = -1;
  uint32_t collider_hulls = 8;
  SceneAssets* assets = nullptr;  // when set, glTF skins become SkinInstances here and skinned mesh nodes get a SkinRef (else they draw unskinned)
};

// One entity per node reachable from `scene` (-1: the asset's default scene, falling back to scene 0). Returns the
// entities indexed by glTF node index (invalid for unreachable nodes). Camera entities get a Camera from the glTF
// camera (orthographic cameras use ymag*2 as height). Run propagate_transforms() afterwards to get world matrices.
std::vector<Entity> instantiate(World& world, const gltf::Asset& asset, int scene = -1, const InstantiateOptions& = {});

// The triangles of every unskinned mesh node reachable from `scene` (-1: the default scene), with the node transforms baked in (world space,
// before any transform you give the entity that carries the collider). Appends to `xyz` / `indices` (3 indices per triangle). Feed it to
// PhysicsWorld::add_mesh to get a static collider for a level.
void collision_triangles(const gltf::Asset& asset, int scene, std::vector<float>* xyz, std::vector<uint32_t>* indices);

}  // namespace ignis
