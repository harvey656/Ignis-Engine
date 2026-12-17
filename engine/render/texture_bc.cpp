#include "render/texture_bc.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#define BCDEC_STATIC
#define BCDEC_BC4BC5_PRECISE
#define BCDEC_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "bcdec.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace ignis {

std::vector<uint8_t> decode_bc_level(const TextureData& t, size_t level) {
  if (level >= t.mips.size()) return {};
  const uint32_t w = t.mip_width(level), h = t.mip_height(level);
  if (!is_block_compressed(t.format)) {
    if (t.half_float || t.mips[level].size() != size_t(w) * h * 4) return {};
    return t.mips[level];
  }
  if (t.mips[level].size() != t.level_bytes(level)) return {};
  const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bb = texture_block_bytes(t.format);
  std::vector<uint8_t> out(size_t(w) * h * 4);
  for (uint32_t by = 0; by < bh; ++by)
    for (uint32_t bx = 0; bx < bw; ++bx) {
      const uint8_t* b = t.mips[level].data() + (size_t(by) * bw + bx) * bb;
      uint8_t px[16 * 4];
      switch (t.format) {
        case TextureFormat::BC1: bcdec_bc1(b, px, 16); break;
        case TextureFormat::BC3: bcdec_bc3(b, px, 16); break;
        case TextureFormat::BC7: bcdec_bc7(b, px, 16); break;
        case TextureFormat::BC4: {
          uint8_t r[16];
          bcdec_bc4(b, r, 4, 0);
          for (int i = 0; i < 16; ++i) { px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = r[i]; px[i * 4 + 3] = 255; }
          break;
        }
        case TextureFormat::BC5: {
          uint8_t rg[32];
          bcdec_bc5(b, rg, 8, 0);
          for (int i = 0; i < 16; ++i) {
            const float x = rg[i * 2] / 127.5f - 1.f, y = rg[i * 2 + 1] / 127.5f - 1.f;
            const float z = std::sqrt(std::max(1.f - x * x - y * y, 0.f));
            px[i * 4] = rg[i * 2];
            px[i * 4 + 1] = rg[i * 2 + 1];
            px[i * 4 + 2] = uint8_t(std::lround((z * 0.5f + 0.5f) * 255.f));
            px[i * 4 + 3] = 255;
          }
          break;
        }
        case TextureFormat::RGBA8: break;
      }
      for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 4; ++x) {
          const uint32_t X = bx * 4 + x, Y = by * 4 + y;
          if (X < w && Y < h) std::memcpy(&out[(size_t(Y) * w + X) * 4], &px[(y * 4 + x) * 4], 4);
        }
    }
  return out;
}

TextureData decode_bc_texture(const TextureData& t) {
  if (!is_block_compressed(t.format)) return t;
  TextureData o;
  o.width = t.width;
  o.height = t.height;
  o.srgb = t.srgb && t.format != TextureFormat::BC4 && t.format != TextureFormat::BC5;
  o.revision = t.revision;
  for (size_t l = 0; l < t.mips.size(); ++l) o.mips.push_back(decode_bc_level(t, l));
  return o;
}

}  // namespace ignis
