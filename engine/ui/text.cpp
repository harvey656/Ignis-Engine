#include "ui/text.h"

#include <algorithm>
#include <cmath>

namespace ignis::ui {

uint32_t utf8_next(std::string_view s, size_t* i) {
  const auto b = [&](size_t k) { return uint8_t(s[k]); };
  const uint8_t c = b(*i);
  uint32_t cp = 0xFFFD;
  size_t n = 1;
  if (c < 0x80) { cp = c; }
  else if ((c & 0xE0) == 0xC0 && *i + 1 < s.size() && (b(*i + 1) & 0xC0) == 0x80) { cp = (uint32_t(c & 0x1F) << 6) | (b(*i + 1) & 0x3F); n = 2; if (cp < 0x80) cp = 0xFFFD; }
  else if ((c & 0xF0) == 0xE0 && *i + 2 < s.size() && (b(*i + 1) & 0xC0) == 0x80 && (b(*i + 2) & 0xC0) == 0x80) {
    cp = (uint32_t(c & 0x0F) << 12) | (uint32_t(b(*i + 1) & 0x3F) << 6) | (b(*i + 2) & 0x3F); n = 3; if (cp < 0x800) cp = 0xFFFD;
  } else if ((c & 0xF8) == 0xF0 && *i + 3 < s.size() && (b(*i + 1) & 0xC0) == 0x80 && (b(*i + 2) & 0xC0) == 0x80 && (b(*i + 3) & 0xC0) == 0x80) {
    cp = (uint32_t(c & 0x07) << 18) | (uint32_t(b(*i + 1) & 0x3F) << 12) | (uint32_t(b(*i + 2) & 0x3F) << 6) | (b(*i + 3) & 0x3F); n = 4;
    if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFD;
  }
  *i += n;
  return cp;
}

namespace {
struct Ch { uint32_t cp; uint32_t byte; float adv; };  // adv includes kerning towards the next character and the letter spacing
}

TextLayout layout_text(GlyphAtlas* atlas, const TextStyle& st, std::string_view s, float max_width, float box_height) {
  TextLayout out;
  if (!st.font) return out;
  const Font& font = *st.font;
  const FontMetrics fm = font.metrics(st.size);
  out.line_height = fm.line_height() * st.line_spacing;
  const float wrap_w = st.wrap && max_width > 0.f ? max_width : 0.f;

  // characters with their advances
  std::vector<Ch> chars;
  chars.reserve(s.size());
  for (size_t i = 0; i < s.size();) {
    const uint32_t at = uint32_t(i);
    uint32_t cp = utf8_next(s, &i);
    if (cp != '\n' && cp != '\t' && !font.has_glyph(cp)) cp = font.has_glyph(0xFFFD) ? 0xFFFD : '?';
    chars.push_back({cp, at, 0.f});
  }
  for (size_t k = 0; k < chars.size(); ++k) {
    const uint32_t cp = chars[k].cp;
    if (cp == '\n') continue;
    float adv = cp == '\t' ? font.advance(' ', st.size) * 4.f : font.advance(cp, st.size);
    if (k + 1 < chars.size() && chars[k + 1].cp != '\n') adv += font.kerning(cp, chars[k + 1].cp, st.size);
    chars[k].adv = adv + st.letter_spacing;
  }

  // break into lines: [begin, end) character ranges
  struct Span { size_t b, e; };
  std::vector<Span> spans;
  size_t line_b = 0;
  size_t k = 0;
  float x = 0.f;
  size_t last_space = SIZE_MAX;  // index of the last break opportunity (a space) on this line
  while (k < chars.size()) {
    if (chars[k].cp == '\n') {
      spans.push_back({line_b, k});
      line_b = ++k;
      x = 0.f;
      last_space = SIZE_MAX;
      continue;
    }
    const float adv = chars[k].adv;
    if (wrap_w > 0.f && x + adv > wrap_w + 1e-3f && k > line_b && chars[k].cp != ' ') {
      size_t brk;
      if (last_space != SIZE_MAX && last_space >= line_b) brk = last_space + 1;  // after the space
      else brk = k;                                                                // a word wider than the line: split it
      spans.push_back({line_b, brk});
      line_b = brk;
      k = brk;
      x = 0.f;
      last_space = SIZE_MAX;
      continue;
    }
    if (chars[k].cp == ' ') last_space = k;
    x += adv;
    ++k;
  }
  spans.push_back({line_b, chars.size()});
  if (st.max_lines && spans.size() > st.max_lines) spans.resize(st.max_lines);

  // positions
  float widest = 0.f;
  std::vector<float> widths(spans.size(), 0.f);
  for (size_t li = 0; li < spans.size(); ++li) {
    float w = 0.f;
    size_t e = spans[li].e;
    while (e > spans[li].b && chars[e - 1].cp == ' ') --e;  // trailing spaces do not count for alignment
    for (size_t c = spans[li].b; c < e; ++c) w += chars[c].adv;
    widths[li] = w;
    widest = std::max(widest, w);
  }
  const float layout_w = wrap_w > 0.f ? wrap_w : widest;
  out.width = widest;
  out.height = out.line_height * float(spans.size());
  float top = 0.f;
  if (box_height > 0.f) {
    if (st.v_align == Align::Center) top = (box_height - out.height) * 0.5f;
    else if (st.v_align == Align::End) top = box_height - out.height;
  }
  const float half_gap = (out.line_height - (fm.ascent - fm.descent)) * 0.5f;
  for (size_t li = 0; li < spans.size(); ++li) {
    TextLine ln;
    ln.width = widths[li];
    ln.x = st.h_align == Align::Center ? (layout_w - widths[li]) * 0.5f : st.h_align == Align::End ? layout_w - widths[li] : 0.f;
    ln.baseline = top + float(li) * out.line_height + half_gap + fm.ascent;
    ln.first_glyph = uint32_t(out.pens.size());
    ln.byte_begin = spans[li].b < chars.size() ? chars[spans[li].b].byte : uint32_t(s.size());
    float pen = ln.x;
    for (size_t c = spans[li].b; c < spans[li].e; ++c) {
      out.pens.push_back({pen, chars[c].byte});
      const uint32_t cp = chars[c].cp;
      if (atlas && cp != ' ' && cp != '\t' && cp != '\n') {
        if (const GlyphInfo* g = atlas->get(font, st.size, cp); g && !g->empty) {
          GlyphQuad q;
          q.x = std::round(pen + g->x0);  // pixel-aligned: crisp text
          q.y = std::round(ln.baseline + g->y0);
          q.w = g->x1 - g->x0;
          q.h = g->y1 - g->y0;
          q.u0 = g->u0; q.v0 = g->v0; q.u1 = g->u1; q.v1 = g->v1;
          q.codepoint = cp;
          q.byte = chars[c].byte;
          out.glyphs.push_back(q);
        }
      }
      pen += chars[c].adv;
    }
    ln.glyph_count = uint32_t(out.pens.size()) - ln.first_glyph;
    ln.byte_end = spans[li].e > spans[li].b ? (spans[li].e < chars.size() ? chars[spans[li].e].byte : uint32_t(s.size())) : ln.byte_begin;
    out.lines.push_back(ln);
  }
  return out;
}

void caret_position(const TextLayout& l, uint32_t byte, float* x, uint32_t* line) {
  *x = 0.f;
  *line = 0;
  for (size_t li = 0; li < l.lines.size(); ++li) {
    const TextLine& ln = l.lines[li];
    const bool last = li + 1 == l.lines.size();
    if (byte < ln.byte_end || last || (byte == ln.byte_end && ln.glyph_count == 0)) {
      *line = uint32_t(li);
      *x = ln.x;
      for (uint32_t g = 0; g < ln.glyph_count; ++g) {
        const TextLayout::Pen& p = l.pens[ln.first_glyph + g];
        if (p.byte >= byte) { *x = p.x; return; }
        *x = g + 1 < ln.glyph_count ? l.pens[ln.first_glyph + g + 1].x : ln.x + ln.width;
      }
      if (ln.glyph_count) *x = ln.x + ln.width;
      return;
    }
  }
}

uint32_t index_at(const TextLayout& l, float x, float y) {
  if (l.lines.empty()) return 0;
  size_t li = size_t(std::clamp(int(std::floor(y / std::max(l.line_height, 1e-3f))), 0, int(l.lines.size()) - 1));
  const TextLine& ln = l.lines[li];
  uint32_t best = ln.byte_begin;
  float best_d = std::fabs(x - ln.x);
  for (uint32_t g = 0; g < ln.glyph_count; ++g) {  // the boundary after glyph g
    const float edge = g + 1 < ln.glyph_count ? l.pens[ln.first_glyph + g + 1].x : ln.x + ln.width;
    const uint32_t byte = g + 1 < ln.glyph_count ? l.pens[ln.first_glyph + g + 1].byte : ln.byte_end;
    const float d = std::fabs(x - edge);
    if (d < best_d) { best_d = d; best = byte; }
  }
  return best;
}

}  // namespace ignis::ui
