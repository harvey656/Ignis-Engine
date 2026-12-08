// Runtime UI core: fonts and the glyph atlas, text layout, tree layout (Free / Row / Column / Grid), hit testing and the draw list, all checked against
// analytic expectations.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "ui/draw.h"
using namespace ignis::ui;

static bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }
static void expect_rect(const Rect& r, float x, float y, float w, float h) {
  if (!(near(r.x, x) && near(r.y, y) && near(r.w, w) && near(r.h, h)))
    std::fprintf(stderr, "rect (%g %g %g %g) expected (%g %g %g %g)\n", r.x, r.y, r.w, r.h, x, y, w, h);
  CHECK(near(r.x, x) && near(r.y, y) && near(r.w, w) && near(r.h, h));
}
static std::shared_ptr<Font> load() {
  std::string err;
  auto f = Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/DejaVuSans.ttf", &err);
  if (!f) std::fprintf(stderr, "font: %s\n", err.c_str());
  CHECK(f);
  return f;
}
static NodeId box(Tree& t, NodeId parent, const char* name, Size w, Size h) {
  NodeId id = t.add(parent, name);
  t[id].width = w;
  t[id].height = h;
  return id;
}

static void test_font() {
  auto f = load();
  CHECK(f->has_glyph('A') && f->has_glyph(0x00E9));
  CHECK(!f->has_glyph(0x4E2D));
  const FontMetrics m = f->metrics(32.f);
  CHECK(m.ascent > 0.f && m.descent < 0.f);
  CHECK(near(f->advance('A', 64.f), 2.f * f->advance('A', 32.f), 0.01f));  // linear in size
  CHECK(f->advance('i', 20.f) < f->advance('W', 20.f));
  Font::Bitmap bm;
  CHECK(f->rasterize('A', 32.f, &bm) && bm.w > 0 && bm.h > 0 && bm.pixels.size() == size_t(bm.w * bm.h));
  int lit = 0;
  for (uint8_t p : bm.pixels) lit += p > 128;
  CHECK(lit > 20);
  CHECK(bm.y0 < 0);  // above the baseline
  CHECK(f->rasterize(' ', 32.f, &bm) && bm.w == 0);
  auto g = Font::from_file("does/not/exist.ttf");
  CHECK(!g);
}

static void test_atlas() {
  auto f = load();
  GlyphAtlas a(256, 1024);
  const uint64_t rev0 = a.revision();
  const GlyphInfo* gA = a.get(*f, 24.f, 'A');
  CHECK(gA && !gA->empty);
  uint32_t dx, dy, dw, dh;
  CHECK(a.revision() != rev0 && a.take_dirty(&dx, &dy, &dw, &dh) && dw > 0 && dh > 0);
  CHECK(!a.take_dirty(&dx, &dy, &dw, &dh));
  CHECK(a.get(*f, 24.f, 'A') == gA || a.glyph_count() == 1);   // cached
  const size_t n = a.glyph_count();
  a.get(*f, 24.f, 'A');
  CHECK(a.glyph_count() == n);
  CHECK(a.get(*f, 25.f, 'A') && a.glyph_count() == n + 1);      // another size is another glyph
  const GlyphInfo* sp = a.get(*f, 24.f, ' ');
  CHECK(sp && sp->empty);
  // the atlas pixels under the glyph hold coverage
  const GlyphInfo* g2 = a.get(*f, 24.f, 'A');
  const int x = int((g2->u0 + g2->u1) * 0.5f * float(a.width())), y = int((g2->v0 + g2->v1) * 0.5f * float(a.height()));
  int lit = 0;
  for (int dy = -3; dy <= 3; ++dy)
    for (int dx = -3; dx <= 3; ++dx) lit += a.pixels()[size_t(y + dy) * a.width() + size_t(x + dx)] > 0;
  CHECK(lit > 0);
  // fill it up: it grows, then resets, and keeps answering
  const uint32_t w0 = a.width();
  const uint64_t gen0 = a.generation();
  for (uint32_t cp = 0x21; cp < 0x7F; ++cp)
    for (float px = 20.f; px < 60.f; px += 1.f) a.get(*f, px, cp);
  CHECK(a.width() > w0 || a.generation() != gen0);
  CHECK(a.get(*f, 24.f, 'B'));
}

