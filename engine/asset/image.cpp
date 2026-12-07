#include "asset/image.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 16384
#include <stb_image.h>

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

}  // namespace ignis
