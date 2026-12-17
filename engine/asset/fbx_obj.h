// FBX and OBJ/MTL import (docs/IMPORTING.md): files are read with ufbx (MIT, https://github.com/ufbx/ufbx) and turned into the same
// gltf::Asset the glTF loader returns, so everything after loading (import settings, the editor, instancing, animation, scripts) works the same.
//
// What comes across: the node hierarchy (with pivots and geometric transforms resolved), meshes split by material and triangulated, normals
// (generated when the file has none), two UV sets (flipped to glTF's top-left origin), vertex colours, skins (four strongest influences per
// vertex), blend shapes as morph targets, materials (ufbx's PBR view of FBX Lambert/Phong, Stingray, 3ds Max Physical, OBJ MTL including its PBR
// extension), textures (embedded or found next to the file), cameras, lights and every animation stack (baked to linear keys).
// The scene is converted to Y-up, right-handed and metres (FBX files carry their axes and unit; OBJ files are taken as Y-up metres).
// Not imported (warned about): blend shape animation, NURBS, line and point geometry, layered/procedural textures beyond their first file.
#pragma once
#include <cstddef>
#include <string>

#include "asset/gltf.h"

namespace ignis {

// True for the extensions handled here (.fbx, .obj; any case).
bool is_ufbx_model(const std::string& path);
// Any model the engine imports: glTF (.gltf, .glb), FBX or OBJ.
bool is_model_file(const std::string& path);

// Throws gltf::GltfError (with ufbx's message) when the file cannot be read.
gltf::Asset load_fbx_obj_file(const std::string& path);
// From memory: `name` picks the format by extension (and names the file in messages); external files (OBJ .mtl, textures) are looked for in
// `base_dir` when it is not empty.
gltf::Asset load_fbx_obj_memory(const void* data, size_t size, const std::string& name, const std::string& base_dir = "");

}  // namespace ignis