static void test_text() {
  auto f = load();
  TextStyle st;
  st.font = f;
  st.size = 20.f;
  const FontMetrics m = f->metrics(20.f);
  const TextLayout one = layout_text(nullptr, st, "Hello", 0.f);
  float adv = 0.f;
  const char* s = "Hello";
  for (int i = 0; i < 5; ++i) {
    adv += f->advance(uint8_t(s[i]), 20.f);
    if (i < 4) adv += f->kerning(uint8_t(s[i]), uint8_t(s[i + 1]), 20.f);
  }
  CHECK(near(one.width, adv, 1.0f));
  CHECK(near(one.height, m.line_height(), 1.0f) && one.lines.size() == 1);
  CHECK(one.glyphs.empty());  // measuring only

  const TextLayout two = layout_text(nullptr, st, "Hello\nWorld", 0.f);
  CHECK(two.lines.size() == 2 && near(two.height, 2.f * m.line_height(), 1.0f));

  // wrapping at spaces
  const TextLayout wide = layout_text(nullptr, st, "aaa bbb ccc ddd", 0.f);
  const TextLayout wrapped = layout_text(nullptr, st, "aaa bbb ccc ddd", wide.width * 0.5f);
  CHECK(wrapped.lines.size() >= 2);
  for (const TextLine& l : wrapped.lines) CHECK(l.width <= wide.width * 0.5f + 1.f);
  st.wrap = false;
  CHECK(layout_text(nullptr, st, "aaa bbb ccc ddd", wide.width * 0.5f).lines.size() == 1);
  st.wrap = true;
  // a word wider than the line breaks inside the word
  const TextLayout longw = layout_text(nullptr, st, "WWWWWWWWWWWW", 60.f);
  CHECK(longw.lines.size() >= 2);
  // max lines
  st.max_lines = 1;
  CHECK(layout_text(nullptr, st, "Hello\nWorld", 0.f).lines.size() == 1);
  st.max_lines = 0;

  // alignment
  GlyphAtlas atlas;
  st.h_align = Align::End;
  const TextLayout r = layout_text(&atlas, st, "Hi", 200.f);
  CHECK(!r.lines.empty() && near(r.lines[0].x + r.lines[0].width, 200.f, 1.0f));
  st.h_align = Align::Center;
  const TextLayout c = layout_text(&atlas, st, "Hi", 200.f);
  CHECK(near(c.lines[0].x, (200.f - c.lines[0].width) * 0.5f, 1.0f));
  st.h_align = Align::Start;
  st.v_align = Align::Center;
  const TextLayout v = layout_text(&atlas, st, "Hi", 200.f, 100.f);
  CHECK(!v.glyphs.empty());
  float top = 1e9f;
  for (const GlyphQuad& g : v.glyphs) top = std::min(top, g.y);
  CHECK(top > 20.f && top < 60.f);

  // letter spacing widens
  st.v_align = Align::Start;
  st.letter_spacing = 3.f;
  CHECK(near(layout_text(nullptr, st, "iiii", 0.f).width, layout_text(nullptr, TextStyle{f, 20.f}, "iiii", 0.f).width + 12.f, 1.0f));
  st.letter_spacing = 0.f;

  // glyph quads have UVs inside the atlas and the right size
  const TextLayout q = layout_text(&atlas, st, "A", 0.f);
  CHECK(q.glyphs.size() == 1);
  CHECK(q.glyphs[0].u0 >= 0.f && q.glyphs[0].u1 <= 1.f && q.glyphs[0].v1 <= 1.f);
  CHECK(near(q.glyphs[0].w, std::round(q.glyphs[0].w), 0.001f));

  // missing glyph falls back instead of vanishing; UTF-8 decoding
  const TextLayout cjk = layout_text(&atlas, st, "\xE4\xB8\xAD", 0.f);
  CHECK(cjk.glyphs.size() == 1);
  size_t i = 0;
  CHECK(utf8_next("\xC3\xA9", &i) == 0xE9 && i == 2);
  i = 0;
  CHECK(utf8_next("\xFF", &i) == 0xFFFD && i == 1);

  // carets and picking
  const TextLayout cp = layout_text(&atlas, st, "abc", 0.f);
  float cx;
  uint32_t line;
  caret_position(cp, 0, &cx, &line);
  CHECK(near(cx, 0.f, 0.01f) && line == 0);
  caret_position(cp, 3, &cx, &line);
  CHECK(near(cx, cp.width, 0.5f));
  CHECK(index_at(cp, -5.f, 5.f) == 0);
  CHECK(index_at(cp, cp.width + 50.f, 5.f) == 3);
  caret_position(cp, 1, &cx, &line);
  CHECK(index_at(cp, cx + 0.5f, 5.f) == 1);
}

