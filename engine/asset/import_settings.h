// Import settings: how a model file is turned into engine assets (docs/IMPORTING.md). They live next to the source in a small JSON sidecar,
// `<file>.import.json`, so the editor, a reimport and a script loading the model at run time all get the same result:
//
//   { "format": "ignis-import", "version": 1, "scale": 0.01, "up_axis": "z", "flip_v": false, "normals": "smooth",
//     "materials": true, "animations": true, "cameras_lights": true }
//
// Missing keys keep their defaults; a file with no sidecar imports with the defaults (nothing changed).
#pragma once
#include <cstdint>
#include <string>

#include "asset/gltf.h"

namespace ignis {

struct ImportSettings {
  float scale = 1.f;                         // uniform; baked into the vertices, node translations, animation and skins (no scale on the entities)
  enum class Up : uint32_t { Y = 0, Z = 1 };
  Up up_axis = Up::Y;                        // Z: the file is Z-up (Blender / 3ds Max exports without conversion); its roots are turned so +Z becomes +Y
  bool flip_v = false;                       // v -> 1 - v on every UV set
  enum class Normals : uint32_t { Import = 0, Smooth = 1, Flat = 2 };
  Normals normals = Normals::Import;         // Smooth / Flat: recomputed (smooth across UV seams; flat splits every triangle); tangents are dropped
  bool materials = true;                     // false: every primitive uses the default material and no textures are loaded
  bool animations = true;                    // false: the clips are dropped
  bool cameras_lights = true;                // false: cameras and KHR_lights_punctual lights are dropped
  enum class Collision : uint32_t { None = 0, Box = 1, Hull = 2, Decomposed = 3, Mesh = 4 };
  Collision collision = Collision::None;     // a MeshCollider on every unskinned mesh node (physics/mesh_collider.h)
  uint32_t collision_hulls = 8;              // Decomposed: at most this many convex parts (1..32)
  bool lightmap_uvs = false;                 // generate TEXCOORD_1 lightmap UVs (asset/lightmap_uv.h; replaces any in the file)
  uint32_t lightmap_resolution = 256;        // the lightmap size the 2-texel chart padding is planned for (32..4096)
  uint32_t lods = 0;                         // levels of detail to generate per primitive (0..8; asset/mesh_lod.h)
  float lod_reduction = 0.5f;                // triangles kept per level (0.05..0.95)
  float lod_screen_size = 0.4f;              // screen size (sphere diameter / view height) below which LOD 1 is drawn; halves per level
  enum class Compression : uint32_t { None = 0, Fast = 1, High = 2 };
  Compression texture_compression = Compression::None;  // block compression (asset/texture_process.h): Fast BC1/BC3, High BC7; BC5 normals, BC4 occlusion
  uint32_t max_texture_size = 0;             // 0: no limit; else 32..8192, whole mip levels above it are dropped
  bool normal_renormalize = false;           // normal-map mips are renormalised to unit length
  bool operator==(const ImportSettings& o) const;
  bool operator!=(const ImportSettings& o) const { return !(*this == o); }
  bool is_default() const { return *this == ImportSettings{}; }
};

// "<source>.import.json"
std::string import_settings_path(const std::string& source);
// The sidecar of `source` into *out. True when there is one and it parsed; false with *out at the defaults when there is none, and false with *error
// set (and *out at the defaults) when it is malformed.
bool load_import_settings(const std::string& source, ImportSettings* out, std::string* error = nullptr);
// Writes the sidecar (pretty JSON). False and *error on failure.
bool save_import_settings(const std::string& source, const ImportSettings& s, std::string* error = nullptr);
std::string import_settings_to_json(const ImportSettings& s);
bool import_settings_from_json(const std::string& text, ImportSettings* out, std::string* error = nullptr);

// Applies the settings to a loaded asset in place (what load_model() does after loading).
void apply_import_settings(gltf::Asset& a, const ImportSettings& s);

// The MeshColliderKind (physics/physics.h) to give imported mesh nodes, or -1 for none (InstantiateOptions::mesh_collider).
inline int mesh_collider_kind(const ImportSettings& s) { return s.collision == ImportSettings::Collision::None ? -1 : int(s.collision) - 1; }

// Loads a model with its sidecar applied. `used` (optional) receives the settings; `warning` (optional) gets a message when the sidecar was
// malformed and the defaults were used. Throws what gltf::load_file throws.
gltf::Asset load_model(const std::string& path, ImportSettings* used = nullptr, std::string* warning = nullptr);

}  // namespace ignis
