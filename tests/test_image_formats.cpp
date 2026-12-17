// Image containers beyond PNG / JPEG (engine/asset/image_formats.h, decode_image / decode_hdr in engine/asset/image.h) on the samples in
// samples/assets/import/formats (tools/make_image_samples.py): TGA, PSD, DDS (BC1, BC7, BC6H), KTX2 (raw, BC7, zlib) and OpenEXR; the glTF
// MSFT_texture_dds extension; refusals with a reason; and mutated files of every image and audio format, which must fail cleanly or decode.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include "asset/fbx_obj.h"
#include "asset/gltf.h"
#include "asset/image.h"
#include "asset/image_formats.h"
#include "audio/decode.h"

using namespace ignis;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

const std::string kDir = std::string(IGNIS_SAMPLE_ASSETS) + "/import/formats/";
const uint8_t kA[4] = {201, 41, 41, 255}, kB[4] = {41, 61, 201, 255};

std::vector<uint8_t> read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

float half_bits(uint16_t h) {
  const uint32_t e = (h >> 10) & 31, m = h & 1023;
  const float v = e == 0 ? std::ldexp(float(m), -24) : std::ldexp(float(m | 1024), int(e) - 25);
  return (h & 0x8000) ? -v : v;
}

bool pixel_is(const DecodedImage& im, uint32_t x, uint32_t y, const uint8_t* want, int tol) {
  const uint8_t* p = im.rgba.data() + (size_t(y) * im.width + x) * 4;
  for (int c = 0; c < 4; ++c)
    if (std::abs(int(p[c]) - int(want[c])) > tol) {
      std::printf("  pixel (%u,%u) = %d %d %d %d, want %d %d %d %d\n", x, y, p[0], p[1], p[2], p[3], want[0], want[1], want[2], want[3]);
      return false;
    }
  return true;
}

// The 16x16 checker of 4x4 cells, A in the top-left cell.
void check_checker(const char* name, int tol) {
  const std::vector<uint8_t> bytes = read_file(kDir + name);
  CHECK(!bytes.empty());
  try {
    const DecodedImage im = decode_image(bytes.data(), bytes.size());
    CHECK(im.width == 16 && im.height == 16 && im.rgba.size() == 16 * 16 * 4);
    if (im.rgba.size() != 16 * 16 * 4) return;
    int bad = 0;
    for (uint32_t y = 0; y < 16; ++y)
      for (uint32_t x = 0; x < 16; ++x)
        if (!pixel_is(im, x, y, ((x / 4 + y / 4) % 2 == 0) ? kA : kB, tol) && ++bad > 3) { y = 16; break; }
    CHECK(bad == 0);
    std::printf("  %s: ok\n", name);
  } catch (const gltf::GltfError& e) {
    std::printf("FAIL %s: %s\n", name, e.what());
    ++failures;
  }
}

std::string error_of(const std::vector<uint8_t>& b, bool hdr = false) {
  try {
    if (hdr) (void)decode_hdr(b.data(), b.size());
    else (void)decode_image(b.data(), b.size());
  } catch (const gltf::GltfError& e) {
    return e.what();
  }
  return "";
}

void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); }

}  // namespace

