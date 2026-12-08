// Particle sprites: an image file as a SceneAssets material (clamped, unlit, alpha-blended) the particle renderer samples.
#pragma once
#include <string>

#include "render/scene_assets.h"

namespace ignis {

// Decodes an image file (PNG, JPEG, ...), appends it to `assets` as a texture plus a material using it, and returns the material index
// (kNoAsset + *err if the file cannot be read or decoded). Call SceneRenderer::sync() after appending.
uint32_t add_sprite_material(SceneAssets& assets, const std::string& path, std::string* err = nullptr);

}  // namespace ignis
