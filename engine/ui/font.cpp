#include "ui/font.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

namespace ignis::ui {

struct Font::Impl {
  std::vector<uint8_t> data;
  stbtt_fontinfo info{};
  float ascent_u = 0, descent_u = 0, gap_u = 0;
};

namespace {
std::atomic<uint32_t> g_next_font{1};
}

std::shared_ptr<Font> Font::from_memory(std::vector<uint8_t> bytes, std::string* err) {
  std::shared_ptr<Font> f(new Font());
  f->impl_ = std::make_unique<Impl>();
  f->impl_->data = std::move(bytes);
  const unsigned char* d = f->impl_->data.data();
  const int off = stbtt_GetFontOffsetForIndex(d, 0);
  if (off < 0 || !stbtt_InitFont(&f->impl_->info, d, off)) {
    if (err) *err = "not a TrueType / OpenType font";
    return nullptr;
  }
  int a = 0, dsc = 0, g = 0;
  stbtt_GetFontVMetrics(&f->impl_->info, &a, &dsc, &g);
  f->impl_->ascent_u = float(a);
  f->impl_->descent_u = float(dsc);
  f->impl_->gap_u = float(g);
  f->id_ = g_next_font++;
  return f;
}

std::shared_ptr<Font> Font::from_file(const std::string& path, std::string* err) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (err) *err = "cannot open '" + path + "'";
    return nullptr;
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  auto f = from_memory(std::move(bytes), err);
  if (!f && err) *err = path + ": " + *err;
  return f;
}

Font::~Font() = default;

FontMetrics Font::metrics(float px) const {
  const float s = stbtt_ScaleForPixelHeight(&impl_->info, px);  // px = ascent - descent
  FontMetrics m;
  m.ascent = impl_->ascent_u * s;
  m.descent = impl_->descent_u * s;
  m.line_gap = impl_->gap_u * s;
  return m;
}

bool Font::has_glyph(uint32_t cp) const { return stbtt_FindGlyphIndex(&impl_->info, int(cp)) != 0; }

float Font::advance(uint32_t cp, float px) const {
  int adv = 0, lsb = 0;
  stbtt_GetCodepointHMetrics(&impl_->info, int(cp), &adv, &lsb);
  return float(adv) * stbtt_ScaleForPixelHeight(&impl_->info, px);
}

float Font::kerning(uint32_t l, uint32_t r, float px) const {
  return float(stbtt_GetCodepointKernAdvance(&impl_->info, int(l), int(r))) * stbtt_ScaleForPixelHeight(&impl_->info, px);
}

bool Font::rasterize(uint32_t cp, float px, Bitmap* out) const {
  const float s = stbtt_ScaleForPixelHeight(&impl_->info, px);
  if (!has_glyph(cp)) return false;
  int x0, y0, x1, y1;
  stbtt_GetCodepointBitmapBox(&impl_->info, int(cp), s, s, &x0, &y0, &x1, &y1);
  out->w = std::max(x1 - x0, 0);
  out->h = std::max(y1 - y0, 0);
  out->x0 = x0;
  out->y0 = y0;
  out->pixels.assign(size_t(out->w) * size_t(out->h), 0);
  if (out->w > 0 && out->h > 0) stbtt_MakeCodepointBitmap(&impl_->info, out->pixels.data(), out->w, out->h, out->w, s, s, int(cp));
  return true;
}

// ---- atlas ----------------------------------------------------------------------------------------------------------------------------
GlyphAtlas::GlyphAtlas(uint32_t initial, uint32_t max) : size_(std::max(initial, 64u)), max_(std::max(max, size_)) { pixels_.assign(size_t(size_) * size_, 0); }

bool GlyphAtlas::place(int w, int h, uint32_t* x, uint32_t* y) {
  if (uint32_t(w) + 2 > size_) return false;
  if (pen_x_ + uint32_t(w) + 1 > size_) {  // next shelf
    pen_x_ = 1;
    pen_y_ += row_h_ + 1;
    row_h_ = 0;
  }
  if (pen_y_ + uint32_t(h) + 1 > size_) return false;
  *x = pen_x_;
  *y = pen_y_;
  pen_x_ += uint32_t(w) + 1;
  row_h_ = std::max(row_h_, uint32_t(h));
  return true;
}

