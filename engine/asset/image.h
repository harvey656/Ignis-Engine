// Image decoding (PNG, JPEG, ... via stb_image) for glTF images.
#pragma once
#include <cstdint>
#include <vector>

#include "asset/gltf.h"

namespace ignis {

struct DecodedImage {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba;  // 8-bit RGBA, row 0 = top
};

// Throws gltf::GltfError on undecodable data or absurd dimensions (> 16384 per side).
DecodedImage decode_image(const uint8_t* data, size_t size);
inline DecodedImage decode_image(const gltf::Image& img) { return decode_image(img.data.data(), img.data.size()); }

}  // namespace ignis
