// Runtime UI widgets: input -> state, events, focus navigation, scrolling, text editing, themes and tweens, driven by scripted input on a laid-out tree.
#include <cmath>
#include <cstdio>

#include "check.h"
#include "ui/widgets.h"
using namespace ignis::ui;

static bool near(float a, float b, float eps = 0.01f) { return std::fabs(a - b) <= eps; }
static std::shared_ptr<Font> load(const char* file) {
  std::string err;
  auto f = Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/" + file, &err);
  CHECK(f);
  return f;
}

struct Fixture {
  Context ctx;
  float W = 400, H = 600;
  Fixture() : ctx(Theme::dark(load("DejaVuSans.ttf"), load("DejaVuSans-Bold.ttf"))) {
    ctx.tree[0].layout = LayoutKind::Column;
    ctx.tree[0].padding[0] = ctx.tree[0].padding[1] = ctx.tree[0].padding[2] = ctx.tree[0].padding[3] = 10.f;
    ctx.tree[0].spacing = 8.f;
  }
  void frame(float dt = 0.016f, int n = 1) {
    for (int i = 0; i < n; ++i) { ctx.update(dt); ctx.tree.layout(W, H); }
  }
  void settle() { frame(0.05f, 20); }
  Rect rect(NodeId id) { return ctx.tree[id].rect; }
  float cx(NodeId id) { return rect(id).x + rect(id).w * 0.5f; }
  float cy(NodeId id) { return rect(id).y + rect(id).h * 0.5f; }
  void click(NodeId id) {
    ctx.on_pointer_move(cx(id), cy(id));
    ctx.on_pointer_button(cx(id), cy(id), 0, true);
    ctx.on_pointer_button(cx(id), cy(id), 0, false);
  }
  std::vector<UiEvent> events() { return ctx.take_events(); }
  static int count(const std::vector<UiEvent>& v, UiEvent::Type t, NodeId n = kNoNode) {
    int c = 0;
    for (const auto& e : v) c += e.type == t && (n == kNoNode || e.node == n);
    return c;
  }
};

static void test_ease() {
  for (Ease e : {Ease::Linear, Ease::InQuad, Ease::OutQuad, Ease::InOutQuad, Ease::OutCubic, Ease::InOutCubic, Ease::OutBack, Ease::OutBounce}) {
    CHECK(near(ease(e, 0.f), 0.f, 1e-4f) && near(ease(e, 1.f), 1.f, 1e-4f));
    float prev = -1.f;
    if (e != Ease::OutBack && e != Ease::OutBounce)
      for (int i = 0; i <= 20; ++i) { const float v = ease(e, float(i) / 20.f); CHECK(v >= prev - 1e-5f); prev = v; }
  }
  CHECK(ease(Ease::OutBack, 0.8f) > 1.f);                  // overshoots
  CHECK(near(ease(Ease::InOutQuad, 0.5f), 0.5f));
  CHECK(ease(Ease::OutQuad, 0.5f) > 0.5f && ease(Ease::InQuad, 0.5f) < 0.5f);
}

