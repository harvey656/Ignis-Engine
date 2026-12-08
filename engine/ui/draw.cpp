#include "ui/draw.h"

#include <cmath>

namespace ignis::ui {
namespace {

struct Builder {
  const Tree& tree;
  GlyphAtlas& atlas;
  UiFrame& f;
  float s;

  void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, Color c, DrawMode mode, const float box[4], float radius,
            float border, uint32_t tex, const int32_t clip[4]) {
    if (c.a <= 0.f || x1 <= x0 || y1 <= y0) return;
    UiBatch* b = f.batches.empty() ? nullptr : &f.batches.back();
    if (!b || b->texture != tex || b->clip[0] != clip[0] || b->clip[1] != clip[1] || b->clip[2] != clip[2] || b->clip[3] != clip[3]) {
      f.batches.emplace_back();
      b = &f.batches.back();
      b->texture = tex;
      for (int i = 0; i < 4; ++i) b->clip[i] = clip[i];
      b->first_index = uint32_t(f.indices.size());
    }
    const uint32_t base = uint32_t(f.vertices.size());
    const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
    const float us[4] = {u0, u1, u1, u0}, vs[4] = {v0, v0, v1, v1};
    for (int i = 0; i < 4; ++i)
      f.vertices.push_back({xs[i], ys[i], us[i], vs[i], c.r, c.g, c.b, c.a, box[0], box[1], box[2], box[3], radius, border, float(mode), 0.f, 0.f, 0.f, 0.f, 0.f});
    for (uint32_t k : {0u, 1u, 2u, 0u, 2u, 3u}) f.indices.push_back(base + k);
    b->index_count += 6;
  }

  static void clip_ints(const Rect& r, int32_t out[4]) {
    const float x0 = std::floor(r.x), y0 = std::floor(r.y), x1 = std::ceil(r.x + r.w), y1 = std::ceil(r.y + r.h);
    out[0] = int32_t(std::max(x0, 0.f));
    out[1] = int32_t(std::max(y0, 0.f));
    out[2] = int32_t(std::max(x1 - float(out[0]), 0.f));
    out[3] = int32_t(std::max(y1 - float(out[1]), 0.f));
  }

  static Color mul(Color c, float a) { c.a *= a; return c; }

  // 9 patches of a sliced image; `d` = destination rect (device px), borders in device px
  void image(const Node& n, const Rect& d, float opacity, const int32_t clip[4]) {
    const Color tint = mul(n.tint, opacity);
    const float box[4] = {d.x + d.w * 0.5f, d.y + d.h * 0.5f, d.w * 0.5f, d.h * 0.5f};
    const float rad = n.radius * s;
    const float iw = n.image_size[0], ih = n.image_size[1];
    const float U0 = n.uv_rect[0], V0 = n.uv_rect[1], U1 = n.uv_rect[2], V1 = n.uv_rect[3];
    if (n.image_mode == ImageMode::Slice && iw > 0.f && ih > 0.f) {
      float L = n.slice[0] * s, T = n.slice[1] * s, R = n.slice[2] * s, B = n.slice[3] * s;
      if (L + R > d.w) { const float k = d.w / std::max(L + R, 1e-3f); L *= k; R *= k; }
      if (T + B > d.h) { const float k = d.h / std::max(T + B, 1e-3f); T *= k; B *= k; }
      const float du = (U1 - U0) / iw, dv = (V1 - V0) / ih;
      const float xs[4] = {d.x, d.x + L, d.x + d.w - R, d.x + d.w};
      const float ys[4] = {d.y, d.y + T, d.y + d.h - B, d.y + d.h};
      const float us[4] = {U0, U0 + n.slice[0] * du, U1 - n.slice[2] * du, U1};
      const float vs[4] = {V0, V0 + n.slice[1] * dv, V1 - n.slice[3] * dv, V1};
      for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
          quad(xs[i], ys[j], xs[i + 1], ys[j + 1], us[i], vs[j], us[i + 1], vs[j + 1], tint, DrawMode::Image, box, rad, 0.f, n.texture, clip);
      return;
    }
    Rect r = d;
    float u0 = U0, v0 = V0, u1 = U1, v1 = V1;
    if ((n.image_mode == ImageMode::Fit || n.image_mode == ImageMode::Cover) && iw > 0.f && ih > 0.f && d.w > 0.f && d.h > 0.f) {
      const float sx = d.w / iw, sy = d.h / ih;
      if (n.image_mode == ImageMode::Fit) {
        const float k = std::min(sx, sy);
        r = {d.x + (d.w - iw * k) * 0.5f, d.y + (d.h - ih * k) * 0.5f, iw * k, ih * k};
      } else {
        const float k = std::max(sx, sy);
        const float vis_w = d.w / (iw * k), vis_h = d.h / (ih * k);   // visible fraction of the image, <= 1
        const float cu = (U0 + U1) * 0.5f, cv = (V0 + V1) * 0.5f;
        u0 = cu - (U1 - U0) * vis_w * 0.5f; u1 = cu + (U1 - U0) * vis_w * 0.5f;
        v0 = cv - (V1 - V0) * vis_h * 0.5f; v1 = cv + (V1 - V0) * vis_h * 0.5f;
      }
    }
    const float rbox[4] = {r.x + r.w * 0.5f, r.y + r.h * 0.5f, r.w * 0.5f, r.h * 0.5f};
    quad(r.x, r.y, r.x + r.w, r.y + r.h, u0, v0, u1, v1, tint, DrawMode::Image, rbox, rad, 0.f, n.texture, clip);
  }