void GlyphAtlas::grow_or_reset() {
  ++revision_;
  if (size_ < max_) {  // grow: copy the old pixels into the top-left corner; the UVs of existing glyphs are rescaled
    const uint32_t ns = std::min(size_ * 2, max_);
    std::vector<uint8_t> np(size_t(ns) * ns, 0);
    for (uint32_t row = 0; row < size_; ++row) std::memcpy(&np[size_t(row) * ns], &pixels_[size_t(row) * size_], size_);
    const float k = float(size_) / float(ns);
    for (auto& kv : map_) {
      GlyphInfo& g = kv.second;
      g.u0 *= k; g.u1 *= k; g.v0 *= k; g.v1 *= k;
    }
    pixels_ = std::move(np);
    size_ = ns;
    dirty_ = true;
    dx0_ = dy0_ = 0;
    dx1_ = dy1_ = size_;
  } else {  // full at the maximum: start over
    std::fill(pixels_.begin(), pixels_.end(), uint8_t(0));
    map_.clear();
    pen_x_ = pen_y_ = 1;
    row_h_ = 0;
    ++generation_;
    dirty_ = true;
    dx0_ = dy0_ = 0;
    dx1_ = dy1_ = size_;
  }
}

const GlyphInfo* GlyphAtlas::get(const Font& font, float px, uint32_t cp) {
  // sizes come from .ui files and scripts: a NaN or absurd size must not rasterise a glyph of gigabytes. Glyphs are rasterised at most kMaxGlyphPx; text asked
  // for bigger is laid out at its size but drawn with those glyphs (docs/UI.md)
  if (!(px > 0.f)) return nullptr;
  px = std::min(px, kMaxGlyphPx);
  const Key key{font.id(), uint32_t(std::lround(px * 4.f)), cp};
  auto it = map_.find(key);
  if (it != map_.end()) return &it->second;
  Font::Bitmap bm;
  if (!font.rasterize(cp, float(key.q) * 0.25f, &bm)) return nullptr;
  GlyphInfo g;
  g.empty = bm.w == 0 || bm.h == 0;
  g.x0 = float(bm.x0);
  g.y0 = float(bm.y0);
  g.x1 = float(bm.x0 + bm.w);
  g.y1 = float(bm.y0 + bm.h);
  if (!g.empty) {
    uint32_t x = 0, y = 0;
    int resets = 0;
    while (!place(bm.w, bm.h, &x, &y)) {
      const uint64_t gen = generation_;
      grow_or_reset();
      if (generation_ != gen && ++resets > 1) return nullptr;  // a glyph larger than the whole atlas
    }
    for (int row = 0; row < bm.h; ++row) std::memcpy(&pixels_[size_t(y + uint32_t(row)) * size_ + x], &bm.pixels[size_t(row) * size_t(bm.w)], size_t(bm.w));
    const float inv = 1.f / float(size_);
    g.u0 = float(x) * inv;
    g.v0 = float(y) * inv;
    g.u1 = float(x + uint32_t(bm.w)) * inv;
    g.v1 = float(y + uint32_t(bm.h)) * inv;
    ++revision_;
    if (!dirty_) { dx0_ = x; dy0_ = y; dx1_ = x + uint32_t(bm.w); dy1_ = y + uint32_t(bm.h); }
    else { dx0_ = std::min(dx0_, x); dy0_ = std::min(dy0_, y); dx1_ = std::max(dx1_, x + uint32_t(bm.w)); dy1_ = std::max(dy1_, y + uint32_t(bm.h)); }
    dirty_ = true;
  }
  return &map_.emplace(key, g).first->second;
}

bool GlyphAtlas::take_dirty(uint32_t* x, uint32_t* y, uint32_t* w, uint32_t* h) {
  if (!dirty_) return false;
  *x = dx0_; *y = dy0_; *w = dx1_ - dx0_; *h = dy1_ - dy0_;
  dirty_ = false;
  return true;
}

}  // namespace ignis::ui
