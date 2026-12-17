// Image containers beyond what stb_image reads: DDS, KTX2 and OpenEXR (plus sniffing for all of them). decode_image() and decode_hdr()
// (asset/image.h) call these, so textures, sprites, thumbnails and environment maps take every format; see docs/IMPORTING.md#images.
//
//   DDS   legacy (bit-mask RGB / luminance / alpha, DXT1-5, ATI1/ATI2, D3DFMT float codes) and DX10 headers: 8-bit RGBA / BGRA / R / RG / A,
//         16-bit RGBA, 5-6-5 / 5-5-5-1 / 4-4-4-4, 10-10-10-2, 11-11-10 float, half and float RGBA / RGB / R, BC1-BC7 (BC6H as float).
//   KTX2  the same formats by VkFormat; no supercompression or zlib. Basis Universal (ETC1S / UASTC) and Zstandard are refused.
//   EXR   scanline or tiled, every compression tinyexr reads; channels R G B A (or Y).
// Only the first image is read: mip 0 of the first array layer, cube face (+X) and depth slice. Sides over 16384 are refused.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ignis {

enum class ImageContainer { Unknown, Png, Jpeg, Gif, Bmp, Psd, Hdr, Dds, Ktx2, Exr };

ImageContainer sniff_image(const uint8_t* data, size_t size);   // by content (TGA has no signature: Unknown)
const char* image_container_name(ImageContainer c);           // "png", "dds", ...; "" for Unknown
const char* image_mime(ImageContainer c);                     // "image/png", "image/vnd-ms.dds", "image/ktx2", "image/x-exr", ...; "" for Unknown

// Extensions the importer reads as images (lower case, with the dot): .png .jpg .jpeg .tga .bmp .gif .psd .hdr .dds .ktx2 .exr
bool is_image_file(const std::string& path);
// Extensions usable as environment maps (float images): .hdr .exr, and .dds / .ktx2 holding float or BC6H data.
bool is_environment_file(const std::string& path);

// A decoded image from one of the containers above: either 8-bit RGBA or linear float RGBA (row 0 = top).
struct RawImage {
  uint32_t width = 0, height = 0;
  bool is_float = false;
  bool srgb = false;           // the file says its 8-bit data is sRGB (DDS / KTX2 *_SRGB formats); informational
  std::vector<uint8_t> rgba8;  // is_float == false
  std::vector<float> rgbaf;    // is_float == true
  std::string format;          // what was read, e.g. "BC7", "RGBA16F", "EXR half"
};

// DDS, KTX2 or EXR bytes -> RawImage. Throws gltf::GltfError with the reason (unsupported format, truncated, too large).
RawImage decode_dds(const uint8_t* data, size_t size);
RawImage decode_ktx2(const uint8_t* data, size_t size);
RawImage decode_exr(const uint8_t* data, size_t size);
// Dispatches on sniff_image(); throws for anything that is not DDS, KTX2 or EXR.
RawImage decode_container(const uint8_t* data, size_t size);

// Float -> 8-bit: clamped to 0..1 and sRGB-encoded (float images are linear; the renderer decodes colour textures as sRGB).
std::vector<uint8_t> float_to_srgb8(const float* rgba, size_t pixels);

}  // namespace ignis
