// Spawns a prefab file (*.prefab, written by the editor) into a World at run time: every entity of the file, its components and its hierarchy, with the root placed
// where the caller says. This is the runtime half of the editor's prefabs; it never creates the editor's instance bookkeeping, so what you get are plain entities.
//
// Meshes: a MeshRenderer that names one of the editor's built-in meshes (cube, sphere, plane: indices 0..2) is mapped by `meshes`; one that refers to an imported glTF mesh is
// mapped by the mesh's name, and gets kNoAsset when the callback does not know it. Material indices are kept when they exist in `material_count`, else cleared. Components the
// schema does not know are skipped (the world may not have registered every optional module).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "core/ecs.h"
#include "scene/scene.h"
#include "scene/transform.h"

namespace ignis {

struct PrefabSpawnOptions {
  Transform root;                 // the root entity's Transform (the file stores it at the identity)
  Entity parent;                  // optional: the root becomes its child
  uint32_t material_count = 0;    // MeshRenderer::material >= this is cleared (kNoAsset)
  // (builtin index 0..2 or kNoAsset, name from the file or "") -> mesh index in the caller's assets; may be empty (then built-in indices are kept and named meshes cleared)
  std::function<uint32_t(uint32_t builtin, const std::string& name)> meshes;
};

// Creates the entities in file order (root first). False with *error on a bad file; nothing is left behind in that case.
bool spawn_prefab_text(World& world, const SceneSchema& schema, const CoreComponents& core, const std::string& text, const PrefabSpawnOptions& options,
                       std::vector<Entity>* created, std::string* error);
bool spawn_prefab_file(World& world, const SceneSchema& schema, const CoreComponents& core, const std::string& path, const PrefabSpawnOptions& options,
                       std::vector<Entity>* created, std::string* error);

}  // namespace ignis