static void test_button() {
  Fixture f;
  Context& c = f.ctx;
  NodeId a = c.button(0, "A"), b = c.button(0, "B");
  f.frame();
  CHECK(near(f.rect(a).h, 36.f) && near(f.rect(a).w, 380.f) && near(f.rect(b).y, 10 + 36 + 8));
  CHECK(c.tree[c.widget(a)->part[0]].text == "A");
  // hover blends toward the hover look over the style's duration
  const Color n0 = c.tree[a].color;
  c.on_pointer_move(f.cx(a), f.cy(a));
  CHECK(c.hovered() == a && c.pointer_over_ui());
  f.frame(0.03f);
  const float mid = c.tree[a].color.r;
  f.frame(0.2f);
  const float end = c.tree[a].color.r;
  CHECK(std::fabs(end - n0.r) > 0.01f);
  CHECK((mid - n0.r) * (end - n0.r) > 0.f && std::fabs(mid - n0.r) < std::fabs(end - n0.r));
  CHECK(near(end, c.widget(a)->style.hover.bg.r, 0.01f));
  auto ev = f.events();
  CHECK(Fixture::count(ev, UiEvent::Type::Hover, a) == 1);
  c.on_pointer_move(f.cx(a), 5.f);   // off the button (padding)
  CHECK(c.hovered() == kNoNode && Fixture::count(f.events(), UiEvent::Type::Unhover, a) == 1);
  // click = press + release inside
  f.click(a);
  ev = f.events();
  CHECK(Fixture::count(ev, UiEvent::Type::Click, a) == 1);
  CHECK(Fixture::count(ev, UiEvent::Type::FocusGained, a) == 1 && c.focused() == a);
  // press inside, release outside: no click
  c.on_pointer_move(f.cx(a), f.cy(a));
  c.on_pointer_button(f.cx(a), f.cy(a), 0, true);
  CHECK(c.widget(a)->pressed);
  c.on_pointer_move(f.cx(b), f.cy(b));
  c.on_pointer_button(f.cx(b), f.cy(b), 0, false);
  CHECK(Fixture::count(f.events(), UiEvent::Type::Click) == 0 && !c.widget(a)->pressed);
  // disabled: nothing happens, look dims
  c.set_enabled(b, false);
  f.click(b);
  CHECK(Fixture::count(f.events(), UiEvent::Type::Click) == 0);
  f.settle();
  CHECK(c.tree[b].color.a < c.widget(a)->style.normal.bg.a * 0.6f);
  // clicking empty space reports "not over UI" and drops focus
  c.on_pointer_move(f.cx(a), 590.f);
  CHECK(!c.pointer_over_ui());
  c.on_pointer_button(f.cx(a), 590.f, 0, true);
  c.on_pointer_button(f.cx(a), 590.f, 0, false);
  CHECK(c.focused() == kNoNode);
  // callbacks run synchronously
  int calls = 0;
  c.set_callback(a, [&](const UiEvent& e) { calls += e.type == UiEvent::Type::Click; });
  f.click(a);
  CHECK(calls == 1);
  // label change
  c.set_label(a, "Renamed");
  CHECK(c.tree[c.widget(a)->part[0]].text == "Renamed");
}

static void test_toggle() {
  Fixture f;
  Context& c = f.ctx;
  NodeId t = c.toggle(0, "Sound", false);
  f.settle();
  const Widget* w = c.widget(t);
  CHECK(near(c.tree[w->part[1]].color.a, 0.f, 0.01f));   // no check mark
  f.click(t);
  auto ev = f.events();
  CHECK(Fixture::count(ev, UiEvent::Type::Toggled, t) == 1 && c.widget(t)->checked);
  for (const auto& e : ev) if (e.type == UiEvent::Type::Toggled) CHECK(e.value == 1.f);
  f.settle();
  CHECK(c.tree[w->part[1]].color.a > 0.9f);              // mark faded in
  CHECK(near(c.tree[w->part[0]].color.b, c.theme.accent.b, 0.02f));   // box filled with the accent
  f.click(t);
  CHECK(!c.widget(t)->checked);
  c.set_checked(t, true, true);
  CHECK(Fixture::count(f.events(), UiEvent::Type::Toggled) == 2 && c.widget(t)->checked);
  // the label is part of the hit area
  c.set_checked(t, false);
  f.frame();
  const Rect lab = c.tree[w->part[2]].rect;
  c.on_pointer_move(lab.x + 5, lab.y + 5);
  c.on_pointer_button(lab.x + 5, lab.y + 5, 0, true);
  c.on_pointer_button(lab.x + 5, lab.y + 5, 0, false);
  CHECK(c.widget(t)->checked);
}

