// Texture processing at import: size limit, mip chain, normal-map renormalisation and block compression (bc7enc / rgbcx).
//
// What each texture becomes depends on how materials use it (TextureUse) and on the compression level:
//   use        Fast                        High
//   Color      BC1 (opaque) / BC3 (alpha)  BC7          sRGB (base colour, emissive)
//   Linear     BC1 / BC3                   BC7          metal-roughness and other packed data
//   Normal     BC5                         BC5          tangent-space normals: x, y kept, z rebuilt in the shader
//   Mask       BC4                         BC4          one channel (occlusion: red)
// Only textures whose (size-limited) top level is a multiple of 4 on both sides are compressed: D3D12 needs whole blocks there. Others stay RGBA8.
#pragma once
#include <cstdint>
#include <string>

#include "render/scene_assets.h"

namespace ignis {

enum class TextureUse : uint8_t { Color = 0, Linear = 1, Normal = 2, Mask = 3 };
enum class TextureCompression : uint8_t { None = 0, Fast = 1, High = 2 };

struct TextureProcessOptions {
  TextureUse use = TextureUse::Color;
  TextureCompression compression = TextureCompression::None;
  uint32_t max_size = 0;           // 0: no limit; else the largest side of the top level (whole mip levels are dropped, so the result is <= max_size)
  bool renormalize = false;        // Normal: every mip texel is a unit vector again (box filtering shortens them)
};

// Builds the texture from RGBA8 pixels (sRGB when use == Color).
TextureData process_texture(const uint8_t* rgba, uint32_t width, uint32_t height, const TextureProcessOptions& opt);

// Compresses an RGBA8 texture's existing levels in place to `format` (BC1..BC7). False (unchanged) for half-float textures, a top level that is
// not a multiple of 4, or format RGBA8.
bool compress_texture(TextureData& t, TextureFormat format);

// The format process_texture picks (RGBA8 when the compression is None). `has_alpha`: any texel below 255.
TextureFormat pick_format(TextureUse use, TextureCompression c, bool has_alpha);

}  // namespace ignis
