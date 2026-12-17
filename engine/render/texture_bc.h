// Decoding block-compressed textures (TextureData::format BC1-BC7) back to RGBA8, for devices that cannot sample BC formats and for CPU-side
// readers (thumbnails, exports, tests). BC4 decodes to (r, r, r, 255); BC5 to (r, g, z, 255) with z rebuilt from x and y as the shaders do.
#pragma once
#include "render/scene_assets.h"

namespace ignis {

// The same texture as RGBA8 (every level). An RGBA8 or half-float texture is returned unchanged.
TextureData decode_bc_texture(const TextureData& t);
// One level as RGBA8 (mip_width(level) * mip_height(level) * 4 bytes); empty for a level that is missing or has the wrong size.
std::vector<uint8_t> decode_bc_level(const TextureData& t, size_t level);

}  // namespace ignis
