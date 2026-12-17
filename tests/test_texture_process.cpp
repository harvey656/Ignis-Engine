// Texture processing at import (asset/texture_process.h): BC1/BC3/BC4/BC5/BC7 round trips within an error bound, size limits, normal-map
// renormalisation, the uncompressed fallback for odd sizes, block-aware level sizes, the import settings and a compressed import.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "asset/gltf.h"
#include "asset/gltf_write.h"
#include "asset/image.h"
#include "asset/import_settings.h"
#include "asset/scene_assets_gltf.h"
#include "asset/texture_process.h"
#include "render/scene_assets.h"
#include "render/texture_bc.h"

using namespace ignis;

static int failures = 0;
#define CHECK(c)                                                                          \
  do {                                                                                    \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; }    \
  } while (0)

namespace {

// A smooth colour field with some detail (what textures look like), alpha optional.
std::vector<uint8_t> test_image(uint32_t w, uint32_t h, bool alpha) {
  std::vector<uint8_t> px(size_t(w) * h * 4);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      uint8_t* p = &px[(size_t(y) * w + x) * 4];
      p[0] = uint8_t(128 + 100 * std::sin(x * 0.11f));
      p[1] = uint8_t(128 + 100 * std::cos(y * 0.07f));
      p[2] = uint8_t((x + y) * 255 / (w + h));
      p[3] = alpha ? uint8_t(x * 255 / std::max(w - 1, 1u)) : 255;
    }
  return px;
}

// A tangent-space normal map: bumps, every texel a unit vector.
std::vector<uint8_t> normal_image(uint32_t w, uint32_t h) {
  std::vector<uint8_t> px(size_t(w) * h * 4);
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      float n[3] = {0.6f * std::sin(x * 0.4f), 0.6f * std::cos(y * 0.3f), 1.f};
      const float l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      uint8_t* p = &px[(size_t(y) * w + x) * 4];
      for (int c = 0; c < 3; ++c) p[c] = uint8_t(std::lround((n[c] / l * 0.5f + 0.5f) * 255.f));
      p[3] = 255;
    }
  return px;
}

// Root-mean-square difference over the given channels of two RGBA8 images.
double rms(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int channels) {
  if (a.size() != b.size() || a.empty()) return 1e9;
  double s = 0;
  size_t n = 0;
  for (size_t i = 0; i < a.size(); i += 4)
    for (int c = 0; c < channels; ++c, ++n) { const double d = double(a[i + size_t(c)]) - b[i + size_t(c)]; s += d * d; }
  return std::sqrt(s / double(n));
}