  void text(const Node& n, float opacity, const int32_t clip[4]) {
    TextStyle st = n.text_style;
    st.size *= s;
    st.letter_spacing *= s;
    const Rect c = n.content_rect();
    const float bw = c.w * s, bh = c.h * s;
    const TextLayout l = layout_text(&atlas, st, n.text, bw, bh);
    // unwrapped text aligns its block inside the box
    float shift = 0.f;
    if (!(st.wrap && bw > 0.f)) shift = st.h_align == Align::Center ? (bw - l.width) * 0.5f : st.h_align == Align::End ? bw - l.width : 0.f;
    const float ox = std::round(c.x * s + shift), oy = std::round(c.y * s);
    const Color col = mul(n.text_color, opacity);
    const float box[4] = {0, 0, 0, 0};
    for (const GlyphQuad& g : l.glyphs)
      quad(ox + g.x, oy + g.y, ox + g.x + g.w, oy + g.y + g.h, g.u0, g.v0, g.u1, g.v1, col, DrawMode::Glyph, box, 0.f, 0.f, kAtlasTexture, clip);
  }

  void node(NodeId id, Rect clip, float opacity) {
    const Node& n = tree[id];
    if (!n.visible) return;
    opacity *= n.opacity;
    if (opacity <= 0.f) return;
    const Rect d{n.rect.x * s, n.rect.y * s, n.rect.w * s, n.rect.h * s};
    const Rect vis = d.intersect(clip);
    int32_t ci[4];
    clip_ints(clip, ci);
    if (d.w > 0.f && d.h > 0.f && vis.w > 0.f && vis.h > 0.f) {
      const float box[4] = {d.x + d.w * 0.5f, d.y + d.h * 0.5f, d.w * 0.5f, d.h * 0.5f};
      const float rad = std::min(n.radius * s, std::min(d.w, d.h) * 0.5f);
      const float m = 1.f;   // AA margin
      if (n.color.a > 0.f)
        quad(d.x - m, d.y - m, d.x + d.w + m, d.y + d.h + m, 0, 0, 1, 1, mul(n.color, opacity), DrawMode::Solid, box, rad, 0.f, kSolidTexture, ci);
      if (n.texture != kNoTexture) image(n, d, opacity, ci);
      if (n.border > 0.f && n.border_color.a > 0.f)
        quad(d.x - m, d.y - m, d.x + d.w + m, d.y + d.h + m, 0, 0, 1, 1, mul(n.border_color, opacity), DrawMode::Ring, box, rad, n.border * s, kSolidTexture, ci);
    }
    if (!n.text.empty() && n.text_style.font && vis.w > 0.f && vis.h > 0.f) text(n, opacity, ci);
    const Rect child_clip = n.clip ? vis : clip;
    if (n.clip && (vis.w <= 0.f || vis.h <= 0.f)) return;
    for (NodeId k : n.children) node(k, child_clip, opacity);
  }
};

}  // namespace

void build_draw(const Tree& tree, GlyphAtlas& atlas, float scale, UiFrame* out) {
  scale = std::max(scale, 0.01f);
  out->scale = scale;
  out->width = uint32_t(std::ceil(tree.layout_width() * scale));
  out->height = uint32_t(std::ceil(tree.layout_height() * scale));
  // glyph UVs are normalised: when the atlas grew or was reset while building, earlier quads are stale, so build again (at most twice more)
  for (int attempt = 0; attempt < 3; ++attempt) {
    out->clear();
    const uint64_t gen = atlas.generation(); const uint32_t w = atlas.width();
    Builder b{tree, atlas, *out, scale};
    b.node(tree.root(), {0.f, 0.f, float(out->width), float(out->height)}, 1.f);
    if (atlas.generation() == gen && atlas.width() == w) break;
  }
}

}  // namespace ignis::ui