static void test_free_layout() {
  Tree t;
  NodeId a = box(t, 0, "fill", Size::fill(), Size::fill());
  t[a].margin[0] = 10; t[a].margin[1] = 20; t[a].margin[2] = 30; t[a].margin[3] = 40;
  NodeId b = box(t, 0, "corner", Size::px(50), Size::px(30));
  t[b].anchor_min[0] = t[b].anchor_max[0] = 1.f;
  t[b].anchor_min[1] = t[b].anchor_max[1] = 1.f;
  t[b].pivot[0] = t[b].pivot[1] = 1.f;
  t[b].offset[0] = -5.f; t[b].offset[1] = -6.f;
  NodeId c = box(t, 0, "center", Size::px(100), Size::px(40));
  t[c].anchor_min[0] = t[c].anchor_max[0] = 0.5f;
  t[c].anchor_min[1] = t[c].anchor_max[1] = 0.5f;
  t[c].pivot[0] = t[c].pivot[1] = 0.5f;
  NodeId p = box(t, 0, "pct", Size::percent(0.25f), Size::percent(0.5f));
  t.layout(800, 600);
  expect_rect(t[0].rect, 0, 0, 800, 600);
  expect_rect(t[a].rect, 10, 20, 760, 540);
  expect_rect(t[b].rect, 800 - 5 - 50, 600 - 6 - 30, 50, 30);
  expect_rect(t[c].rect, 350, 280, 100, 40);
  expect_rect(t[p].rect, 0, 0, 200, 300);

  // anchored stretch between two anchors, with padding in the parent
  Tree t2;
  t2[0].padding[0] = t2[0].padding[1] = t2[0].padding[2] = t2[0].padding[3] = 10.f;
  NodeId s = box(t2, 0, "bar", Size::fill(), Size::px(20));
  t2[s].anchor_min[0] = 0.25f; t2[s].anchor_max[0] = 0.75f;
  t2[s].anchor_min[1] = t2[s].anchor_max[1] = 0.f;
  t2.layout(220, 100);
  expect_rect(t2[s].rect, 10 + 50, 10, 100, 20);

  // min / max clamp
  Tree t3;
  NodeId m = box(t3, 0, "m", Size::fill(), Size::fill());
  t3[m].max_size[0] = 300.f; t3[m].min_size[1] = 700.f;
  t3.layout(500, 500);
  expect_rect(t3[m].rect, 0, 0, 300, 700);

  // hierarchy queries
  CHECK(t.find("corner") == b && t.find("nope") == kNoNode);
  NodeId inner = t.add(a, "inner");
  CHECK(t.path_of(inner) == "root/fill/inner");
  CHECK(t.node_count() == 6);
  t.remove(a);
  CHECK(!t.valid(a) && !t.valid(inner) && t.node_count() == 4);
  NodeId again = t.add(0, "again");
  CHECK(t.valid(again));
  t.reparent(again, b);
  CHECK(t[again].parent == b);
  t.reparent(b, again);   // into its own subtree: refused
  CHECK(t[b].parent == 0);
}