static void test_slider() {
  Fixture f;
  Context& c = f.ctx;
  NodeId s = c.slider(0, 0.25f, 0.f, 1.f);
  f.frame();
  const Widget* w = c.widget(s);
  CHECK(near(c.tree[w->part[2]].anchor_min[0], 0.25f));
  const Rect in = c.tree[s].content_rect();
  c.on_pointer_move(in.x + in.w * 0.5f, f.cy(s));
  c.on_pointer_button(in.x + in.w * 0.5f, f.cy(s), 0, true);
  CHECK(near(c.widget(s)->value, 0.5f, 0.01f));
  // drag past the end clamps; below the start clamps
  c.on_pointer_move(in.x + in.w + 80.f, f.cy(s));
  CHECK(near(c.widget(s)->value, 1.f));
  c.on_pointer_move(in.x - 80.f, f.cy(s) + 30.f);   // dragging keeps working off the track
  CHECK(near(c.widget(s)->value, 0.f));
  c.on_pointer_button(0, 0, 0, false);
  auto ev = f.events();
  float last = -1;
  for (const auto& e : ev) if (e.type == UiEvent::Type::SliderChanged) last = e.value;
  CHECK(near(last, 0.f) && Fixture::count(ev, UiEvent::Type::SliderChanged) == 3);
  // stepping + custom range
  c.set_range(s, 10.f, 20.f, 2.5f);
  c.set_value(s, 13.f, true);
  CHECK(near(c.widget(s)->value, 12.5f));
  f.frame();
  CHECK(near(c.tree[w->part[2]].anchor_min[0], 0.25f) && near(c.tree[w->part[1]].anchor_max[0], 0.25f));
  c.focus(s);
  f.events();
  CHECK(c.on_key(Key::Right, true));
  CHECK(near(c.widget(s)->value, 15.f));
  CHECK(c.on_nav(Nav::Left) && c.on_nav(Nav::Left));
  CHECK(near(c.widget(s)->value, 10.f));
  CHECK(Fixture::count(f.events(), UiEvent::Type::SliderChanged) == 3);
  c.set_value(s, 15.f);   // silent
  CHECK(Fixture::count(f.events(), UiEvent::Type::SliderChanged) == 0);
  CHECK(c.tree[w->part[2]].border > 0.f);
}

static void test_text_field() {
  Fixture f;
  Context& c = f.ctx;
  NodeId t = c.text_field(0, "", "name...");
  NodeId other = c.button(0, "x");
  f.frame();
  const Widget* w = c.widget(t);
  CHECK(c.tree[w->part[0]].text == "name...");   // placeholder, dimmed
  CHECK(c.tree[w->part[0]].text_color.a < 0.7f);
  CHECK(!c.wants_text_input());
  f.click(t);
  CHECK(c.focused() == t && c.wants_text_input());
  CHECK(c.on_text("h\xC3\xA9llo"));
  CHECK(w->text == "h\xC3\xA9llo" && w->caret == 6);
  f.frame();
  CHECK(c.tree[w->part[0]].text == "h\xC3\xA9llo" && c.tree[w->part[1]].visible);
  // utf-8 aware editing: left over the 2-byte character, backspace removes it whole
  c.on_key(Key::Left, true); c.on_key(Key::Left, true); c.on_key(Key::Left, true);   // before 'l' (1) after 'h'... caret: 5, 4, 3
  CHECK(w->caret == 3);
  c.on_key(Key::Backspace, true);                  // removes "é"
  CHECK(w->text == "hllo" && w->caret == 1);
  c.on_key(Key::Delete, true);
  CHECK(w->text == "hlo");
  c.on_key(Key::Home, true);
  CHECK(w->caret == 0);
  c.on_key(Key::End, true, kShift);                // select all with shift
  CHECK(w->anchor == 0 && w->caret == 3);
  f.frame();
  CHECK(c.tree[w->part[2]].visible && c.tree[w->part[2]].width.value > 5.f);
  c.on_text("Z");                                  // typing replaces the selection
  CHECK(w->text == "Z" && w->caret == 1 && w->anchor == 1);
  // clipboard: ctrl+A, ctrl+C, End, ctrl+V
  c.on_key(Key::A, true, kCtrl);
  c.on_key(Key::C, true, kCtrl);
  c.on_key(Key::End, true);
  c.on_key(Key::V, true, kCtrl);
  CHECK(w->text == "ZZ");
  c.on_key(Key::A, true, kCtrl);
  c.on_key(Key::X, true, kCtrl);
  CHECK(w->text.empty());
  c.on_key(Key::V, true, kCtrl);
  CHECK(w->text == "ZZ");
  // newlines become spaces, control characters vanish
  c.set_text(t, "");
  c.on_text("a\nb\x01" "c");
  CHECK(w->text == "a bc");
  // max length counts characters
  c.set_text(t, "");
  c.widget(t)->max_chars = 3;
  c.on_text("ab\xC3\xA9" "cd");
  CHECK(w->text == "ab\xC3\xA9");
  c.widget(t)->max_chars = 0;
  // events
  f.events();
  c.on_text("!");
  c.on_key(Key::Enter, true);
  auto ev = f.events();
  CHECK(Fixture::count(ev, UiEvent::Type::TextChanged, t) == 1 && Fixture::count(ev, UiEvent::Type::TextSubmitted, t) == 1);
  for (const auto& e : ev) if (e.type == UiEvent::Type::TextSubmitted) CHECK(e.text == "ab\xC3\xA9!");
  // mouse: click in the middle of the text puts the caret there; drag selects
  c.set_text(t, "0123456789");
  f.frame();
  const Node& tn = c.tree[w->part[0]];
  const Rect tr = tn.rect;
  c.on_pointer_move(tr.x + tr.w * 0.5f, f.cy(t));
  c.on_pointer_button(tr.x + tr.w * 0.5f, f.cy(t), 0, true);
  const uint32_t mid = w->caret;
  CHECK(mid >= 4 && mid <= 6 && w->anchor == mid);
  c.on_pointer_move(tr.x + tr.w - 1.f, f.cy(t));
  CHECK(w->caret >= 9 && w->anchor == mid);
  c.on_pointer_button(tr.x, f.cy(t), 0, false);
  // long text scrolls horizontally to keep the caret visible
  c.set_text(t, std::string(80, 'm'));
  f.frame(0.016f, 2);
  CHECK(w->text_scroll > 50.f);
  c.on_key(Key::Home, true);
  f.frame(0.016f, 2);
  CHECK(near(w->text_scroll, 0.f));
  // Escape blurs and reports Cancel
  f.events();
  c.on_key(Key::Escape, true);
  CHECK(c.focused() == kNoNode && Fixture::count(f.events(), UiEvent::Type::Cancel, t) == 1);
  CHECK(!c.on_text("x"));
  (void)other;
}

