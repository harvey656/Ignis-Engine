// Turns a laid-out ui::Tree into a render-agnostic draw list (docs/UI.md): one vertex / index stream plus batches (texture + scissor), in device pixels, in
// paint order. Both the Vulkan and the D3D12 renderer consume exactly this. Colours are straight (non-premultiplied) alpha; blend with src-alpha.
#pragma once
#include <cstdint>
#include <vector>

#include "ui/ui.h"

namespace ignis::ui {

constexpr uint32_t kAtlasTexture = kNoTexture - 1;   // Batch::texture of glyph batches: the GlyphAtlas
constexpr uint32_t kSolidTexture = kNoTexture;       // no texture

// GlyphFiltered: a glyph sampled with bilinear filtering (world-space panels, where glyphs are not 1:1 with the atlas).
enum class DrawMode : uint32_t { Solid = 0, Image = 1, Glyph = 2, Ring = 3, GlyphFiltered = 4 };

// 80 bytes. Solid / Ring / Image use the rounded-box SDF (centre, half extents, radius, border); Glyph samples the R8 atlas as coverage.
// (x, y) is the position in the panel's own pixels (what the SDF and the glyph quads use); a screen-space vertex is drawn there. A projected (world-space)
// vertex has sw != 0: it is drawn at the screen position (sx, sy) in device pixels with clip-space w = sw, so the rasteriser interpolates perspective-correctly.
struct UiVertex {
  float x, y;            // device pixels
  float u, v;
  float r, g, b, a;
  float cx, cy, hx, hy;  // box centre and half extents (device pixels)
  float radius;          // corner radius (device pixels)
  float border;          // Ring: ring width (device pixels)
  float mode;            // DrawMode
  float pad;
  float sx, sy, sw;      // projected position (device pixels) and clip w; sw == 0: not projected
  float spare;
};
static_assert(sizeof(UiVertex) == 80);

struct UiBatch {
  uint32_t texture = kSolidTexture;
  int32_t clip[4] = {0, 0, 0, 0};   // scissor x, y, w, h in device pixels
  uint32_t first_index = 0, index_count = 0;
};

struct UiFrame {
  std::vector<UiVertex> vertices;
  std::vector<uint32_t> indices;
  std::vector<UiBatch> batches;
  uint32_t width = 0, height = 0;   // target size in device pixels
  float scale = 1.f;
  void clear() { vertices.clear(); indices.clear(); batches.clear(); }
};

// Draws `tree` (already laid out at width / scale x height / scale logical pixels) into `out`. Glyphs are rasterised at physical size into `atlas`;
// the renderer re-uploads the atlas when its revision changed (and when generation() changed, UVs of older frames are void).
void build_draw(const Tree& tree, GlyphAtlas& atlas, float scale, UiFrame* out);

}  // namespace ignis::ui