static void test_stack_layout() {
  // Row: fixed + two growing children (1 : 3) with spacing
  {
    Tree t;
    t[0].layout = LayoutKind::Row;
    t[0].spacing = 10.f;
    NodeId a = box(t, 0, "a", Size::px(100), Size::fill());
    NodeId b = box(t, 0, "b", Size::fill(), Size::fill());
    NodeId c = box(t, 0, "c", Size::fill(), Size::fill());
    t[b].grow = 1.f;
    t[c].grow = 3.f;
    t.layout(520, 80);
    // 520 - 100 - 2*10 = 400 free -> 100 / 300
    expect_rect(t[a].rect, 0, 0, 100, 80);
    expect_rect(t[b].rect, 110, 0, 100, 80);
    expect_rect(t[c].rect, 220, 0, 300, 80);
  }
  // Column with padding, justify and cross alignment
  {
    Tree t;
    t[0].layout = LayoutKind::Column;
    t[0].padding[0] = t[0].padding[1] = t[0].padding[2] = t[0].padding[3] = 10.f;
    t[0].justify = Justify::Center;
    t[0].align = CrossAlign::Center;
    NodeId a = box(t, 0, "a", Size::px(40), Size::px(20));
    NodeId b = box(t, 0, "b", Size::px(60), Size::px(20));
    t.layout(200, 100);   // inner 180 x 80, content 40 tall -> 20 lead
    expect_rect(t[a].rect, 10 + (180 - 40) * 0.5f, 10 + 20, 40, 20);
    expect_rect(t[b].rect, 10 + (180 - 60) * 0.5f, 10 + 40, 60, 20);
    t[0].justify = Justify::End;
    t.layout(200, 100);
    expect_rect(t[b].rect, 10 + 60.f, 10 + 60, 60, 20);
  }
  // SpaceBetween / SpaceAround, reverse, margins
  {
    Tree t;
    t[0].layout = LayoutKind::Row;
    t[0].justify = Justify::SpaceBetween;
    NodeId a = box(t, 0, "a", Size::px(20), Size::px(10));
    NodeId b = box(t, 0, "b", Size::px(20), Size::px(10));
    NodeId c = box(t, 0, "c", Size::px(20), Size::px(10));
    t.layout(200, 50);
    expect_rect(t[a].rect, 0, 0, 20, 10);
    expect_rect(t[b].rect, 90, 0, 20, 10);
    expect_rect(t[c].rect, 180, 0, 20, 10);
    t[0].justify = Justify::SpaceAround;
    t.layout(200, 50);   // free 140 / 3 = 46.67 per item, half on each side
    expect_rect(t[a].rect, 140.f / 3.f / 2.f, 0, 20, 10);
    t[0].justify = Justify::Start;
    t[0].reverse = true;
    t.layout(200, 50);
    expect_rect(t[c].rect, 0, 0, 20, 10);
    expect_rect(t[a].rect, 40, 0, 20, 10);
    t[0].reverse = false;
    t[b].margin[0] = 5; t[b].margin[2] = 7; t[b].margin[1] = 3;
    t.layout(200, 50);
    expect_rect(t[b].rect, 20 + 5, 3, 20, 10);
    expect_rect(t[c].rect, 20 + 5 + 20 + 7, 0, 20, 10);
  }
  // cross stretch (Fill) and self_align
  {
    Tree t;
    t[0].layout = LayoutKind::Row;
    t[0].align = CrossAlign::Start;
    NodeId a = box(t, 0, "a", Size::px(30), Size::fill());
    NodeId b = box(t, 0, "b", Size::px(30), Size::px(10));
    t[b].self_align = int8_t(CrossAlign::End);
    t.layout(100, 60);
    expect_rect(t[a].rect, 0, 0, 30, 60);
    expect_rect(t[b].rect, 30, 50, 30, 10);
  }
  // wrapping rows
  {
    Tree t;
    t[0].layout = LayoutKind::Row;
    t[0].wrap = true;
    t[0].spacing = 5.f;
    NodeId k[5];
    for (int i = 0; i < 5; ++i) k[i] = box(t, 0, "k", Size::px(40), Size::px(20));
    t.layout(100, 200);   // two per line: 40 + 5 + 40 = 85 <= 100
    expect_rect(t[k[0]].rect, 0, 0, 40, 20);
    expect_rect(t[k[1]].rect, 45, 0, 40, 20);
    expect_rect(t[k[2]].rect, 0, 25, 40, 20);
    expect_rect(t[k[4]].rect, 0, 50, 40, 20);
    CHECK(near(t[0].content_extent[1], 70.f));
  }
  // Auto sizes: a column of fitted rows, parents wrap their children
  {
    Tree t;
    t[0].layout = LayoutKind::Column;
    NodeId panel = box(t, 0, "panel", Size::fill(), Size::fit());
    t[panel].layout = LayoutKind::Row;
    t[panel].padding[0] = t[panel].padding[1] = t[panel].padding[2] = t[panel].padding[3] = 4.f;
    t[panel].spacing = 6.f;
    box(t, panel, "x", Size::px(30), Size::px(12));
    box(t, panel, "y", Size::px(50), Size::px(20));
    NodeId rest = box(t, 0, "rest", Size::fill(), Size::fill());
    t.layout(300, 200);
    expect_rect(t[panel].rect, 0, 0, 300, 20 + 8);
    expect_rect(t[rest].rect, 0, 28, 300, 172);
    // fit width too
    t[panel].width = Size::fit();
    t.layout(300, 200);
    expect_rect(t[panel].rect, 0, 0, 30 + 6 + 50 + 8, 28);
  }
  // hidden children take no space
  {
    Tree t;
    t[0].layout = LayoutKind::Row;
    NodeId a = box(t, 0, "a", Size::px(10), Size::px(10));
    NodeId b = box(t, 0, "b", Size::px(10), Size::px(10));
    t[a].visible = false;
    t.layout(100, 100);
    expect_rect(t[b].rect, 0, 0, 10, 10);
  }
}

