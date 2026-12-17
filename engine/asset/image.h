// Image decoding (PNG, JPEG, ... via stb_image) for glTF images.
#pragma once
#include <cstdint>
#include <vector>

#include <memory>
#include <string>

#include "asset/gltf.h"
#include "render/env_map.h"

namespace ignis {

struct DecodedImage {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba;  // 8-bit RGBA, row 0 = top
};

// Throws gltf::GltfError on undecodable data or absurd dimensions (> 16384 per side).
DecodedImage decode_image(const uint8_t* data, size_t size);
inline DecodedImage decode_image(const gltf::Image& img) { return decode_image(img.data.data(), img.data.size()); }

// 8-bit RGBA (row 0 = top) -> PNG file bytes (deflate-compressed); empty for no pixels or sides over 16384.
std::vector<uint8_t> encode_png(const uint8_t* rgba, uint32_t width, uint32_t height);

struct DecodedHdr {
  uint32_t width = 0, height = 0;
  std::vector<float> rgb;  // linear float RGB, row 0 = top
};
// Radiance .hdr (RGBE) -> float RGB. Throws gltf::GltfError if it is not a decodable HDR image.
DecodedHdr decode_hdr(const uint8_t* data, size_t size);

// Reads a Radiance .hdr file and builds the prefiltered environment map (render/env_map.h). Throws gltf::GltfError.
std::shared_ptr<EnvironmentMap> load_environment_file(const std::string& path);

}  // namespace ignis
