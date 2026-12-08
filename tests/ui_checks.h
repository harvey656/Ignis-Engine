// Pixel-level checks of the UI renderer, shared by the Vulkan and D3D12 tests so both backends are held to the same expectations: colour pipeline (sRGB
// authored colours, straight-alpha blending, opacity), rounded boxes and borders (signed-distance coverage), glyph quads against the atlas bytes, images
// (stretch, 9-slice), scissor clipping and device scale. The target is an RGBA8 sRGB image read back sRGB-encoded.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

#include "check.h"
#include "ui/draw.h"

namespace ignis {

struct UiRenderFn {
  std::function<uint32_t(const uint8_t*, uint32_t, uint32_t)> add_texture;
  // renders the frame (clear to opaque black) and returns the RGBA8 readback
  std::function<std::vector<uint8_t>(const ui::UiFrame&, ui::GlyphAtlas&)> render;
};

namespace uichk {

inline int srgb8(float lin) {
  lin = std::min(std::max(lin, 0.f), 1.f);
  const float s = lin <= 0.0031308f ? lin * 12.92f : 1.055f * std::pow(lin, 1.f / 2.4f) - 0.055f;
  return int(std::lround(s * 255.f));
}
inline float lin(float s) { return s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f); }

struct Img {
  const std::vector<uint8_t>& px;
  uint32_t w, h;
  const uint8_t* at(int x, int y) const { return &px[(size_t(y) * w + size_t(x)) * 4]; }
};

inline bool near_rgb(const uint8_t* p, int r, int g, int b, int tol = 3) {
  const bool ok = std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol;
  if (!ok) std::fprintf(stderr, "pixel (%d %d %d) expected (%d %d %d)\n", p[0], p[1], p[2], r, g, b);
  return ok;
}

inline ui::NodeId box(ui::Tree& t, ui::NodeId parent, float x, float y, float w, float h) {
  const ui::NodeId id = t.add(parent, "n");
  t[id].width = ui::Size::px(w);
  t[id].height = ui::Size::px(h);
  t[id].offset[0] = x;
  t[id].offset[1] = y;
  return id;
}

// Expected coverage image of the frame's glyph quads, from the atlas bytes (what the sampler must return at 1:1).
inline std::vector<uint8_t> glyph_coverage(const ui::UiFrame& f, const ui::GlyphAtlas& a, uint32_t w, uint32_t h) {
  std::vector<uint8_t> cov(size_t(w) * h, 0);
  for (size_t i = 0; i + 3 < f.vertices.size(); i += 4) {
    if (f.vertices[i].mode != float(ui::DrawMode::Glyph)) continue;
    const ui::UiVertex &v0 = f.vertices[i], &v2 = f.vertices[i + 2];
    CHECK(std::fabs(v0.x - std::round(v0.x)) < 1e-3f && std::fabs(v0.y - std::round(v0.y)) < 1e-3f);   // pixel-aligned quads: 1:1 sampling
    const int x0 = int(std::lround(v0.x)), y0 = int(std::lround(v0.y)), qw = int(std::lround(v2.x - v0.x)), qh = int(std::lround(v2.y - v0.y));
    const int ax = int(std::lround(v0.u * float(a.width()))), ay = int(std::lround(v0.v * float(a.height())));
    for (int j = 0; j < qh; ++j)
      for (int k = 0; k < qw; ++k) {
        const int px = x0 + k, py = y0 + j;
        if (px < 0 || py < 0 || px >= int(w) || py >= int(h)) continue;
        uint8_t& c = cov[size_t(py) * w + size_t(px)];
        c = std::max(c, a.pixels()[size_t(ay + j) * a.width() + size_t(ax + k)]);
      }
  }
  return cov;
}

}  // namespace uichk

