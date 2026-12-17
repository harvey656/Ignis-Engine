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

// Loads a model with its sidecar applied. `used` (optional) receives the settings; `warning` (optional) gets a message when the sidecar was
// malformed and the defaults were used. Throws what gltf::load_file throws.
gltf::Asset load_model(const std::string& path, ImportSettings* used = nullptr, std::string* warning = nullptr);

}  // namespace ignis