void test_formats() {
  const uint32_t W = 64, H = 32;
  const std::vector<uint8_t> img = test_image(W, H, false), img_a = test_image(W, H, true);
  struct Case { TextureFormat f; const std::vector<uint8_t>* src; int channels; double bound; };
  const Case cases[] = {
      {TextureFormat::BC1, &img, 3, 8.0}, {TextureFormat::BC3, &img_a, 4, 8.0}, {TextureFormat::BC4, &img, 1, 3.0},
      {TextureFormat::BC5, &img, 2, 3.0}, {TextureFormat::BC7, &img_a, 4, 4.0},
  };
  for (const Case& c : cases) {
    TextureData t = make_texture(c.src->data(), W, H, false);
    const TextureData plain = t;
    CHECK(compress_texture(t, c.f));
    CHECK(t.format == c.f);
    CHECK(t.mips.size() == plain.mips.size());
    for (size_t l = 0; l < t.mips.size(); ++l) CHECK(t.mips[l].size() == t.level_bytes(l));
    const double bb = texture_block_bytes(c.f);
    CHECK(t.mips[0].size() == size_t(W / 4) * (H / 4) * size_t(bb));
    const TextureData d = decode_bc_texture(t);
    CHECK(d.format == TextureFormat::RGBA8 && d.mips.size() == t.mips.size());
    const double e0 = rms(d.mips[0], plain.mips[0], c.channels);
    std::printf("  %s: %.0f KB -> %.0f KB, rms %.2f\n", texture_format_name(c.f), plain.mips[0].size() / 1024.0, t.mips[0].size() / 1024.0, e0);
    CHECK(e0 < c.bound);
    for (size_t l = 1; l < t.mips.size() && t.mip_height(l) >= 8; ++l) {  // tiny levels pack whole colour ramps into one block: no bound
      const double e = rms(d.mips[l], plain.mips[l], c.channels);
      if (!(e < c.bound * 2.5)) std::printf("  level %zu (%ux%u): rms %.2f\n", l, t.mip_width(l), t.mip_height(l), e);
      CHECK(e < c.bound * 2.5);  // small levels repeat their edges into the block
    }
    CHECK(decode_bc_level(t, 0) == d.mips[0]);
    CHECK(decode_bc_level(t, t.mips.size()).empty());
    CHECK(!compress_texture(t, TextureFormat::BC1));  // already compressed
  }
  // BC4 decodes to grey, BC5 rebuilds z like the shaders do.
  {
    const std::vector<uint8_t> nm = normal_image(W, H);
    TextureData t = make_texture(nm.data(), W, H, false);
    CHECK(compress_texture(t, TextureFormat::BC5));
    CHECK(!t.srgb);
    const std::vector<uint8_t> d = decode_bc_level(t, 0);
    CHECK(rms(d, nm, 3) < 4.0);
    TextureData m = make_texture(img.data(), W, H, true);
    CHECK(compress_texture(m, TextureFormat::BC4));
    CHECK(!m.srgb);
    const std::vector<uint8_t> g = decode_bc_level(m, 0);
    bool grey = true;
    for (size_t i = 0; i < g.size(); i += 4) grey = grey && g[i] == g[i + 1] && g[i] == g[i + 2] && g[i + 3] == 255;
    CHECK(grey);
  }
}