static void test_text_layout_in_tree() {
  auto f = load();
  Tree t;
  t[0].layout = LayoutKind::Column;
  NodeId label = box(t, 0, "label", Size::fill(), Size::fit());
  t[label].text = "Hello world";
  t[label].text_style.font = f;
  t[label].text_style.size = 20.f;
  t[label].padding[0] = t[label].padding[2] = 8.f;
  t[label].padding[1] = t[label].padding[3] = 4.f;
  t.layout(400, 300);
  const FontMetrics m = f->metrics(20.f);
  CHECK(near(t[label].rect.h, m.line_height() + 8.f, 1.0f));
  // a narrower box wraps and grows taller
  t.layout(70, 300);
  CHECK(t[label].rect.h > m.line_height() * 1.5f + 8.f);
  // an auto-width button hugs its text
  NodeId btn = box(t, 0, "btn", Size::fit(), Size::fit());
  t[btn].text = "OK";
  t[btn].text_style.font = f;
  t[btn].text_style.size = 20.f;
  t[btn].text_style.wrap = false;
  t.layout(400, 300);
  const TextLayout ok = layout_text(nullptr, t[btn].text_style, "OK", 0.f);
  CHECK(near(t[btn].rect.w, ok.width, 1.0f));
}

static void test_grid_and_scroll() {
  Tree t;
  t[0].layout = LayoutKind::Grid;
  t[0].columns = 3;
  t[0].spacing = 6.f;
  t[0].cell_height = 40.f;
  NodeId k[7];
  for (int i = 0; i < 7; ++i) k[i] = box(t, 0, "cell", Size::fill(), Size::fill());
  t.layout(312, 400);   // (312 - 12) / 3 = 100
  expect_rect(t[k[0]].rect, 0, 0, 100, 40);
  expect_rect(t[k[1]].rect, 106, 0, 100, 40);
  expect_rect(t[k[2]].rect, 212, 0, 100, 40);
  expect_rect(t[k[3]].rect, 0, 46, 100, 40);
  expect_rect(t[k[6]].rect, 0, 92, 100, 40);
  CHECK(near(t[0].content_extent[1], 132.f));
  // scrolling shifts children
  t[0].scroll[1] = 30.f;
  t.layout(312, 400);
  expect_rect(t[k[0]].rect, 0, -30, 100, 40);
  // row heights follow the tallest cell when cell_height is 0
  t[0].scroll[1] = 0.f;
  t[0].cell_height = 0.f;
  t[k[1]].height = Size::px(70);
  t.layout(312, 400);
  expect_rect(t[k[0]].rect, 0, 0, 100, 70);
  expect_rect(t[k[3]].rect, 0, 76, 100, 0);
  // a Column used as a scroll view reports its content extent
  Tree s;
  s[0].layout = LayoutKind::Column;
  s[0].spacing = 2.f;
  for (int i = 0; i < 10; ++i) box(s, 0, "row", Size::fill(), Size::px(30));
  s.layout(100, 100);
  CHECK(near(s[0].content_extent[1], 10 * 30 + 9 * 2));
}