static void test_focus_nav() {
  Fixture f;
  Context& c = f.ctx;
  NodeId b1 = c.button(0, "1"), b2 = c.button(0, "2"), b3 = c.button(0, "3");
  c.set_enabled(b2, false);
  NodeId row = c.panel(0, LayoutKind::Row);
  NodeId l = c.button(row, "L"), r = c.button(row, "R");
  f.frame();
  CHECK(c.focused() == kNoNode);
  CHECK(c.on_key(Key::Tab, true) && c.focused() == b1);
  c.on_key(Key::Tab, true);
  CHECK(c.focused() == b3);   // the disabled button is skipped
  c.on_key(Key::Tab, true);
  CHECK(c.focused() == l);
  c.on_key(Key::Tab, true);
  CHECK(c.focused() == r);
  c.on_key(Key::Tab, true);
  CHECK(c.focused() == b1);   // wraps
  c.on_key(Key::Tab, true, kShift);
  CHECK(c.focused() == r);    // and backwards
  // spatial: Left goes to the neighbour in the row, Up to the button above the row, Down from the top goes toward it again
  c.on_nav(Nav::Left);
  CHECK(c.focused() == l);
  c.on_nav(Nav::Up);
  CHECK(c.focused() == b3);
  c.on_nav(Nav::Up);
  CHECK(c.focused() == b1);   // b2 is disabled
  CHECK(!c.on_nav(Nav::Up) && c.focused() == b1);   // nothing above: stays, reports not handled
  c.on_nav(Nav::Down);
  CHECK(c.focused() == b3);
  c.on_nav(Nav::Right);       // nothing to the right of a full-width button
  CHECK(c.focused() == b3);
  // accept = click, with the pressed look flashing
  f.events();
  CHECK(c.on_key(Key::Enter, true));
  CHECK(Fixture::count(f.events(), UiEvent::Type::Click, b3) == 1);
  CHECK(c.widget(b3)->flash > 0.f);
  f.settle();
  CHECK(c.tree[b3].border_color.b > 0.9f && c.tree[b3].border >= 2.f);   // focus outline colour
  c.on_nav(Nav::Cancel);
  CHECK(Fixture::count(f.events(), UiEvent::Type::Cancel, b3) == 1);
  // gamepad-style: with nothing focused, Cancel / Accept do nothing but a direction focuses the first widget
  c.focus(kNoNode);
  CHECK(!c.on_nav(Nav::Accept) && !c.on_nav(Nav::Cancel));
  CHECK(c.on_nav(Nav::Down) && c.focused() == b1);
  // hidden widgets are not focusable
  c.tree[b1].visible = false;
  c.focus(kNoNode);
  c.on_nav(Nav::Next);
  CHECK(c.focused() == b3);
  // focusing an unfocusable / disabled widget is refused
  c.focus(b2);
  CHECK(c.focused() == kNoNode);
}