void test_process() {
  const std::vector<uint8_t> img = test_image(256, 128, false), img_a = test_image(256, 128, true);
  // Formats by use and level.
  CHECK(pick_format(TextureUse::Color, TextureCompression::None, false) == TextureFormat::RGBA8);
  CHECK(pick_format(TextureUse::Color, TextureCompression::Fast, false) == TextureFormat::BC1);
  CHECK(pick_format(TextureUse::Color, TextureCompression::Fast, true) == TextureFormat::BC3);
  CHECK(pick_format(TextureUse::Linear, TextureCompression::High, false) == TextureFormat::BC7);
  CHECK(pick_format(TextureUse::Normal, TextureCompression::Fast, false) == TextureFormat::BC5);
  CHECK(pick_format(TextureUse::Mask, TextureCompression::High, false) == TextureFormat::BC4);

  TextureProcessOptions o;
  TextureData t = process_texture(img.data(), 256, 128, o);
  CHECK(t.format == TextureFormat::RGBA8 && t.srgb && t.width == 256 && t.mips.size() == 9);
  o.max_size = 100;  // whole levels dropped: 256 -> 128 -> 64
  t = process_texture(img.data(), 256, 128, o);
  CHECK(t.width == 64 && t.height == 32 && t.mips.size() == 7 && t.mips[0].size() == 64 * 32 * 4);
  o.max_size = 4096;
  CHECK(process_texture(img.data(), 256, 128, o).width == 256);
  o.max_size = 0;
  o.compression = TextureCompression::Fast;
  CHECK(process_texture(img.data(), 256, 128, o).format == TextureFormat::BC1);
  CHECK(process_texture(img_a.data(), 256, 128, o).format == TextureFormat::BC3);
  o.compression = TextureCompression::High;
  t = process_texture(img_a.data(), 256, 128, o);
  CHECK(t.format == TextureFormat::BC7 && t.srgb);
  o.use = TextureUse::Linear;
  CHECK(!process_texture(img.data(), 256, 128, o).srgb);
  // Not a multiple of 4: stays RGBA8 (D3D12 needs whole blocks at the top level).
  const std::vector<uint8_t> odd = test_image(30, 18, false);
  t = process_texture(odd.data(), 30, 18, o);
  CHECK(t.format == TextureFormat::RGBA8);
  TextureData odd_t = make_texture(odd.data(), 30, 18, false);
  CHECK(!compress_texture(odd_t, TextureFormat::BC7));
  // The size limit applies before the multiple-of-4 test.
  const std::vector<uint8_t> big = test_image(512, 512, false);
  o.max_size = 256;
  t = process_texture(big.data(), 512, 512, o);
  CHECK(t.width == 256 && t.format == TextureFormat::BC7);
  // Half-float textures are left alone.
  TextureData hf = t;
  hf.format = TextureFormat::RGBA8;
  hf.half_float = true;
  CHECK(!compress_texture(hf, TextureFormat::BC1));

  // Normal-map renormalisation: box-filtered mips of a bumpy map are shorter than unit length until renormalised.
  const std::vector<uint8_t> nm = normal_image(64, 64);
  auto mean_len = [](const std::vector<uint8_t>& px) {
    double s = 0;
    for (size_t i = 0; i < px.size(); i += 4) {
      double l = 0;
      for (int c = 0; c < 3; ++c) { const double v = px[i + size_t(c)] / 127.5 - 1.0; l += v * v; }
      s += std::sqrt(l);
    }
    return s / double(px.size() / 4);
  };
  TextureProcessOptions n;
  n.use = TextureUse::Normal;
  const TextureData raw = process_texture(nm.data(), 64, 64, n);
  n.renormalize = true;
  const TextureData ren = process_texture(nm.data(), 64, 64, n);
  CHECK(!raw.srgb && !ren.srgb);
  std::printf("  normal mip 2 length: %.3f -> %.3f\n", mean_len(raw.mips[2]), mean_len(ren.mips[2]));
  CHECK(mean_len(raw.mips[2]) < 0.99);
  CHECK(std::abs(mean_len(ren.mips[2]) - 1.0) < 0.01);
  CHECK(ren.mips[0] == raw.mips[0]);  // the top level is the source
  n.compression = TextureCompression::Fast;
  CHECK(process_texture(nm.data(), 64, 64, n).format == TextureFormat::BC5);
}

void test_level_bytes() {
  TextureData t;
  t.width = 20;
  t.height = 12;
  t.format = TextureFormat::BC1;
  CHECK(t.level_bytes(0) == 5 * 3 * 8);
  CHECK(t.level_bytes(1) == 3 * 2 * 8);    // 10 x 6
  CHECK(t.level_bytes(4) == 8);            // 1 x 1: one block
  t.format = TextureFormat::BC7;
  CHECK(t.level_bytes(0) == 5 * 3 * 16);
  t.format = TextureFormat::RGBA8;
  CHECK(t.level_bytes(1) == 10 * 6 * 4);
  CHECK(is_block_compressed(TextureFormat::BC5) && !is_block_compressed(TextureFormat::RGBA8));
  CHECK(texture_block_bytes(TextureFormat::BC4) == 8 && texture_block_bytes(TextureFormat::BC3) == 16);
}

void test_settings() {
  ImportSettings s;
  CHECK(s.texture_compression == ImportSettings::Compression::None && s.max_texture_size == 0 && !s.normal_renormalize);
  CHECK(import_settings_to_json(s).find("texture_compression") == std::string::npos);
  s.texture_compression = ImportSettings::Compression::High;
  s.max_texture_size = 1024;
  s.normal_renormalize = true;
  ImportSettings r;
  CHECK(import_settings_from_json(import_settings_to_json(s), &r));
  CHECK(r == s);
  CHECK(r != ImportSettings{});
  std::string err;
  CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"texture_compression":"bc9"})", &r, &err) && !err.empty());
  CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"max_texture_size":16})", &r, &err));
  CHECK(!import_settings_from_json(R"({"format":"ignis-import","version":1,"max_texture_size":100.5})", &r, &err));
  CHECK(import_settings_from_json(R"({"format":"ignis-import","version":1,"max_texture_size":0,"texture_compression":"fast"})", &r, &err));
  CHECK(r.texture_compression == ImportSettings::Compression::Fast);
}