static void test_hit() {
  Tree t;
  NodeId back = box(t, 0, "back", Size::px(200), Size::px(200));
  t[back].color = {0.2f, 0.2f, 0.2f, 1.f};
  NodeId front = box(t, 0, "front", Size::px(100), Size::px(100));
  t[front].color = {1, 0, 0, 1};
  t[front].offset[0] = t[front].offset[1] = 50.f;
  NodeId ghost = box(t, 0, "ghost", Size::px(300), Size::px(300));   // draws nothing: Auto lets pointers through
  NodeId block = box(t, 0, "block", Size::px(20), Size::px(20));
  t[block].offset[0] = 250.f;
  t[block].pointer = Pointer::Block;
  NodeId pass = box(t, 0, "pass", Size::px(40), Size::px(40));
  t[pass].color = {0, 1, 0, 1};
  t[pass].pointer = Pointer::Pass;
  t[pass].offset[0] = 300.f;
  t.layout(800, 600);
  CHECK(t.hit_test(60, 60) == front);
  CHECK(t.hit_test(10, 10) == back);
  CHECK(t.hit_test(260, 10) == block);
  CHECK(t.hit_test(500, 500) == kNoNode);
  CHECK(t.hit_test(310, 10) == kNoNode);   // Pass
  (void)ghost;
  t[front].visible = false;
  CHECK(t.hit_test(60, 60) == back);
  t[front].visible = true;
  // clipping: a child hanging out of a clipping parent is not hittable outside it
  NodeId clip = box(t, back, "clip", Size::px(50), Size::px(50));
  t[clip].clip = true;
  NodeId child = box(t, clip, "child", Size::px(100), Size::px(100));
  t[child].color = {0, 0, 1, 1};
  t.layout(800, 600);
  CHECK(t.hit_test(25, 25) == child);
  CHECK(t.hit_test(75, 25) != child);
  expect_rect(t.clip_of(child), 0, 0, 50, 50);
}

static int count_mode(const UiFrame& f, DrawMode m) {
  int n = 0;
  for (size_t i = 0; i < f.vertices.size(); i += 4) n += f.vertices[i].mode == float(m);
  return n;
}