static void test_scroll() {
  Fixture f;
  Context& c = f.ctx;
  NodeId sv = c.scroll_view(0);
  c.tree[sv].height = Size::px(200);
  NodeId content = c.content_of(sv);
  NodeId first = c.button(content, "first");
  std::vector<NodeId> btns;
  for (int i = 0; i < 14; ++i) btns.push_back(c.button(content, "item"));
  f.settle();
  const Widget* w = c.widget(sv);
  // 15 buttons of 36 with 8 spacing = 15*36 + 14*8 = 652 tall
  CHECK(near(c.tree[content].rect.h, 652.f));
  CHECK(c.tree[w->part[1]].visible);   // a scroll bar appears
  const Node& th = c.tree[w->part[2]];
  CHECK(near(th.anchor_min[1], 0.f) && near(th.anchor_max[1], 200.f / 652.f, 0.01f));
  // wheel: moves the target at once, the view follows smoothly, never past the ends
  CHECK(c.on_scroll(f.cx(sv), f.cy(sv), 0.f, -1.f));
  CHECK(near(w->scroll_target, 48.f));
  f.frame(0.016f);
  CHECK(w->scroll > 0.f && w->scroll < 48.f);
  f.settle();
  CHECK(near(w->scroll, 48.f, 0.2f) && near(f.rect(first).y, 10 - 48.f, 0.5f));
  c.on_scroll(f.cx(sv), f.cy(sv), 0.f, 1000.f);
  f.settle();
  CHECK(near(w->scroll, 0.f));
  c.on_scroll(f.cx(sv), f.cy(sv), 0.f, -1000.f);
  f.settle();
  CHECK(near(w->scroll, 652.f - 200.f, 0.5f));
  CHECK(!c.on_scroll(390.f, 590.f, 0.f, -1.f));   // not over a scroll view: not consumed
  // thumb drag: grabbing the middle of the thumb and moving it down scrolls proportionally
  c.scroll_to(sv, 0.f, false);
  f.frame();
  const Rect th_r = c.tree[w->part[2]].rect, track = c.tree[w->part[1]].rect;
  const float gx = th_r.x + th_r.w * 0.5f, gy = th_r.y + th_r.h * 0.5f;
  c.on_pointer_move(gx, gy);
  c.on_pointer_button(gx, gy, 0, true);
  CHECK(w->dragging_thumb);
  c.on_pointer_move(gx, gy + track.h * 0.25f);
  c.on_pointer_button(gx, gy, 0, false);
  CHECK(near(w->scroll, 0.25f * 652.f, 4.f));
  // scroll_to without smoothing, clamped
  c.scroll_to(sv, 99999.f, false);
  CHECK(near(w->scroll, 652.f - 200.f, 0.5f));
  c.scroll_to(sv, 0.f, false);
  f.frame();
  // focusing a button far down scrolls it into view
  c.focus(btns[12]);
  f.settle();
  const Rect vr = c.tree[sv].rect, br = f.rect(btns[12]);
  CHECK(br.y >= vr.y - 0.5f && br.y + br.h <= vr.y + vr.h + 0.5f);
  // content that fits: no bar
  Fixture g;
  NodeId s2 = g.ctx.scroll_view(0);
  g.ctx.tree[s2].height = Size::px(200);
  g.ctx.button(g.ctx.content_of(s2), "only");
  g.settle();
  CHECK(!g.ctx.tree[g.ctx.widget(s2)->part[1]].visible);
  // the pointer can still click buttons inside a scrolled view
  c.scroll_to(sv, 100.f, false);
  f.frame();
  f.events();
  NodeId vis = kNoNode;
  for (NodeId b : btns) if (f.rect(b).y > vr.y + 4 && f.rect(b).y + f.rect(b).h < vr.y + vr.h - 4) { vis = b; break; }
  CHECK(vis != kNoNode);
  f.click(vis);
  CHECK(Fixture::count(f.events(), UiEvent::Type::Click, vis) == 1);
  // content outside the clip is not hittable
  const Rect cl = c.tree[sv].rect;
  c.on_pointer_move(f.cx(vis), cl.y + cl.h + 20.f);
  CHECK(c.hovered() != vis);
}

