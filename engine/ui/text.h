// Text layout for the runtime UI: UTF-8 in, positioned glyph quads out. Wrapping at spaces (and between any two characters of a word that is wider than the
// line), explicit newlines, left / centre / right alignment inside the box, a vertical alignment, line spacing, letter spacing and pair kerning.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "ui/font.h"

namespace ignis::ui {

enum class Align : uint8_t { Start = 0, Center = 1, End = 2 };

struct TextStyle {
  std::shared_ptr<Font> font;
  float size = 16.f;            // pixels (the em height: ascent - descent)
  float line_spacing = 1.f;     // multiplies the font's line height
  float letter_spacing = 0.f;   // extra pixels after every glyph
  Align h_align = Align::Start;
  Align v_align = Align::Start;
  bool wrap = true;
  uint32_t max_lines = 0;       // 0 = unlimited; extra lines are dropped
};

struct GlyphQuad {
  float x = 0, y = 0, w = 0, h = 0;          // top-left and size, pixels (relative to the layout box origin)
  float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
  uint32_t codepoint = 0;
  uint32_t byte = 0;                         // offset of the character in the source string
};

struct TextLine {
  float x = 0, baseline = 0, width = 0;      // x of the first pen position, baseline y, advance width
  uint32_t first_glyph = 0, glyph_count = 0; // range in TextLayout::pens (every character, drawn or not)
  uint32_t byte_begin = 0, byte_end = 0;
};

struct TextLayout {
  std::vector<GlyphQuad> glyphs;             // only characters that draw something (needs an atlas)
  struct Pen { float x; uint32_t byte; };    // x of every character's left edge, in order (for carets and picking)
  std::vector<Pen> pens;
  std::vector<TextLine> lines;
  float width = 0, height = 0;               // extent of the text
  float line_height = 0;
};

// `max_width` <= 0 means unbounded; `box_height` > 0 enables vertical alignment inside the box. `atlas` may be null: positions are computed but no quads are
// produced (measuring). Characters the font lacks are drawn as U+FFFD if it has it, else '?'.
TextLayout layout_text(GlyphAtlas* atlas, const TextStyle& style, std::string_view utf8, float max_width, float box_height = 0.f);

// Decodes one UTF-8 character at `i` (advancing it); malformed bytes yield U+FFFD.
uint32_t utf8_next(std::string_view s, size_t* i);
// x position of the caret before byte offset `byte` on its line, and the line index.
void caret_position(const TextLayout& l, uint32_t byte, float* x, uint32_t* line);
// Byte offset of the character boundary nearest to a point (box coordinates).
uint32_t index_at(const TextLayout& l, float x, float y);

}  // namespace ignis::ui
