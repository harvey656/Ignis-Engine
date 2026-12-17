// DDS, KTX2 and OpenEXR readers; see image_formats.h.
#include "asset/image_formats.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>

#include "asset/gltf.h"

#define BCDEC_STATIC
#define BCDEC_BC4BC5_PRECISE
#define BCDEC_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wpedantic"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "bcdec.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "tinyexr.h"

// miniz (built with tinyexr) inflates KTX2 levels with zlib supercompression.
#include "miniz.h"

namespace ignis {

namespace {

constexpr uint32_t kMaxSide = 16384;

[[noreturn]] void fail(const std::string& what) { throw gltf::GltfError(what); }

uint32_t rd32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t rd64(const uint8_t* p) { return uint64_t(rd32(p)) | uint64_t(rd32(p + 4)) << 32; }
uint16_t rd16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

float half_to_float(uint16_t h) {
  const uint32_t s = (h >> 15) & 1u, e = (h >> 10) & 31u, m = h & 1023u;
  float v;
  if (e == 0) v = std::ldexp(float(m), -24);
  else if (e == 31) v = m ? 0.f : 65504.f;   // NaN -> 0, infinity -> the largest half
  else v = std::ldexp(float(m | 1024u), int(e) - 25);
  return s ? -v : v;
}

// unsigned small floats of R11G11B10F: 5-bit exponent, 6 or 5-bit mantissa
float ufloat_to_float(uint32_t v, int mbits) {
  const uint32_t e = v >> mbits, m = v & ((1u << mbits) - 1u);
  if (e == 0) return std::ldexp(float(m), -14 - mbits);
  if (e == 31) return m ? 0.f : 65504.f;
  return std::ldexp(float(m | (1u << mbits)), int(e) - 15 - mbits);
}

float finite_or_zero(float f) { return std::isfinite(f) ? f : 0.f; }

enum class PF {
  None, RGBA8, BGRA8, BGRX8, R8, RG8, A8, RGBA16, RGBA16F, RGBA32F, RGB32F, R16F, R32F, RG16F, RG32F, RGB10A2, R11G11B10F,
  B5G6R5, B5G5R5A1, B4G4R4A4, BC1, BC1RGB, BC2, BC3, BC4, BC4S, BC5, BC5S, BC6HU, BC6HS, BC7, Masked
};

struct Masks {   // legacy DDS pixel formats described by bit masks
  uint32_t bits = 0, r = 0, g = 0, b = 0, a = 0;
  bool luminance = false, alpha_only = false;
};

const char* pf_name(PF f) {
  switch (f) {
    case PF::RGBA8: return "RGBA8"; case PF::BGRA8: return "BGRA8"; case PF::BGRX8: return "BGRX8"; case PF::R8: return "R8";
    case PF::RG8: return "RG8"; case PF::A8: return "A8"; case PF::RGBA16: return "RGBA16"; case PF::RGBA16F: return "RGBA16F";
    case PF::RGBA32F: return "RGBA32F"; case PF::RGB32F: return "RGB32F"; case PF::R16F: return "R16F"; case PF::R32F: return "R32F";
    case PF::RG16F: return "RG16F"; case PF::RG32F: return "RG32F"; case PF::RGB10A2: return "RGB10A2"; case PF::R11G11B10F: return "R11G11B10F";
    case PF::B5G6R5: return "B5G6R5"; case PF::B5G5R5A1: return "B5G5R5A1"; case PF::B4G4R4A4: return "B4G4R4A4";
    case PF::BC1: case PF::BC1RGB: return "BC1"; case PF::BC2: return "BC2"; case PF::BC3: return "BC3"; case PF::BC4: return "BC4";
    case PF::BC4S: return "BC4 signed"; case PF::BC5: return "BC5"; case PF::BC5S: return "BC5 signed"; case PF::BC6HU: return "BC6H";
    case PF::BC6HS: return "BC6H signed"; case PF::BC7: return "BC7"; case PF::Masked: return "bit-mask RGB"; default: return "?";
  }
}

int block_bytes(PF f) {   // 0 for pixel formats
  switch (f) {
    case PF::BC1: case PF::BC1RGB: case PF::BC4: case PF::BC4S: return 8;
    case PF::BC2: case PF::BC3: case PF::BC5: case PF::BC5S: case PF::BC6HU: case PF::BC6HS: case PF::BC7: return 16;
    default: return 0;
  }
}

int pixel_bytes(PF f, const Masks& m) {
  switch (f) {
    case PF::R8: case PF::A8: return 1;
    case PF::RG8: case PF::R16F: case PF::B5G6R5: case PF::B5G5R5A1: case PF::B4G4R4A4: return 2;
    case PF::RGBA8: case PF::BGRA8: case PF::BGRX8: case PF::R32F: case PF::RG16F: case PF::RGB10A2: case PF::R11G11B10F: return 4;
    case PF::RGBA16: case PF::RGBA16F: case PF::RG32F: return 8;
    case PF::RGB32F: return 12;
    case PF::RGBA32F: return 16;
    case PF::Masked: return int(m.bits / 8);
    default: return 0;
  }
}

bool is_float_pf(PF f) {
  switch (f) {
    case PF::RGBA16F: case PF::RGBA32F: case PF::RGB32F: case PF::R16F: case PF::R32F: case PF::RG16F: case PF::RG32F:
    case PF::R11G11B10F: case PF::BC6HU: case PF::BC6HS: return true;
    default: return false;
  }
}

// bytes of the first image (mip 0) of `f` at w x h; 0 on overflow
uint64_t image_bytes(PF f, const Masks& m, uint32_t w, uint32_t h) {
  if (const int bb = block_bytes(f)) return uint64_t((w + 3) / 4) * ((h + 3) / 4) * uint64_t(bb);
  return uint64_t(w) * h * uint64_t(pixel_bytes(f, m));
}

void check_size(uint32_t w, uint32_t h, const char* what) {
  if (w == 0 || h == 0) fail(std::string(what) + ": empty image");
  if (w > kMaxSide || h > kMaxSide) fail(std::string(what) + ": image of " + std::to_string(w) + "x" + std::to_string(h) + " is larger than 16384 per side");
}

// two-channel data (BC5, RG8): x and y of a tangent-space normal; z is rebuilt so it can be used as a normal map
uint8_t rebuild_z(uint8_t x, uint8_t y) {
  const float nx = x / 127.5f - 1.f, ny = y / 127.5f - 1.f;
  const float nz = std::sqrt(std::max(0.f, 1.f - nx * nx - ny * ny));
  return uint8_t(std::lround((nz * 0.5f + 0.5f) * 255.f));
}

uint8_t mask_channel(uint32_t px, uint32_t mask, uint8_t none) {
  if (!mask) return none;
  int shift = 0;
  while (!((mask >> shift) & 1u)) ++shift;
  const uint32_t maxv = mask >> shift;
  return uint8_t(std::lround(double((px & mask) >> shift) * 255.0 / double(maxv)));
}

RawImage decode_pixels(PF f, const Masks& mk, const uint8_t* src, size_t avail, uint32_t w, uint32_t h, const char* what) {
  check_size(w, h, what);
  const uint64_t need = image_bytes(f, mk, w, h);
  if (need == 0) fail(std::string(what) + ": unsupported pixel format");
  if (need > avail) fail(std::string(what) + ": truncated (" + pf_name(f) + " " + std::to_string(w) + "x" + std::to_string(h) + " needs " + std::to_string(need) + " bytes, " + std::to_string(avail) + " left)");
  RawImage out;
  out.width = w;
  out.height = h;
  out.format = pf_name(f);
  out.is_float = is_float_pf(f);
  const size_t n = size_t(w) * h;
  if (out.is_float) out.rgbaf.assign(n * 4, 0.f);
  else out.rgba8.assign(n * 4, 0);

  if (const int bb = block_bytes(f)) {
    const uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    uint8_t blk8[4 * 4 * 4];
    float blkf[4 * 4 * 3];
    for (uint32_t by = 0; by < bh; ++by)
      for (uint32_t bx = 0; bx < bw; ++bx) {
        const uint8_t* b = src + (size_t(by) * bw + bx) * size_t(bb);
        switch (f) {
          case PF::BC1: case PF::BC1RGB: bcdec_bc1(b, blk8, 16); break;
          case PF::BC2: bcdec_bc2(b, blk8, 16); break;
          case PF::BC3: bcdec_bc3(b, blk8, 16); break;
          case PF::BC7: bcdec_bc7(b, blk8, 16); break;
          case PF::BC4: {
            uint8_t r[16];
            bcdec_bc4(b, r, 4, 0);
            for (int i = 0; i < 16; ++i) { blk8[i * 4] = blk8[i * 4 + 1] = blk8[i * 4 + 2] = r[i]; blk8[i * 4 + 3] = 255; }
            break;
          }
          case PF::BC4S: {
            float r[16];
            bcdec_bc4_float(b, r, 4, 1);
            for (int i = 0; i < 16; ++i) { const uint8_t v = uint8_t(std::lround((std::clamp(r[i], -1.f, 1.f) * 0.5f + 0.5f) * 255.f)); blk8[i * 4] = blk8[i * 4 + 1] = blk8[i * 4 + 2] = v; blk8[i * 4 + 3] = 255; }
            break;
          }
          case PF::BC5: case PF::BC5S: {
            uint8_t rg[32];
            if (f == PF::BC5) bcdec_bc5(b, rg, 8, 0);
            else {
              float rgf[32];
              bcdec_bc5_float(b, rgf, 8, 1);
              for (int i = 0; i < 32; ++i) rg[i] = uint8_t(std::lround((std::clamp(rgf[i], -1.f, 1.f) * 0.5f + 0.5f) * 255.f));
            }
            for (int i = 0; i < 16; ++i) { blk8[i * 4] = rg[i * 2]; blk8[i * 4 + 1] = rg[i * 2 + 1]; blk8[i * 4 + 2] = rebuild_z(rg[i * 2], rg[i * 2 + 1]); blk8[i * 4 + 3] = 255; }
            break;
          }
          case PF::BC6HU: case PF::BC6HS: bcdec_bc6h_float(b, blkf, 12, f == PF::BC6HS ? 1 : 0); break;
          default: break;
        }
        for (uint32_t y = 0; y < 4; ++y)
          for (uint32_t x = 0; x < 4; ++x) {
            const uint32_t px = bx * 4 + x, py = by * 4 + y;
            if (px >= w || py >= h) continue;
            const size_t o = (size_t(py) * w + px) * 4;
            if (out.is_float) {
              for (int c = 0; c < 3; ++c) out.rgbaf[o + size_t(c)] = finite_or_zero(blkf[(y * 4 + x) * 3 + uint32_t(c)]);
              out.rgbaf[o + 3] = 1.f;
            } else {
              std::memcpy(&out.rgba8[o], &blk8[(y * 4 + x) * 4], 4);
              if (f == PF::BC1RGB) out.rgba8[o + 3] = 255;
            }
          }
      }
    return out;
  }

  const int pb = pixel_bytes(f, mk);
  for (size_t i = 0; i < n; ++i) {
    const uint8_t* p = src + i * size_t(pb);
    uint8_t* o8 = out.is_float ? nullptr : &out.rgba8[i * 4];
    float* of = out.is_float ? &out.rgbaf[i * 4] : nullptr;
    auto set8 = [&](uint8_t r, uint8_t g, uint8_t b, uint8_t a) { o8[0] = r; o8[1] = g; o8[2] = b; o8[3] = a; };
    auto setf = [&](float r, float g, float b, float a) { of[0] = finite_or_zero(r); of[1] = finite_or_zero(g); of[2] = finite_or_zero(b); of[3] = finite_or_zero(a); };
    switch (f) {
      case PF::RGBA8: set8(p[0], p[1], p[2], p[3]); break;
      case PF::BGRA8: set8(p[2], p[1], p[0], p[3]); break;
      case PF::BGRX8: set8(p[2], p[1], p[0], 255); break;
      case PF::R8: set8(p[0], p[0], p[0], 255); break;
      case PF::RG8: set8(p[0], p[1], rebuild_z(p[0], p[1]), 255); break;
      case PF::A8: set8(255, 255, 255, p[0]); break;
      case PF::RGBA16: set8(uint8_t(rd16(p) >> 8), uint8_t(rd16(p + 2) >> 8), uint8_t(rd16(p + 4) >> 8), uint8_t(rd16(p + 6) >> 8)); break;
      case PF::B5G6R5: { const uint16_t v = rd16(p); set8(mask_channel(v, 0xF800, 0), mask_channel(v, 0x07E0, 0), mask_channel(v, 0x001F, 0), 255); break; }
      case PF::B5G5R5A1: { const uint16_t v = rd16(p); set8(mask_channel(v, 0x7C00, 0), mask_channel(v, 0x03E0, 0), mask_channel(v, 0x001F, 0), (v & 0x8000) ? 255 : 0); break; }
      case PF::B4G4R4A4: { const uint16_t v = rd16(p); set8(mask_channel(v, 0x0F00, 0), mask_channel(v, 0x00F0, 0), mask_channel(v, 0x000F, 0), mask_channel(v, 0xF000, 255)); break; }
      case PF::RGB10A2: { const uint32_t v = rd32(p); set8(mask_channel(v, 0x3FFu, 0), mask_channel(v, 0xFFC00u, 0), mask_channel(v, 0x3FF00000u, 0), mask_channel(v, 0xC0000000u, 255)); break; }
      case PF::Masked: {
        uint32_t v = 0;
        for (int k = 0; k < pb; ++k) v |= uint32_t(p[k]) << (8 * k);
        if (mk.alpha_only) set8(255, 255, 255, mask_channel(v, mk.a, 255));
        else if (mk.luminance) { const uint8_t l = mask_channel(v, mk.r, 0); set8(l, l, l, mask_channel(v, mk.a, 255)); }
        else set8(mask_channel(v, mk.r, 0), mask_channel(v, mk.g, 0), mask_channel(v, mk.b, 0), mask_channel(v, mk.a, 255));
        break;
      }
      case PF::RGBA16F: setf(half_to_float(rd16(p)), half_to_float(rd16(p + 2)), half_to_float(rd16(p + 4)), half_to_float(rd16(p + 6))); break;
      case PF::RGBA32F: { float v[4]; std::memcpy(v, p, 16); setf(v[0], v[1], v[2], v[3]); break; }
      case PF::RGB32F: { float v[3]; std::memcpy(v, p, 12); setf(v[0], v[1], v[2], 1.f); break; }
      case PF::R16F: { const float r = half_to_float(rd16(p)); setf(r, r, r, 1.f); break; }
      case PF::R32F: { float r; std::memcpy(&r, p, 4); setf(r, r, r, 1.f); break; }
      case PF::RG16F: setf(half_to_float(rd16(p)), half_to_float(rd16(p + 2)), 0.f, 1.f); break;
      case PF::RG32F: { float v[2]; std::memcpy(v, p, 8); setf(v[0], v[1], 0.f, 1.f); break; }
      case PF::R11G11B10F: { const uint32_t v = rd32(p); setf(ufloat_to_float(v & 0x7FF, 6), ufloat_to_float((v >> 11) & 0x7FF, 6), ufloat_to_float(v >> 22, 5), 1.f); break; }
      default: fail(std::string(what) + ": unsupported pixel format");
    }
  }
  return out;
}

PF dxgi_format(uint32_t d, bool* srgb) {
  *srgb = false;
  switch (d) {
    case 2: return PF::RGBA32F;
    case 6: return PF::RGB32F;
    case 10: return PF::RGBA16F;
    case 11: return PF::RGBA16;
    case 16: return PF::RG32F;
    case 24: return PF::RGB10A2;
    case 26: return PF::R11G11B10F;
    case 28: return PF::RGBA8;
    case 29: *srgb = true; return PF::RGBA8;
    case 34: return PF::RG16F;
    case 41: return PF::R32F;
    case 49: return PF::RG8;
    case 54: return PF::R16F;
    case 61: return PF::R8;
    case 65: return PF::A8;
    case 71: return PF::BC1;
    case 72: *srgb = true; return PF::BC1;
    case 74: return PF::BC2;
    case 75: *srgb = true; return PF::BC2;
    case 77: return PF::BC3;
    case 78: *srgb = true; return PF::BC3;
    case 80: return PF::BC4;
    case 81: return PF::BC4S;
    case 83: return PF::BC5;
    case 84: return PF::BC5S;
    case 85: return PF::B5G6R5;
    case 86: return PF::B5G5R5A1;
    case 87: return PF::BGRA8;
    case 88: return PF::BGRX8;
    case 91: *srgb = true; return PF::BGRA8;
    case 93: *srgb = true; return PF::BGRX8;
    case 95: return PF::BC6HU;
    case 96: return PF::BC6HS;
    case 98: return PF::BC7;
    case 99: *srgb = true; return PF::BC7;
    case 115: return PF::B4G4R4A4;
    default: return PF::None;
  }
}

PF vk_format(uint32_t v, bool* srgb) {
  *srgb = false;
  switch (v) {
    case 4: return PF::B5G6R5;   // VK_FORMAT_R5G6B5_UNORM_PACK16: red in the high bits, like DXGI B5G6R5
    case 9: return PF::R8;
    case 15: *srgb = true; return PF::R8;
    case 16: return PF::RG8;
    case 22: *srgb = true; return PF::RG8;
    case 37: return PF::RGBA8;
    case 43: *srgb = true; return PF::RGBA8;
    case 44: return PF::BGRA8;
    case 50: *srgb = true; return PF::BGRA8;
    case 64: return PF::RGB10A2;   // A2B10G10R10_UNORM_PACK32: red in the low bits
    case 76: return PF::R16F;
    case 83: return PF::RG16F;
    case 91: return PF::RGBA16;
    case 97: return PF::RGBA16F;
    case 100: return PF::R32F;
    case 103: return PF::RG32F;
    case 106: return PF::RGB32F;
    case 109: return PF::RGBA32F;
    case 122: return PF::R11G11B10F;   // B10G11R11_UFLOAT_PACK32: red in the low bits
    case 131: return PF::BC1RGB;
    case 132: *srgb = true; return PF::BC1RGB;
    case 133: return PF::BC1;
    case 134: *srgb = true; return PF::BC1;
    case 135: return PF::BC2;
    case 136: *srgb = true; return PF::BC2;
    case 137: return PF::BC3;
    case 138: *srgb = true; return PF::BC3;
    case 139: return PF::BC4;
    case 140: return PF::BC4S;
    case 141: return PF::BC5;
    case 142: return PF::BC5S;
    case 143: return PF::BC6HU;
    case 144: return PF::BC6HS;
    case 145: return PF::BC7;
    case 146: *srgb = true; return PF::BC7;
    default: return PF::None;
  }
}

std::string lower_ext(const std::string& path) {
  std::string e = std::filesystem::path(path).extension().string();
  for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
  return e;
}

}  // namespace

ImageContainer sniff_image(const uint8_t* d, size_t n) {
  if (!d) return ImageContainer::Unknown;
  if (n >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') return ImageContainer::Png;
  if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return ImageContainer::Jpeg;
  if (n >= 6 && (!std::memcmp(d, "GIF87a", 6) || !std::memcmp(d, "GIF89a", 6))) return ImageContainer::Gif;
  if (n >= 2 && d[0] == 'B' && d[1] == 'M') return ImageContainer::Bmp;
  if (n >= 4 && !std::memcmp(d, "8BPS", 4)) return ImageContainer::Psd;
  if (n >= 10 && (!std::memcmp(d, "#?RADIANCE", 10) || !std::memcmp(d, "#?RGBE", 6))) return ImageContainer::Hdr;
  if (n >= 4 && !std::memcmp(d, "DDS ", 4)) return ImageContainer::Dds;
  static const uint8_t ktx2[12] = {0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'};
  if (n >= 12 && !std::memcmp(d, ktx2, 12)) return ImageContainer::Ktx2;
  if (n >= 4 && d[0] == 0x76 && d[1] == 0x2F && d[2] == 0x31 && d[3] == 0x01) return ImageContainer::Exr;
  return ImageContainer::Unknown;
}

const char* image_container_name(ImageContainer c) {
  switch (c) {
    case ImageContainer::Png: return "png"; case ImageContainer::Jpeg: return "jpeg"; case ImageContainer::Gif: return "gif";
    case ImageContainer::Bmp: return "bmp"; case ImageContainer::Psd: return "psd"; case ImageContainer::Hdr: return "hdr";
    case ImageContainer::Dds: return "dds"; case ImageContainer::Ktx2: return "ktx2"; case ImageContainer::Exr: return "exr";
    default: return "";
  }
}

const char* image_mime(ImageContainer c) {
  switch (c) {
    case ImageContainer::Png: return "image/png"; case ImageContainer::Jpeg: return "image/jpeg"; case ImageContainer::Gif: return "image/gif";
    case ImageContainer::Bmp: return "image/bmp"; case ImageContainer::Psd: return "image/vnd.adobe.photoshop";
    case ImageContainer::Hdr: return "image/vnd.radiance"; case ImageContainer::Dds: return "image/vnd-ms.dds";
    case ImageContainer::Ktx2: return "image/ktx2"; case ImageContainer::Exr: return "image/x-exr";
    default: return "";
  }
}

bool is_image_file(const std::string& path) {
  static const char* exts[] = {".png", ".jpg", ".jpeg", ".tga", ".bmp", ".gif", ".psd", ".hdr", ".dds", ".ktx2", ".exr"};
  const std::string e = lower_ext(path);
  for (const char* x : exts)
    if (e == x) return true;
  return false;
}

bool is_environment_file(const std::string& path) {
  const std::string e = lower_ext(path);
  return e == ".hdr" || e == ".exr" || e == ".dds" || e == ".ktx2";
}

RawImage decode_dds(const uint8_t* d, size_t n) {
  if (n < 128 || std::memcmp(d, "DDS ", 4)) fail("dds: not a DDS file");
  if (rd32(d + 4) != 124) fail("dds: bad header size");
  const uint32_t h = rd32(d + 12), w = rd32(d + 16);
  const uint32_t pf_flags = rd32(d + 80), fourcc = rd32(d + 84);
  Masks mk;
  mk.bits = rd32(d + 88);
  mk.r = rd32(d + 92); mk.g = rd32(d + 96); mk.b = rd32(d + 100); mk.a = rd32(d + 104);
  size_t off = 128;
  PF f = PF::None;
  bool srgb = false;
  auto cc = [](const char* s) { return uint32_t(uint8_t(s[0])) | uint32_t(uint8_t(s[1])) << 8 | uint32_t(uint8_t(s[2])) << 16 | uint32_t(uint8_t(s[3])) << 24; };
  if (pf_flags & 0x4u) {   // DDPF_FOURCC
    if (fourcc == cc("DX10")) {
      if (n < 148) fail("dds: truncated DX10 header");
      const uint32_t dxgi = rd32(d + 128);   // arrays, cubes and volumes: the first image comes first
      f = dxgi_format(dxgi, &srgb);
      if (f == PF::None) fail("dds: DXGI format " + std::to_string(dxgi) + " is not supported");
      off = 148;
    } else if (fourcc == cc("DXT1")) f = PF::BC1;
    else if (fourcc == cc("DXT2") || fourcc == cc("DXT3")) f = PF::BC2;
    else if (fourcc == cc("DXT4") || fourcc == cc("DXT5")) f = PF::BC3;
    else if (fourcc == cc("ATI1") || fourcc == cc("BC4U")) f = PF::BC4;
    else if (fourcc == cc("BC4S")) f = PF::BC4S;
    else if (fourcc == cc("ATI2") || fourcc == cc("BC5U")) f = PF::BC5;
    else if (fourcc == cc("BC5S")) f = PF::BC5S;
    else if (fourcc == 36) f = PF::RGBA16;
    else if (fourcc == 111) f = PF::R16F;
    else if (fourcc == 112) f = PF::RG16F;
    else if (fourcc == 113) f = PF::RGBA16F;
    else if (fourcc == 114) f = PF::R32F;
    else if (fourcc == 115) f = PF::RG32F;
    else if (fourcc == 116) f = PF::RGBA32F;
    else {
      char s[5] = {char(fourcc & 0xFF), char((fourcc >> 8) & 0xFF), char((fourcc >> 16) & 0xFF), char(fourcc >> 24), 0};
      for (char& c : s) if (c && !std::isprint(static_cast<unsigned char>(c))) c = '?';
      fail(std::string("dds: compression '") + s + "' is not supported");
    }
  } else if (pf_flags & (0x40u | 0x20000u | 0x2u)) {   // DDPF_RGB, DDPF_LUMINANCE, DDPF_ALPHA
    if (mk.bits != 8 && mk.bits != 16 && mk.bits != 24 && mk.bits != 32) fail("dds: " + std::to_string(mk.bits) + "-bit pixels are not supported");
    mk.luminance = (pf_flags & 0x20000u) != 0;
    mk.alpha_only = (pf_flags & 0x2u) && !(pf_flags & (0x40u | 0x20000u));
    if (!(pf_flags & 0x1u) && !mk.alpha_only) mk.a = 0;   // no DDPF_ALPHAPIXELS: the alpha mask means nothing
    f = PF::Masked;
  } else {
    fail("dds: unknown pixel format");
  }
  RawImage r = decode_pixels(f, mk, d + off, n - off, w, h, "dds");
  r.srgb = srgb;
  return r;
}

RawImage decode_ktx2(const uint8_t* d, size_t n) {
  if (sniff_image(d, n) != ImageContainer::Ktx2 || n < 80 + 24) fail("ktx2: not a KTX2 file");
  const uint32_t vkf = rd32(d + 12), w = rd32(d + 20), h0 = rd32(d + 24), scheme = rd32(d + 44);
  const uint32_t h = std::max<uint32_t>(h0, 1);   // 1D textures have height 0
  if (scheme == 1) fail("ktx2: Basis Universal (ETC1S) is not supported; save the texture as BC7 or RGBA8");
  if (scheme == 2) fail("ktx2: Zstandard supercompression is not supported; save the texture without supercompression or with zlib");
  if (scheme > 3) fail("ktx2: unknown supercompression " + std::to_string(scheme));
  if (vkf == 0) fail("ktx2: Basis Universal (UASTC) is not supported; save the texture as BC7 or RGBA8");
  bool srgb = false;
  const PF f = vk_format(vkf, &srgb);
  if (f == PF::None) fail("ktx2: VkFormat " + std::to_string(vkf) + " is not supported");
  // level 0 is the first entry of the level index
  const uint64_t off = rd64(d + 80), len = rd64(d + 88), raw_len = rd64(d + 96);
  if (off > n || len > n - off) fail("ktx2: level 0 lies outside the file");
  RawImage r;
  check_size(w, h, "ktx2");
  if (scheme == 3) {   // zlib: inflate only as much as the first image needs (a fixed buffer, so a zlib bomb cannot grow it)
    (void)raw_len;
    if (len > uint64_t(std::numeric_limits<int>::max())) fail("ktx2: level 0 is too large");
    const uint64_t need = image_bytes(f, Masks{}, w, h);
    if (need == 0 || need > uint64_t(std::numeric_limits<int>::max())) fail("ktx2: level 0 is too large");
    std::vector<uint8_t> buf(static_cast<size_t>(need));
    mz_stream z{};
    if (mz_inflateInit(&z) != MZ_OK) fail("ktx2: zlib init failed");
    z.next_in = d + off;
    z.avail_in = static_cast<unsigned int>(len);
    z.next_out = buf.data();
    z.avail_out = static_cast<unsigned int>(buf.size());
    const int st = mz_inflate(&z, MZ_SYNC_FLUSH);   // MZ_OK with the buffer full is fine: the level holds more images than the first
    const size_t got = size_t(z.total_out);
    mz_inflateEnd(&z);
    if (st != MZ_OK && st != MZ_STREAM_END) fail("ktx2: zlib data is corrupt");
    r = decode_pixels(f, Masks{}, buf.data(), got, w, h, "ktx2");
  } else {
    r = decode_pixels(f, Masks{}, d + off, size_t(len), w, h, "ktx2");
  }
  r.srgb = srgb;
  return r;
}

RawImage decode_exr(const uint8_t* d, size_t n) {
  if (sniff_image(d, n) != ImageContainer::Exr) fail("exr: not an OpenEXR file");
  EXRVersion version;
  if (ParseEXRVersionFromMemory(&version, d, n) != TINYEXR_SUCCESS) fail("exr: bad version header");
  if (version.multipart) fail("exr: multi-part files are not supported");
  if (version.non_image) fail("exr: deep images are not supported");
  EXRHeader header;
  InitEXRHeader(&header);
  const char* err = nullptr;
  if (ParseEXRHeaderFromMemory(&header, &version, d, n, &err) != TINYEXR_SUCCESS) {
    const std::string m = err ? err : "bad header";
    FreeEXRErrorMessage(err);
    FreeEXRHeader(&header);   // a header that failed part way still holds what was parsed before the error
    fail("exr: " + m);
  }
  const int64_t hw = int64_t(header.data_window.max_x) - header.data_window.min_x + 1;
  const int64_t hh = int64_t(header.data_window.max_y) - header.data_window.min_y + 1;
  FreeEXRHeader(&header);
  if (hw <= 0 || hh <= 0 || hw > kMaxSide || hh > kMaxSide) fail("exr: image of " + std::to_string(hw) + "x" + std::to_string(hh) + " is empty or larger than 16384 per side");
  float* px = nullptr;
  int w = 0, h = 0;
  if (LoadEXRFromMemory(&px, &w, &h, d, n, &err) != TINYEXR_SUCCESS || !px) {
    const std::string m = err ? err : "cannot decode";
    FreeEXRErrorMessage(err);
    std::free(px);
    fail("exr: " + m);
  }
  RawImage r;
  r.width = uint32_t(w);
  r.height = uint32_t(h);
  r.is_float = true;
  r.format = "EXR";
  r.rgbaf.assign(px, px + size_t(w) * size_t(h) * 4);
  std::free(px);
  for (float& v : r.rgbaf) v = finite_or_zero(v);
  if (w <= 0 || h <= 0 || r.width > kMaxSide || r.height > kMaxSide) fail("exr: bad size");
  return r;
}

RawImage decode_container(const uint8_t* d, size_t n) {
  switch (sniff_image(d, n)) {
    case ImageContainer::Dds: return decode_dds(d, n);
    case ImageContainer::Ktx2: return decode_ktx2(d, n);
    case ImageContainer::Exr: return decode_exr(d, n);
    default: fail("image: not a DDS, KTX2 or EXR file");
  }
}

std::vector<uint8_t> float_to_srgb8(const float* rgba, size_t pixels) {
  std::vector<uint8_t> out(pixels * 4);
  auto enc = [](float v) {
    v = std::clamp(std::isfinite(v) ? v : 0.f, 0.f, 1.f);
    const float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.f / 2.4f) - 0.055f;
    return uint8_t(std::lround(s * 255.f));
  };
  for (size_t i = 0; i < pixels; ++i) {
    for (int c = 0; c < 3; ++c) out[i * 4 + size_t(c)] = enc(rgba[i * 4 + size_t(c)]);
    const float a = std::clamp(std::isfinite(rgba[i * 4 + 3]) ? rgba[i * 4 + 3] : 1.f, 0.f, 1.f);
    out[i * 4 + 3] = uint8_t(std::lround(a * 255.f));
  }
  return out;
}

}  // namespace ignis