// A material using one image in every slot: each use gets its own format when compressed, and they share one texture when not.
void test_import() {
  const std::vector<uint8_t> px = test_image(64, 64, false);
  gltf::Asset src;
  gltf::Image im;
  im.mime = "image/png";
  im.data = encode_png(px.data(), 64, 64);
  src.images.push_back(im);
  gltf::Texture tx;
  tx.image = 0;
  src.textures.push_back(tx);
  gltf::Material gm;
  for (gltf::TextureRef* r : {&gm.base_color_tex, &gm.metal_rough_tex, &gm.normal_tex, &gm.occlusion_tex, &gm.emissive_tex}) r->texture = 0;
  src.materials.push_back(gm);
  gltf::Mesh mesh;
  gltf::Primitive prim;
  prim.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  prim.indices = {0, 1, 2};
  prim.material = 0;
  mesh.primitives.push_back(prim);
  src.meshes.push_back(mesh);
  std::string werr;
  for (int pass = 0; pass < 3; ++pass) {
    ImportSettings s;
    s.texture_compression = ImportSettings::Compression(pass);
    s.max_texture_size = pass == 2 ? 32 : 0;
    gltf::Asset g = src;
    apply_import_settings(g, s);
    SceneAssets out;
    append_gltf(out, g);
    CHECK(out.materials.size() == 2);  // plus the default material
    if (out.materials.empty()) continue;
    const MaterialData& m = out.materials[0];
    auto fmt = [&](int t) { return t >= 0 && size_t(t) < out.textures.size() ? out.textures[size_t(t)].format : TextureFormat(255); };
    std::printf("  pass %d: %zu textures:", pass, out.textures.size());
    for (const TextureData& t : out.textures) std::printf(" %s %ux%u", texture_format_name(t.format), t.width, t.height);
    std::printf("\n");
    if (pass == 0) {
      CHECK(out.textures.size() == 2);  // sRGB colour + one shared linear
      CHECK(m.mr_texture == m.normal_texture && m.normal_texture == m.occlusion_texture);
      CHECK(m.texture == m.emissive_texture && m.texture != m.mr_texture);
      CHECK(fmt(m.texture) == TextureFormat::RGBA8);
    } else {
      CHECK(out.textures.size() == 4);  // colour, linear, normal, mask
      CHECK(fmt(m.texture) == (pass == 1 ? TextureFormat::BC1 : TextureFormat::BC7));
      CHECK(fmt(m.mr_texture) == (pass == 1 ? TextureFormat::BC1 : TextureFormat::BC7));
      CHECK(fmt(m.normal_texture) == TextureFormat::BC5);
      CHECK(fmt(m.occlusion_texture) == TextureFormat::BC4);
      CHECK(m.emissive_texture == m.texture);
      for (const TextureData& t : out.textures) CHECK(t.width == (pass == 2 ? 32u : 64u));
      // Exporting decodes the blocks back to PNG.
      CHECK(gltf::write_mesh_gltf("texture_process_test_bc.gltf", out.meshes[0], out, "tri", &werr));
      SceneAssets back;
      append_gltf(back, gltf::load_file("texture_process_test_bc.gltf"));
      CHECK(!back.textures.empty() && back.textures[0].format == TextureFormat::RGBA8);
    }
  }
  std::remove("texture_process_test_bc.gltf");
  std::remove("texture_process_test_bc.bin");
}

}  // namespace

int main() {
  test_formats();
  test_process();
  test_level_bytes();
  test_settings();
  test_import();
  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::printf("texture_process: all passed\n");
  return 0;
}
