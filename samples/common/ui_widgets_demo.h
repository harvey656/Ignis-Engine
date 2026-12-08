// A widget showcase for the hardware check's golden image: buttons (hovered, disabled), toggles, a slider, a focused text field with a caret and a
// selection, and a scrolling list with a selected item, all in scripted states driven through the Context's input functions. Logical size 640 x 360.
#pragma once
#include <string>

#include "ui/widgets.h"

namespace ignis {

inline void build_widget_demo(ui::Context& c, float W, float H) {
  using namespace ui;
  Tree& t = c.tree;
  t[0].color = c.theme.window;
  t[0].layout = LayoutKind::Row;
  t[0].padding[0] = t[0].padding[1] = t[0].padding[2] = t[0].padding[3] = 14.f;
  t[0].spacing = 14.f;

  NodeId left = c.panel(0, LayoutKind::Column);
  t[left].width = Size::px(290);
  t[left].height = Size::fill();
  NodeId title = c.label(left, "Widgets", true);
  t[title].text_style.size = 22.f;
  NodeId play = c.button(left, "Play");
  NodeId locked = c.button(left, "Locked");
  c.set_enabled(locked, false);
  c.toggle(left, "Music", true);
  c.toggle(left, "Subtitles", false);
  NodeId volume = c.slider(left, 0.6f);
  (void)volume;
  NodeId name = c.text_field(left, "Ignis Engine", "player name");

  NodeId right = c.panel(0, LayoutKind::Column);
  t[right].height = Size::fill();
  c.label(right, "Levels", true);
  NodeId lst = c.list(right);
  t[lst].height = Size::fill();
  for (int i = 0; i < 14; ++i) c.list_add(lst, "Level " + std::to_string(i + 1));

  c.update(0.f);
  t.layout(W, H);
  c.select(lst, 2);
  // hover the Play button, click into the text field and select "Engine"
  const Rect p = t[play].rect;
  c.on_pointer_move(p.x + p.w * 0.5f, p.y + p.h * 0.5f);
  const Rect nf = t[name].rect;
  c.on_pointer_move(nf.x + 20.f, nf.y + nf.h * 0.5f);
  c.on_pointer_move(p.x + p.w * 0.5f, p.y + p.h * 0.5f);
  c.focus(name);
  c.widget(name)->anchor = 6;
  c.widget(name)->caret = 12;
  c.update(0.5f);   // blends finish; the caret blink restarted at the focus, so it is visible
  t.layout(W, H);
  c.update(0.f);
  t.layout(W, H);
}

}  // namespace ignis
