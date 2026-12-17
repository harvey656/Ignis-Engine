#include "asset/image.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 16384
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include <cstdlib>

#include <fstream>
#include <iterator>

namespace ignis {

DecodedImage decode_image(const uint8_t* data, size_t size) {
  if (!data || size == 0 || size > size_t(0x7fffffff)) throw gltf::GltfError("image: empty or oversized data");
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
  if (!stbi_is_hdr_from_memory(data, int(size))) throw gltf::GltfError("hdr: not a Radiance .hdr image");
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