static void test_draw() {
  auto f = load();
  Tree t;
  t[0].layout = LayoutKind::Column;
  t[0].padding[0] = t[0].padding[1] = t[0].padding[2] = t[0].padding[3] = 10.f;
  NodeId panel = box(t, 0, "panel", Size::fill(), Size::px(60));
  t[panel].color = {0.1f, 0.2f, 0.3f, 0.8f};
  t[panel].radius = 8.f;
  t[panel].border = 2.f;
  NodeId lab = box(t, panel, "lab", Size::fill(), Size::fill());
  t[lab].text = "Hi";
  t[lab].text_style.font = f;
  t[lab].text_style.size = 20.f;
  GlyphAtlas atlas;
  UiFrame fr;
  t.layout(200, 100);
  build_draw(t, atlas, 1.f, &fr);
  CHECK(fr.width == 200 && fr.height == 100);
  CHECK(count_mode(fr, DrawMode::Solid) == 1 && count_mode(fr, DrawMode::Ring) == 1 && count_mode(fr, DrawMode::Glyph) == 2);
  CHECK(fr.indices.size() == fr.vertices.size() / 4 * 6);
  // the panel's box: centre / half extents in device pixels
  const UiVertex& v0 = fr.vertices[0];
  CHECK(near(v0.cx, 10 + 90) && near(v0.cy, 10 + 30) && near(v0.hx, 90) && near(v0.hy, 30) && near(v0.radius, 8.f));
  CHECK(near(v0.a, 0.8f));
  // solid, ring, then glyphs: paint order -> three batches (solid, solid again for the ring, atlas)
  CHECK(fr.batches.size() >= 2 && fr.batches.back().texture == kAtlasTexture);
  uint32_t total = 0;
  for (const UiBatch& b : fr.batches) total += b.index_count;
  CHECK(total == fr.indices.size());

  // scale doubles every device measurement, glyphs come from a bigger raster
  UiFrame fr2;
  build_draw(t, atlas, 2.f, &fr2);
  CHECK(fr2.width == 400 && fr2.height == 200);
  CHECK(near(fr2.vertices[0].hx, 180) && near(fr2.vertices[0].radius, 16.f));
  float h1 = 0.f, h2 = 0.f;
  for (size_t i = 0; i < fr.vertices.size(); i += 4) if (fr.vertices[i].mode == float(DrawMode::Glyph)) h1 = std::max(h1, fr.vertices[i + 2].y - fr.vertices[i].y);
  for (size_t i = 0; i < fr2.vertices.size(); i += 4) if (fr2.vertices[i].mode == float(DrawMode::Glyph)) h2 = std::max(h2, fr2.vertices[i + 2].y - fr2.vertices[i].y);
  CHECK(h2 > h1 * 1.7f);

  // opacity multiplies down the tree; invisible / transparent subtrees emit nothing
  t[panel].opacity = 0.5f;
  build_draw(t, atlas, 1.f, &fr);
  CHECK(near(fr.vertices[0].a, 0.4f));
  t[panel].opacity = 0.f;
  build_draw(t, atlas, 1.f, &fr);
  CHECK(fr.vertices.empty());
  t[panel].opacity = 1.f;
  t[panel].visible = false;
  build_draw(t, atlas, 1.f, &fr);
  CHECK(fr.vertices.empty());
  t[panel].visible = true;

  // clipping becomes a scissor, and different scissors split batches
  t[panel].clip = true;
  build_draw(t, atlas, 1.f, &fr);
  bool scissored = false;
  for (const UiBatch& b : fr.batches) scissored |= b.clip[0] == 10 && b.clip[1] == 10 && b.clip[2] == 180 && b.clip[3] == 60 && b.texture == kAtlasTexture;
  CHECK(scissored);
  t[panel].clip = false;

  // an image node: stretch, fit and 9-slice
  NodeId img = box(t, 0, "img", Size::px(100), Size::px(50));
  t[img].texture = 3;
  t[img].image_size[0] = 20.f; t[img].image_size[1] = 20.f;
  t.layout(200, 200);
  build_draw(t, atlas, 1.f, &fr);
  CHECK(count_mode(fr, DrawMode::Image) == 1);
  t[img].image_mode = ImageMode::Fit;
  build_draw(t, atlas, 1.f, &fr);
  size_t last = fr.vertices.size() - 4;
  CHECK(near(fr.vertices[last + 2].x - fr.vertices[last].x, 50.f) && near(fr.vertices[last + 2].y - fr.vertices[last].y, 50.f));
  t[img].image_mode = ImageMode::Cover;
  build_draw(t, atlas, 1.f, &fr);
  last = fr.vertices.size() - 4;
  CHECK(near(fr.vertices[last + 2].x - fr.vertices[last].x, 100.f));
  CHECK(fr.vertices[last].v > 0.f && fr.vertices[last + 2].v < 1.f);  // top and bottom cropped
  t[img].image_mode = ImageMode::Slice;
  t[img].slice[0] = t[img].slice[1] = t[img].slice[2] = t[img].slice[3] = 5.f;
  build_draw(t, atlas, 1.f, &fr);
  CHECK(count_mode(fr, DrawMode::Image) == 9);
  for (const UiBatch& b : fr.batches) CHECK(b.index_count % 6 == 0);
}

static void test_atlas_churn_in_draw() {
  // a frame that overflows a tiny atlas still ends up with consistent quads
  auto f = load();
  Tree t;
  NodeId lab = box(t, 0, "lab", Size::fill(), Size::fill());
  t[lab].text = "The quick brown fox jumps over the lazy dog 0123456789";
  t[lab].text_style.font = f;
  t[lab].text_style.size = 18.f;
  GlyphAtlas atlas(64, 2048);
  UiFrame fr;
  t.layout(400, 100);
  build_draw(t, atlas, 1.f, &fr);
  CHECK(count_mode(fr, DrawMode::Glyph) > 30);
  for (size_t i = 0; i < fr.vertices.size(); i += 4) {
    if (fr.vertices[i].mode != float(DrawMode::Glyph)) continue;
    CHECK(fr.vertices[i].u >= 0.f && fr.vertices[i + 2].u <= 1.001f && fr.vertices[i + 2].v <= 1.001f);
  }
}

int main() {
  test_font();
  test_atlas();
  test_text();
  test_free_layout();
  test_stack_layout();
  test_text_layout_in_tree();
  test_grid_and_scroll();
  test_hit();
  test_draw();
  test_atlas_churn_in_draw();
  std::puts("ui: ok");
  return 0;
}