static void test_list() {
  Fixture f;
  Context& c = f.ctx;
  NodeId ls = c.list(0);
  c.tree[ls].height = Size::px(150);
  std::vector<NodeId> items;
  for (int i = 0; i < 12; ++i) items.push_back(c.list_add(ls, "Item " + std::to_string(i)));
  f.settle();
  CHECK(c.list_size(ls) == 12 && c.widget(ls)->selected == -1);
  // click selects
  f.click(items[1]);
  auto ev = f.events();
  CHECK(c.widget(ls)->selected == 1 && c.widget(items[1])->checked && !c.widget(items[0])->checked);
  int sel = -9;
  for (const auto& e : ev) if (e.type == UiEvent::Type::ListSelected) { sel = e.index; CHECK(e.node == ls); }
  CHECK(sel == 1 && c.focused() == ls);
  f.settle();
  CHECK(near(c.tree[items[1]].color.b, c.theme.accent.b, 0.02f));   // selected look
  // keys move the selection and scroll it into view; accept activates
  for (int i = 0; i < 8; ++i) CHECK(c.on_key(Key::Down, true));
  CHECK(c.widget(ls)->selected == 9);
  f.settle();
  const Rect vr = c.tree[ls].rect, ir = f.rect(items[9]);
  CHECK(ir.y >= vr.y - 0.5f && ir.y + ir.h <= vr.y + vr.h + 0.5f);
  f.events();
  c.on_key(Key::Enter, true);
  auto ev2 = f.events();
  CHECK(Fixture::count(ev2, UiEvent::Type::ListActivated, ls) == 1);
  for (const auto& e : ev2) if (e.type == UiEvent::Type::ListActivated) CHECK(e.index == 9);
  c.on_key(Key::Up, true);
  CHECK(c.widget(ls)->selected == 8);
  // at the ends the selection stays and focus moves on
  NodeId below = c.button(0, "below");
  f.frame();
  c.select(ls, 11, true);
  CHECK(!c.on_nav(Nav::Down) || c.focused() == below);
  // programmatic selection (silent) and out-of-range
  f.events();
  c.select(ls, 3);
  CHECK(c.widget(ls)->selected == 3 && Fixture::count(f.events(), UiEvent::Type::ListSelected) == 0);
  c.select(ls, 99);
  CHECK(c.widget(ls)->selected == -1);
  // clear
  c.list_clear(ls);
  CHECK(c.list_size(ls) == 0 && c.widget(items[0]) == nullptr);
  f.frame();
  items.assign(1, c.list_add(ls, "again"));
  CHECK(c.list_size(ls) == 1 && c.widget(items[0]) != nullptr);
}

