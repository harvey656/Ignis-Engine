// Image decoding for textures and environment maps: PNG, JPEG, TGA, BMP, GIF, PSD (stb_image) and DDS, KTX2, OpenEXR (asset/image_formats.h).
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

// Throws gltf::GltfError on undecodable data or absurd dimensions (> 16384 per side). Float images (EXR, float DDS / KTX2) come back
// clamped to 0..1 and sRGB-encoded; single-channel data becomes grey, two-channel data (BC5, RG8) a normal map with z rebuilt.
DecodedImage decode_image(const uint8_t* data, size_t size);
inline DecodedImage decode_image(const gltf::Image& img) { return decode_image(img.data.data(), img.data.size()); }

// 8-bit RGBA (row 0 = top) -> PNG file bytes (deflate-compressed); empty for no pixels or sides over 16384.
// Reads and decodes an image file into 8-bit RGBA (row 0 at the top); false (nothing written) if it cannot be read or decoded.
bool load_image_rgba(const std::string& path, std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height);
std::vector<uint8_t> encode_png(const uint8_t* rgba, uint32_t width, uint32_t height);

struct DecodedHdr {
  uint32_t width = 0, height = 0;
  std::vector<float> rgb;  // linear float RGB, row 0 = top
};
// Radiance .hdr, OpenEXR, or DDS / KTX2 holding float or BC6H data -> linear float RGB. Throws gltf::GltfError otherwise.
DecodedHdr decode_hdr(const uint8_t* data, size_t size);

// Reads a float image file (.hdr, .exr, float .dds / .ktx2) and builds the prefiltered environment map (render/env_map.h). Throws gltf::GltfError.
std::shared_ptr<EnvironmentMap> load_environment_file(const std::string& path);

}  // namespace ignis
