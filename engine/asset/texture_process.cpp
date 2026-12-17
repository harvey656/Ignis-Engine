#include "asset/texture_process.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

#include "bc7enc.h"
#include "rgbcx.h"

namespace ignis {

namespace {

void init_encoders() {
  static std::once_flag once;
  std::call_once(once, [] {
    rgbcx::init();
    bc7enc_compress_block_init();
  });
}

void renormalize_level(std::vector<uint8_t>& px) {
  for (size_t i = 0; i + 3 < px.size(); i += 4) {
    float v[3];
    for (int c = 0; c < 3; ++c) v[c] = px[i + size_t(c)] / 127.5f - 1.f;
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l < 1e-6f) { v[0] = v[1] = 0.f; v[2] = 1.f; }
    else for (float& c : v) c /= l;
    for (int c = 0; c < 3; ++c) px[i + size_t(c)] = uint8_t(std::clamp(std::lround((v[c] * 0.5f + 0.5f) * 255.f), 0l, 255l));
  }
}

}  // namespace

TextureFormat pick_format(TextureUse use, TextureCompression c, bool has_alpha) {
  if (c == TextureCompression::None) return TextureFormat::RGBA8;
  switch (use) {
    case TextureUse::Normal: return TextureFormat::BC5;
    case TextureUse::Mask: return TextureFormat::BC4;
    case TextureUse::Color:
    case TextureUse::Linear: return c == TextureCompression::High ? TextureFormat::BC7 : (has_alpha ? TextureFormat::BC3 : TextureFormat::BC1);
  }
  return TextureFormat::RGBA8;
}

bool compress_texture(TextureData& t, TextureFormat format) {
  if (format == TextureFormat::RGBA8 || t.half_float || is_block_compressed(t.format) || t.mips.empty() || t.width % 4 || t.height % 4) return false;
  for (size_t l = 0; l < t.mips.size(); ++l)
    if (t.mips[l].size() != size_t(t.mip_width(l)) * t.mip_height(l) * 4) return false;
  init_encoders();
  bc7enc_compress_block_params bc7;
  bc7enc_compress_block_params_init(&bc7);
  if (!t.srgb) bc7enc_compress_block_params_init_linear_weights(&bc7);
  const uint32_t bb = texture_block_bytes(format);
  for (size_t l = 0; l < t.mips.size(); ++l) {
    const uint32_t w = t.mip_width(l), h = t.mip_height(l), bw = (w + 3) / 4, bh = (h + 3) / 4;
    std::vector<uint8_t> out(size_t(bw) * bh * bb);
    const std::vector<uint8_t>& src = t.mips[l];
    for (uint32_t by = 0; by < bh; ++by)
      for (uint32_t bx = 0; bx < bw; ++bx) {
        uint8_t px[64];
        for (uint32_t y = 0; y < 4; ++y)
          for (uint32_t x = 0; x < 4; ++x) {   // levels smaller than a block repeat their edge texels
            const uint32_t X = std::min(bx * 4 + x, w - 1), Y = std::min(by * 4 + y, h - 1);
            std::memcpy(&px[(y * 4 + x) * 4], &src[(size_t(Y) * w + X) * 4], 4);
          }
        uint8_t* dst = out.data() + (size_t(by) * bw + bx) * bb;
        switch (format) {
          case TextureFormat::BC1: rgbcx::encode_bc1(rgbcx::MAX_LEVEL / 2, dst, px, false, false); break;
          case TextureFormat::BC3: rgbcx::encode_bc3(rgbcx::MAX_LEVEL / 2, dst, px); break;
          case TextureFormat::BC4: rgbcx::encode_bc4(dst, px, 4); break;
          case TextureFormat::BC5: rgbcx::encode_bc5(dst, px, 0, 1, 4); break;
          case TextureFormat::BC7: bc7enc_compress_block(dst, px, &bc7); break;
          case TextureFormat::RGBA8: break;
        }
      }
    t.mips[l].swap(out);
  }
  t.format = format;
  if (format == TextureFormat::BC4 || format == TextureFormat::BC5) t.srgb = false;
  ++t.revision;
  return true;
}

TextureData process_texture(const uint8_t* rgba, uint32_t width, uint32_t height, const TextureProcessOptions& opt) {
  TextureData t = make_texture(rgba, width, height, opt.use == TextureUse::Color);
  if (opt.max_size > 0) {   // drop whole levels from the top
    size_t drop = 0;
    while (drop + 1 < t.mips.size() && std::max(t.mip_width(drop), t.mip_height(drop)) > opt.max_size) ++drop;
    if (drop > 0) {
      const uint32_t w = t.mip_width(drop), h = t.mip_height(drop);
      t.mips.erase(t.mips.begin(), t.mips.begin() + std::ptrdiff_t(drop));
      t.width = w;
      t.height = h;
    }
  }
  if (opt.use == TextureUse::Normal && opt.renormalize)
    for (size_t l = 1; l < t.mips.size(); ++l) renormalize_level(t.mips[l]);
  if (opt.compression != TextureCompression::None && t.width % 4 == 0 && t.height % 4 == 0) {
    bool alpha = false;
    for (size_t i = 3; i < t.mips[0].size() && !alpha; i += 4) alpha = t.mips[0][i] < 255;
    compress_texture(t, pick_format(opt.use, opt.compression, alpha));
  }
  return t;
}

}  // namespace ignis
