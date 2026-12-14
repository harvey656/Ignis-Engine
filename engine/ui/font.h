// Fonts and the glyph atlas for the runtime UI (docs/UI.md). TrueType / OpenType (stb_truetype) fonts are rasterised on demand, at the physical pixel size
// they are drawn at, into one R8 coverage atlas that the renderer uploads (revision counter). Text is plain left-to-right, one codepoint per glyph, with
// pair kerning: no complex shaping, no bidirectional text, no colour glyphs.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ignis::ui {

struct FontMetrics {
  float ascent = 0.f, descent = 0.f, line_gap = 0.f;  // pixels at the requested size: ascent > 0, descent < 0
  float line_height() const { return ascent - descent + line_gap; }
};

class Font {
public:
  // Loads a .ttf / .otf (the first font of a collection). nullptr + *err on failure.
  static std::shared_ptr<Font> from_file(const std::string& path, std::string* err = nullptr);
  static std::shared_ptr<Font> from_memory(std::vector<uint8_t> bytes, std::string* err = nullptr);
  ~Font();
  Font(const Font&) = delete;
  Font& operator=(const Font&) = delete;

  uint32_t id() const { return id_; }   // unique per loaded font (atlas keys)
  FontMetrics metrics(float px) const;
  bool has_glyph(uint32_t codepoint) const;
  float advance(uint32_t codepoint, float px) const;               // unrounded, linear in px
  float kerning(uint32_t left, uint32_t right, float px) const;
  // A coverage bitmap of one glyph at `px` (0 = empty glyph such as a space): offset of its top-left corner from the pen on the baseline, y down.
  struct Bitmap { int w = 0, h = 0, x0 = 0, y0 = 0; std::vector<uint8_t> pixels; };
  bool rasterize(uint32_t codepoint, float px, Bitmap* out) const;

private:
  Font() = default;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  uint32_t id_ = 0;
};

struct GlyphInfo {
  float u0 = 0, v0 = 0, u1 = 0, v1 = 0;     // atlas rectangle (normalised)
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;     // quad corners relative to the pen position on the baseline, pixels, y down
  bool empty = true;                        // nothing to draw (space)
};

constexpr float kMaxGlyphPx = 512.f;   // the largest size a glyph is rasterised at (see GlyphAtlas::get)

// Shelf-packed R8 atlas. Glyphs are keyed by (font, size in quarter pixels, codepoint). When it is full it grows (up to max_size), and at the maximum it is
// emptied: `generation()` changes and everything is re-rasterised on demand (glyph quads built earlier in the same frame are then stale for one frame).
class GlyphAtlas {
public:
  explicit GlyphAtlas(uint32_t initial_size = 512, uint32_t max_size = 4096);
  // nullptr for a codepoint the font lacks (the caller falls back to U+FFFD / '?').
  const GlyphInfo* get(const Font& font, float px, uint32_t codepoint);
  uint32_t width() const { return size_; }
  uint32_t height() const { return size_; }
  const uint8_t* pixels() const { return pixels_.data(); }
  uint64_t revision() const { return revision_; }     // bumps whenever pixels() changed (re-upload)
  uint64_t generation() const { return generation_; } // bumps when the atlas was emptied
  size_t glyph_count() const { return map_.size(); }
  // Dirty region since the last call (for partial uploads); false when nothing changed. A full re-upload is needed when revision jumped by a reset / growth.
  bool take_dirty(uint32_t* x, uint32_t* y, uint32_t* w, uint32_t* h);

private:
  struct Key { uint32_t font, q, cp; bool operator==(const Key& o) const { return font == o.font && q == o.q && cp == o.cp; } };
  struct KeyHash { size_t operator()(const Key& k) const { return size_t(k.font) * 0x9E3779B1u ^ size_t(k.q) * 0x85EBCA6Bu ^ size_t(k.cp) * 0xC2B2AE35u; } };
  bool place(int w, int h, uint32_t* x, uint32_t* y);
  void grow_or_reset();
  uint32_t size_, max_;
  std::vector<uint8_t> pixels_;
  std::unordered_map<Key, GlyphInfo, KeyHash> map_;
  uint32_t pen_x_ = 1, pen_y_ = 1, row_h_ = 0;
  uint64_t revision_ = 1, generation_ = 1;
  bool dirty_ = false;
  uint32_t dx0_ = 0, dy0_ = 0, dx1_ = 0, dy1_ = 0;
};

}  // namespace ignis::ui