inline void check_ui_render(UiRenderFn& r, std::shared_ptr<ui::Font> font, uint32_t W, uint32_t H) {
  using namespace ui;
  using namespace uichk;
  ui::GlyphAtlas atlas;
  UiFrame frame;

  // textures: a 2x2 checker (red green / blue yellow) and a 6x6 nine-patch (corners red, edges green, centre blue)
  const uint8_t checker[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255};
  const uint32_t tex_checker = r.add_texture(checker, 2, 2);
  uint8_t patch[6 * 6 * 4];
  for (int y = 0; y < 6; ++y)
    for (int x = 0; x < 6; ++x) {
      const bool cx = x < 2 || x >= 4, cy = y < 2 || y >= 4;
      static const uint8_t kCorner[3] = {255, 0, 0}, kEdge[3] = {0, 255, 0}, kCentre[3] = {0, 0, 255};
      const uint8_t* c = cx && cy ? kCorner : (cx || cy) ? kEdge : kCentre;
      uint8_t* p = &patch[(y * 6 + x) * 4];
      p[0] = c[0]; p[1] = c[1]; p[2] = c[2]; p[3] = 255;
    }
  const uint32_t tex_patch = r.add_texture(patch, 6, 6);

  // ---- scale 1 ----
  {
    Tree t;
    auto solid = [&](float x, float y, float w, float h, Color c) { NodeId n = box(t, 0, x, y, w, h); t[n].color = c; return n; };
    solid(10, 10, 40, 40, {0.8f, 0.2f, 0.2f, 1.f});                       // A: opaque
    solid(60, 10, 40, 40, {1.f, 1.f, 1.f, 0.5f});                          // B: half transparent white over black
    NodeId c = solid(110, 10, 60, 60, {0.f, 1.f, 0.f, 1.f});               // C: rounded
    t[c].radius = 16.f;
    NodeId d = solid(180, 10, 60, 60, {0.f, 0.f, 1.f, 1.f});               // D: border
    t[d].border = 4.f;
    t[d].border_color = {1.f, 1.f, 1.f, 1.f};
    NodeId text = box(t, 0, 10, 80, 220, 40);                              // E: text
    t[text].text = "Hello, UI 123";
    t[text].text_style.font = font;
    t[text].text_style.size = 24.f;
    NodeId img = box(t, 0, 250, 10, 40, 40);                               // F: stretched image
    t[img].texture = tex_checker;
    t[img].image_size[0] = t[img].image_size[1] = 2.f;
    NodeId nine = box(t, 0, 300, 10, 40, 40);                              // G: nine-patch
    t[nine].texture = tex_patch;
    t[nine].image_mode = ImageMode::Slice;
    t[nine].image_size[0] = t[nine].image_size[1] = 6.f;
    t[nine].slice[0] = t[nine].slice[1] = t[nine].slice[2] = t[nine].slice[3] = 2.f;
    NodeId clip = box(t, 0, 350, 10, 30, 30);                              // H: scissor
    t[clip].clip = true;
    NodeId big = box(t, clip, 0, 0, 100, 100);
    t[big].color = {1.f, 0.f, 0.f, 1.f};
    NodeId grp = box(t, 0, 400, 10, 40, 40);                               // I: group opacity
    t[grp].opacity = 0.5f;
    NodeId in = box(t, grp, 0, 0, 40, 40);
    t[in].color = {1.f, 1.f, 1.f, 1.f};
    NodeId ov = solid(60, 130, 40, 40, {1.f, 0.f, 0.f, 1.f});              // J: overlap: later child on top, translucent blue over red
    (void)ov;
    solid(80, 150, 40, 40, {0.f, 0.f, 1.f, 0.5f});
    t.layout(float(W), float(H));
    build_draw(t, atlas, 1.f, &frame);
    const std::vector<uint8_t> px = r.render(frame, atlas);
    CHECK(px.size() == size_t(W) * H * 4);
    Img im{px, W, H};

    CHECK(near_rgb(im.at(30, 30), 204, 51, 51));                                   // A
    CHECK(near_rgb(im.at(5, 30), 0, 0, 0));                                        // background stays black
    const int half = srgb8(0.5f);                                                  // B: 0.5 * linear(1) encoded
    CHECK(near_rgb(im.at(80, 30), half, half, half));
    CHECK(near_rgb(im.at(140, 40), 0, 255, 0));                                    // C
    CHECK(near_rgb(im.at(111, 11), 0, 0, 0));                                      //   the corner is cut away
    CHECK(near_rgb(im.at(140, 11), 0, 255, 0));                                    //   the straight edge is full
    {
      bool partial = false;                                                        //   and anti-aliased along the arc
      for (int y = 10; y < 26; ++y)
        for (int x = 110; x < 126; ++x) partial = partial || (im.at(x, y)[1] > 20 && im.at(x, y)[1] < 235);
      CHECK(partial);
    }
    CHECK(near_rgb(im.at(181, 40), 255, 255, 255));                                // D: border 4 px
    CHECK(near_rgb(im.at(183, 40), 255, 255, 255));
    CHECK(near_rgb(im.at(185, 40), 0, 0, 255));
    CHECK(near_rgb(im.at(210, 40), 0, 0, 255));
    CHECK(near_rgb(im.at(210, 68), 255, 255, 255));
    CHECK(near_rgb(im.at(260, 20), 255, 0, 0, 16));                                    // F: quadrants (bilinear: pixel centres sit half a pixel off the texel centres)
    CHECK(near_rgb(im.at(280, 20), 0, 255, 0, 16));
    CHECK(near_rgb(im.at(260, 40), 0, 0, 255, 16));
    CHECK(near_rgb(im.at(280, 40), 255, 255, 0, 16));
    CHECK(near_rgb(im.at(301, 11), 255, 0, 0));                                    // G: corner / edge / centre / corner
    CHECK(near_rgb(im.at(320, 11), 0, 255, 0));
    CHECK(near_rgb(im.at(320, 30), 0, 0, 255));
    CHECK(near_rgb(im.at(338, 48), 255, 0, 0));
    CHECK(near_rgb(im.at(301, 30), 0, 255, 0));
    CHECK(near_rgb(im.at(355, 15), 255, 0, 0));                                    // H: inside the scissor
    CHECK(near_rgb(im.at(385, 15), 0, 0, 0));                                      //    outside it
    CHECK(near_rgb(im.at(355, 45), 0, 0, 0));
    CHECK(near_rgb(im.at(420, 30), half, half, half));                             // I: parent opacity multiplies down
    CHECK(near_rgb(im.at(70, 135), 255, 0, 0));                                    // J: red alone
    CHECK(near_rgb(im.at(110, 180), srgb8(0.5f * 0.f) , srgb8(0.f), srgb8(0.5f), 3));  // blue half over black (no red under it)
    {
      const uint8_t* p = im.at(90, 160);                                           // blue half over red: linear (0.5, 0, 0.5) -> encoded
      CHECK(near_rgb(p, srgb8(0.5f), 0, srgb8(0.5f)));
    }

    // E: glyphs match the atlas coverage, white text on black: encoded = srgb(coverage)
    const std::vector<uint8_t> cov = glyph_coverage(frame, atlas, W, H);
    int lit = 0, worst = 0;
    for (uint32_t y = 80; y < 120; ++y)
      for (uint32_t x = 10; x < 230; ++x) {
        const int want = srgb8(float(cov[size_t(y) * W + x]) / 255.f);
        worst = std::max(worst, std::abs(int(im.at(int(x), int(y))[0]) - want));
        lit += cov[size_t(y) * W + x] > 128;
      }
    std::printf("ui text: %d lit texels, worst deviation from the atlas %d\n", lit, worst);
    CHECK(lit > 150);
    CHECK(worst <= 4);
  }

  // ---- device scale 2: the same logical layout is twice as big and the text is rasterised at twice the size ----
  {
    Tree t;
    NodeId b = box(t, 0, 20, 20, 40, 30);
    t[b].color = {1.f, 0.f, 0.f, 1.f};
    t[b].radius = 6.f;
    NodeId text = box(t, 0, 20, 60, 150, 30);
    t[text].text = "Scale 2";
    t[text].text_style.font = font;
    t[text].text_style.size = 16.f;
    t.layout(float(W) / 2.f, float(H) / 2.f);
    build_draw(t, atlas, 2.f, &frame);
    const std::vector<uint8_t> px = r.render(frame, atlas);
    Img im{px, W, H};
    CHECK(near_rgb(im.at(60, 60), 255, 0, 0));          // centre of (20..60, 20..50) * 2
    CHECK(near_rgb(im.at(41, 41), 0, 0, 0));            // rounded corner, doubled
    CHECK(near_rgb(im.at(130, 60), 0, 0, 0));      // right of the box (device x 40..120)
    const std::vector<uint8_t> cov = glyph_coverage(frame, atlas, W, H);
    int lit = 0, worst = 0, wx = -1, wy = -1;
    for (uint32_t y = 120; y < 180; ++y)
      for (uint32_t x = 40; x < 340; ++x) {
        const int dev = std::abs(int(im.at(int(x), int(y))[0]) - srgb8(float(cov[size_t(y) * W + x]) / 255.f));
        if (dev > worst) { worst = dev; wx = int(x); wy = int(y); }
        lit += cov[size_t(y) * W + x] > 128;
      }
    std::printf("ui text at scale 2: %d lit texels, worst deviation %d at (%d, %d): got %d, atlas coverage %d\n", lit, worst, wx, wy, wx >= 0 ? im.at(wx, wy)[0] : 0,
                wx >= 0 ? cov[size_t(wy) * W + size_t(wx)] : 0);
    CHECK(lit > 100 && worst <= 4);
  }

  // ---- an empty frame is just the clear colour ----
  {
    Tree t;
    t.layout(float(W), float(H));
    build_draw(t, atlas, 1.f, &frame);
    const std::vector<uint8_t> px = r.render(frame, atlas);
    Img im{px, W, H};
    CHECK(near_rgb(im.at(100, 100), 0, 0, 0));
  }
}

}  // namespace ignis
