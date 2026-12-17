#include "asset/image.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 16384
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include <algorithm>
#include <cstdlib>

#include "asset/image_formats.h"

#include <fstream>
#include <iterator>

namespace ignis {

DecodedImage decode_image(const uint8_t* data, size_t size) {
  if (!data || size == 0 || size > size_t(0x7fffffff)) throw gltf::GltfError("image: empty or oversized data");
  switch (sniff_image(data, size)) {
    case ImageContainer::Dds: case ImageContainer::Ktx2: case ImageContainer::Exr: {
      RawImage r = decode_container(data, size);
      DecodedImage out;
      out.width = r.width;
      out.height = r.height;
      out.rgba = r.is_float ? float_to_srgb8(r.rgbaf.data(), size_t(r.width) * r.height) : std::move(r.rgba8);
      return out;
    }
    default: break;   // PNG, JPEG, TGA, BMP, GIF, PSD, HDR (tone-mapped), PNM, PIC: stb_image
  }
  int w = 0, h = 0, comp = 0;
  stbi_uc* px = stbi_load_from_memory(data, int(size), &w, &h, &comp, 4);
  if (!px) throw gltf::GltfError(std::string("image: cannot decode (") + stbi_failure_reason() + ")");
  DecodedImage out;
  out.width = uint32_t(w);
  out.height = uint32_t(h);
  out.rgba.assign(px, px + size_t(w) * size_t(h) * 4);
  stbi_image_free(px);
  return out;
}

std::vector<uint8_t> encode_png(const uint8_t* rgba, uint32_t width, uint32_t height) {
  std::vector<uint8_t> out;
  if (!rgba || width == 0 || height == 0 || width > 16384 || height > 16384) return out;
  int len = 0;
  unsigned char* png = stbi_write_png_to_mem(rgba, int(width * 4), int(width), int(height), 4, &len);
  if (!png) return out;
  out.assign(png, png + len);
  std::free(png);
  return out;
}

DecodedHdr decode_hdr(const uint8_t* data, size_t size) {
  if (!data || size == 0 || size > size_t(0x7fffffff)) throw gltf::GltfError("hdr: empty or oversized data");
  const ImageContainer kind = sniff_image(data, size);
  if (kind == ImageContainer::Dds || kind == ImageContainer::Ktx2 || kind == ImageContainer::Exr) {
    RawImage r = decode_container(data, size);
    if (!r.is_float) throw gltf::GltfError(std::string("hdr: this ") + image_container_name(kind) + " holds 8-bit " + r.format + " data, not a float image");
    DecodedHdr out;
    out.width = r.width;
    out.height = r.height;
    out.rgb.resize(size_t(r.width) * r.height * 3);
    for (size_t i = 0; i < size_t(r.width) * r.height; ++i)
      for (int c = 0; c < 3; ++c) out.rgb[i * 3 + size_t(c)] = std::max(0.f, r.rgbaf[i * 4 + size_t(c)]);
    return out;
  }
  if (!stbi_is_hdr_from_memory(data, int(size))) throw gltf::GltfError("hdr: not a Radiance .hdr, OpenEXR or float DDS / KTX2 image");
  int w = 0, h = 0, comp = 0;
  float* px = stbi_loadf_from_memory(data, int(size), &w, &h, &comp, 3);
  if (!px) throw gltf::GltfError(std::string("hdr: cannot decode (") + stbi_failure_reason() + ")");
  DecodedHdr out;
  out.width = uint32_t(w);
  out.height = uint32_t(h);
  out.rgb.assign(px, px + size_t(w) * size_t(h) * 3);
  stbi_image_free(px);
  return out;
}

std::shared_ptr<EnvironmentMap> load_environment_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw gltf::GltfError("cannot open " + path);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  DecodedHdr img = decode_hdr(bytes.data(), bytes.size());
  const size_t slash = path.find_last_of("/\\");
  const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
  try {
    return make_environment_map(img.rgb.data(), img.width, img.height, name);
  } catch (const std::exception& e) {
    throw gltf::GltfError(std::string("environment ") + name + ": " + e.what());
  }
}

}  // namespace ignis

namespace ignis {
bool load_image_rgba(const std::string& path, std::vector<uint8_t>* rgba, uint32_t* width, uint32_t* height) {
  std::ifstream f(path, std::ios::binary);
  if (!f || !rgba || !width || !height) return false;
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  try {
    DecodedImage img = decode_image(bytes.data(), bytes.size());
    *rgba = std::move(img.rgba);
    *width = img.width;
    *height = img.height;
    return true;
  } catch (const std::exception&) {
    return false;
  }
}
}  // namespace ignis