static void test_animation_and_theme() {
  Fixture f;
  Context& c = f.ctx;
  NodeId p = c.panel(0, LayoutKind::Free);
  c.tree[p].height = Size::px(50);
  NodeId box = c.tree.add(p, "box");
  c.tree[box].width = c.tree[box].height = Size::px(20);
  c.animate(box, Prop::Opacity, 0.f, 1.f, Ease::Linear);
  CHECK(c.animating(box));
  f.frame(0.5f);
  CHECK(near(c.tree[box].opacity, 0.5f, 0.01f));
  f.events();
  f.frame(0.6f);
  CHECK(near(c.tree[box].opacity, 0.f) && !c.animating(box));
  auto ev = f.events();
  CHECK(Fixture::count(ev, UiEvent::Type::AnimationDone, box) == 1);
  // offsets and sizes; a second animation of the same property replaces the first
  c.animate(box, Prop::OffsetX, 100.f, 1.f, Ease::Linear);
  f.frame(0.5f);
  c.animate(box, Prop::OffsetX, 0.f, 1.f, Ease::Linear);
  f.frame(0.5f);
  CHECK(near(c.tree[box].offset[0], 25.f, 0.5f));   // from 50 halfway back to 0
  c.animate(box, Prop::Width, 80.f, 0.2f, Ease::Linear);
  f.frame(0.3f);
  CHECK(c.tree[box].width.mode == SizeMode::Fixed && near(c.tree[box].width.value, 80.f));
  // removing a node drops its animations
  c.animate(box, Prop::OffsetY, 10.f, 1.f);
  c.remove(box);
  CHECK(!c.tree.valid(box));
  f.frame(0.1f);

  // themes restyle existing widgets
  NodeId b = c.button(0, "themed");
  f.settle();
  const Color dark_bg = c.tree[b].color;
  c.set_theme(Theme::light_theme(c.theme.font, c.theme.bold));
  CHECK(c.tree[b].color.r > dark_bg.r + 0.3f);
  CHECK(c.tree[c.widget(b)->part[0]].text_color.r < 0.3f);   // dark text on the light theme
  c.set_theme(Theme::dark(c.theme.font, c.theme.bold));
  CHECK(near(c.tree[b].color.r, dark_bg.r, 0.01f));
  // palette edits + rebuild()
  c.theme.accent = {1.f, 0.f, 0.f, 1.f};
  c.theme.rebuild();
  c.set_theme(c.theme);
  NodeId t = c.toggle(0, "red", true);
  f.settle();
  CHECK(near(c.tree[c.widget(t)->part[0]].color.r, 1.f, 0.01f) && near(c.tree[c.widget(t)->part[0]].color.b, 0.f, 0.01f));
  // zero-duration styles snap
  c.widget(b)->style.duration = 0.f;
  c.on_pointer_move(f.cx(b), f.cy(b));
  f.frame(0.001f);
  CHECK(near(c.tree[b].color.r, c.widget(b)->style.hover.bg.r, 0.001f));
}

static void test_remove_and_state() {
  Fixture f;
  Context& c = f.ctx;
  NodeId pan = c.panel(0, LayoutKind::Column);
  NodeId b = c.button(pan, "x");
  NodeId s = c.slider(pan, 0.5f);
  f.frame();
  f.click(b);
  CHECK(c.focused() == b);
  c.on_pointer_move(f.cx(s), f.cy(s));
  c.remove(pan);
  CHECK(c.focused() == kNoNode && c.hovered() == kNoNode);
  CHECK(c.widget(b) == nullptr && c.widget(s) == nullptr);
  f.frame();
  c.on_pointer_move(5.f, 5.f);
  CHECK(c.hovered() == kNoNode);
  // a node removed through the tree directly is pruned on update
  NodeId b2 = c.button(0, "y");
  f.frame();
  c.focus(b2);
  c.tree.remove(b2);
  f.frame();
  CHECK(c.focused() == kNoNode && c.widget(b2) == nullptr);
  // labels and panels do not take the pointer; buttons do
  NodeId lab = c.label(0, "just text");
  f.frame();
  CHECK(!c.on_pointer_move(f.cx(lab), f.cy(lab)));
  CHECK(c.tree[lab].text_style.font != nullptr);
}

int main() {
  test_ease();
  test_button();
  test_toggle();
  test_slider();
  test_text_field();
  test_focus_nav();
  test_scroll();
  test_list();
  test_animation_and_theme();
  test_remove_and_state();
  std::puts("ui widgets: ok");
  return 0;
}