int main() {
  // ---- what each file is -------------------------------------------------------------------------------------------------------------------
  {
    struct { const char* file; ImageContainer c; } kinds[] = {
        {"checker.tga", ImageContainer::Unknown}, {"checker.psd", ImageContainer::Psd}, {"checker_bc1.dds", ImageContainer::Dds},
        {"checker_bc7.dds", ImageContainer::Dds}, {"glow_bc6h.dds", ImageContainer::Dds}, {"checker_rgba.ktx2", ImageContainer::Ktx2},
        {"checker_bc7.ktx2", ImageContainer::Ktx2}, {"checker_zlib.ktx2", ImageContainer::Ktx2}, {"sky.exr", ImageContainer::Exr}};
    for (const auto& k : kinds) {
      const std::vector<uint8_t> b = read_file(kDir + k.file);
      CHECK(sniff_image(b.data(), b.size()) == k.c);
    }
    CHECK(std::string(image_mime(ImageContainer::Dds)) == "image/vnd-ms.dds");
    CHECK(std::string(image_mime(ImageContainer::Unknown)).empty());
    CHECK(is_image_file("a/b/Sky.EXR") && is_image_file("x.tga") && is_image_file("x.psd") && is_image_file("x.ktx2") && !is_image_file("x.txt"));
    CHECK(is_environment_file("sky.exr") && is_environment_file("sky.hdr") && is_environment_file("glow.dds") && !is_environment_file("x.png"));
  }

  // ---- 8-bit pixels ------------------------------------------------------------------------------------------------------------------------
  check_checker("checker.tga", 0);
  check_checker("checker.psd", 0);
  check_checker("checker_bc7.dds", 0);     // BC7 mode 6 stores these odd values exactly
  check_checker("checker_rgba.ktx2", 0);
  check_checker("checker_bc7.ktx2", 0);
  check_checker("checker_zlib.ktx2", 0);
  check_checker("checker_bc1.dds", 4);     // 5:6:5
  {
    const std::vector<uint8_t> b = read_file(kDir + "checker_bc7.dds");
    const RawImage r = decode_container(b.data(), b.size());
    CHECK(r.format == "BC7" && r.srgb && !r.is_float);
    const std::vector<uint8_t> k = read_file(kDir + "checker_zlib.ktx2");
    const RawImage rk = decode_container(k.data(), k.size());
    CHECK(rk.srgb && rk.width == 16);
  }

  // ---- float images ------------------------------------------------------------------------------------------------------------------------
  {
    const std::vector<uint8_t> b = read_file(kDir + "glow_bc6h.dds");
    const DecodedHdr h = decode_hdr(b.data(), b.size());
    CHECK(h.width == 8 && h.height == 4 && h.rgb.size() == 8 * 4 * 3);
    // mode 11 endpoints e: unquantized ((e << 16) + 0x8000) >> 10, then * 31 >> 6 into half bits; 1023 is the top value (0x7BFF), 0 stays 0
    const float mid = half_bits(0x3E0F), top = half_bits(0x7BFF);
    if (h.rgb.size() == 8 * 4 * 3) {
      CHECK(h.rgb[0] == mid && h.rgb[1] == mid && h.rgb[2] == mid);
      const float* p = &h.rgb[(3 * 8 + 5) * 3];   // second block, bottom row
      CHECK(p[0] == top && p[1] == mid && p[2] == 0.f);
      std::printf("  glow_bc6h.dds: %.4f / %.1f\n", double(mid), double(top));
    }
    const RawImage r = decode_container(b.data(), b.size());
    CHECK(r.is_float && r.format.find("BC6H") != std::string::npos);
    const DecodedImage clamped = decode_image(b.data(), b.size());   // as a texture: clamped to 1 (sRGB 255)
    CHECK(clamped.width == 8 && clamped.rgba[0] == 255 && clamped.rgba[3] == 255);
  }
  {
    const std::vector<uint8_t> b = read_file(kDir + "sky.exr");
    const DecodedHdr h = decode_hdr(b.data(), b.size());
    CHECK(h.width == 32 && h.height == 16);
    if (h.rgb.size() == 32 * 16 * 3) {
      const float* sun = &h.rgb[(3 * 32 + 8) * 3];
      CHECK(sun[0] == 60.f && sun[1] == 55.f && sun[2] == 45.f);
      const float* ground = &h.rgb[(15 * 32 + 0) * 3];
      CHECK(ground[0] == 0.25f && std::fabs(ground[1] - 0.22f) < 1e-6f && std::fabs(ground[2] - 0.18f) < 1e-6f);
      const float* zenith = &h.rgb[0];
      CHECK(zenith[2] > zenith[0]);   // blue overhead
      std::printf("  sky.exr: sun %.0f, zenith %.2f %.2f %.2f\n", double(sun[0]), double(zenith[0]), double(zenith[1]), double(zenith[2]));
    }
    const DecodedImage im = decode_image(b.data(), b.size());
    CHECK(im.width == 32 && im.height == 16);
    // 8-bit data is no environment
    const std::vector<uint8_t> c = read_file(kDir + "checker_bc7.dds");
    CHECK(error_of(c, true).find("8-bit") != std::string::npos);
    const std::vector<uint8_t> png = read_file(std::string(IGNIS_SAMPLE_ASSETS) + "/import/crate_wood.png");
    CHECK(error_of(png, true).find("not a Radiance") != std::string::npos);
  }

  // ---- refusals with a reason --------------------------------------------------------------------------------------------------------------
  {
    const std::vector<uint8_t> k = read_file(kDir + "checker_rgba.ktx2");
    std::vector<uint8_t> b = k;
    put32(b, 44, 1);
    CHECK(error_of(b).find("Basis Universal") != std::string::npos);
    b = k;
    put32(b, 44, 2);
    CHECK(error_of(b).find("Zstandard") != std::string::npos);
    b = k;
    put32(b, 12, 0);
    CHECK(error_of(b).find("UASTC") != std::string::npos);
    b = k;
    put32(b, 12, 1000);
    CHECK(error_of(b).find("not supported") != std::string::npos);
    b = k;
    b.resize(b.size() - 10);
    CHECK(error_of(b).find("outside the file") != std::string::npos);
    const std::vector<uint8_t> d = read_file(kDir + "checker_bc7.dds");
    b = d;
    b.resize(b.size() - 1);
    CHECK(error_of(b).find("truncated") != std::string::npos);
    b = d;
    put32(b, 128, 1000);   // DXGI format
    CHECK(error_of(b).find("DXGI format 1000") != std::string::npos);
    b = d;
    put32(b, 16, 100000);   // width
    CHECK(error_of(b).find("16384") != std::string::npos || error_of(b).find("large") != std::string::npos);
    const std::vector<uint8_t> z = read_file(kDir + "checker_zlib.ktx2");
    b = z;
    for (size_t i = b.size() - 20; i < b.size(); ++i) b[i] ^= 0x5A;
    CHECK(!error_of(b).empty());
    std::printf("  refusals: ok\n");
  }

  // ---- in models: glTF MSFT_texture_dds, OBJ with a DDS map --------------------------------------------------------------------------------
  {
    const std::string json = R"({"asset":{"version":"2.0"},"extensionsUsed":["MSFT_texture_dds"],
      "images":[{"uri":"import/crate_wood.png"},{"uri":"import/formats/checker_bc7.dds"}],
      "textures":[{"source":0,"extensions":{"MSFT_texture_dds":{"source":1}}},{"source":0}]})";
    gltf::LoadOptions lo;
    lo.base_dir = IGNIS_SAMPLE_ASSETS;
    const gltf::Asset a = gltf::load_memory(json.data(), json.size(), lo);
    CHECK(a.textures.size() == 2 && a.textures[0].image == 1 && a.textures[1].image == 0);
    CHECK(a.warnings.empty());
    if (a.images.size() == 2) {
      const DecodedImage im = decode_image(a.images[1]);
      CHECK(im.width == 16 && pixel_is(im, 0, 0, kA, 0));
    }
    const gltf::Asset w = load_fbx_obj_file(kDir + "wall.obj");
    CHECK(w.images.size() == 1);
    if (w.images.size() == 1) {
      CHECK(w.images[0].mime == "image/vnd-ms.dds");
      const DecodedImage im = decode_image(w.images[0]);
      CHECK(im.width == 16 && pixel_is(im, 4, 0, kB, 0));
    }
  }

  // ---- mutated files: a clean error or a decode, never a crash -----------------------------------------------------------------------------
  {
    std::mt19937 rng(11);
    auto mutate = [&](std::vector<uint8_t>& b) {
      auto r = [&](size_t n) { return n ? size_t(rng() % n) : size_t(0); };
      switch (rng() % 4) {
        case 0: for (int k = 0, n = 1 + int(rng() % 8); k < n && !b.empty(); ++k) b[r(b.size())] ^= uint8_t(1u << (rng() % 8)); break;
        case 1: b.resize(r(b.size() + 1)); break;
        case 2: for (size_t k = 0, n = 1 + r(4); k < n && b.size() >= 4; ++k) { const uint32_t v = rng() % 3 == 0 ? 0xFFFFFFFFu : rng(); std::memcpy(&b[r(b.size() - 3)], &v, 4); } break;
        default: for (size_t k = 0, n = 1 + r(32); k < n && !b.empty(); ++k) b[r(b.size())] = uint8_t(rng()); break;
      }
    };
    const char* images[] = {"checker.tga", "checker.psd", "checker_bc1.dds", "checker_bc7.dds", "glow_bc6h.dds", "checker_rgba.ktx2", "checker_bc7.ktx2", "checker_zlib.ktx2", "sky.exr"};
    for (const char* name : images) {
      const std::vector<uint8_t> orig = read_file(kDir + name);
      int ok = 0;
      const int iters = 400;
      for (int i = 0; i < iters; ++i) {
        std::vector<uint8_t> b = orig;
        mutate(b);
        try {
          const DecodedImage im = decode_image(b.data(), b.size());
          CHECK(im.rgba.size() == size_t(im.width) * im.height * 4);
          ++ok;
        } catch (const gltf::GltfError&) {
        }
        try {
          const DecodedHdr h = decode_hdr(b.data(), b.size());
          CHECK(h.rgb.size() == size_t(h.width) * h.height * 3);
          for (float v : h.rgb) if (!std::isfinite(v)) { CHECK(std::isfinite(v)); break; }
        } catch (const gltf::GltfError&) {
        }
      }
      std::printf("  fuzz %s: %d/%d mutated files decoded\n", name, ok, iters);
    }
    const char* sounds[] = {"tone.wav", "tone.ogg", "tone.flac", "tone.mp3"};
    for (const char* name : sounds) {
      const std::vector<uint8_t> orig = read_file(std::string(IGNIS_SAMPLE_ASSETS) + "/audio/" + name);
      CHECK(!orig.empty());
      int ok = 0;
      const int iters = 150;
      std::vector<float> buf(4096 * 8);
      for (int i = 0; i < iters; ++i) {
        std::vector<uint8_t> b = orig;
        mutate(b);
        std::string err;
        auto d = audio::open_decoder_memory(b.data(), b.size(), &err);
        if (!d) { CHECK(!err.empty()); continue; }
        ++ok;
        const uint32_t ch = std::max<uint32_t>(d->format().channels, 1);
        if (ch > 8) continue;
        uint64_t total = 0;
        for (int k = 0; k < 64; ++k) {   // at most 64 * 4096 frames: the tone is ~1 s
          const uint64_t g = d->read(buf.data(), 4096);
          if (!g) break;
          CHECK(g <= 4096);
          total += g;
        }
        (void)d->seek(total / 2);
        (void)d->read(buf.data(), 1024);
        (void)d->seek(0);
        (void)d->read(buf.data(), 1024);
      }
      std::printf("  fuzz %s: %d/%d mutated files opened\n", name, ok, iters);
    }
  }

  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("image formats: ok\n");
  return 0;
}
