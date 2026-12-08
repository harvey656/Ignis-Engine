// A small menu screen built from the runtime UI tree: header, sidebar buttons, card grid, progress bar and a wrapped paragraph. Used by the hardware check's
// golden image and as a smoke test of the layout kinds. Logical size 640 x 360.
#pragma once
#include <memory>
#include <string>

#include "ui/ui.h"

namespace ignis {

inline void build_ui_demo(ui::Tree& t, std::shared_ptr<ui::Font> regular, std::shared_ptr<ui::Font> bold) {
  using namespace ui;
  auto label = [&](NodeId parent, const std::string& text, float size, Color c, std::shared_ptr<ui::Font> f, Align h = Align::Start, Align v = Align::Center) {
    NodeId n = t.add(parent, "label");
    t[n].text = text;
    t[n].text_style.font = std::move(f);
    t[n].text_style.size = size;
    t[n].text_style.h_align = h;
    t[n].text_style.v_align = v;
    t[n].text_color = c;
    return n;
  };
  t[0].color = {0.07f, 0.08f, 0.11f, 1.f};
  t[0].layout = LayoutKind::Column;

  NodeId header = t.add(0, "header");
  t[header].height = Size::px(44);
  t[header].color = {0.12f, 0.14f, 0.21f, 1.f};
  t[header].layout = LayoutKind::Row;
  t[header].padding[0] = t[header].padding[2] = 14.f;
  t[header].align = CrossAlign::Center;
  NodeId title = label(header, "Ignis UI", 20.f, {1.f, 1.f, 1.f, 1.f}, bold);
  t[title].width = Size::fit();
  t[title].height = Size::fill();
  NodeId version = label(header, "layout + text + SDF boxes", 13.f, {0.6f, 0.68f, 0.85f, 1.f}, regular, Align::End);
  t[version].height = Size::fill();

  NodeId body = t.add(0, "body");
  t[body].layout = LayoutKind::Row;
  t[body].spacing = 0.f;

  NodeId side = t.add(body, "sidebar");
  t[side].width = Size::px(170);
  t[side].layout = LayoutKind::Column;
  t[side].padding[0] = t[side].padding[1] = t[side].padding[2] = t[side].padding[3] = 12.f;
  t[side].spacing = 8.f;
  t[side].color = {0.09f, 0.1f, 0.15f, 1.f};
  const char* items[] = {"Play", "Options", "Profiles", "Quit"};
  for (int i = 0; i < 4; ++i) {
    NodeId b = t.add(side, "button");
    t[b].height = Size::px(36);
    t[b].radius = 8.f;
    t[b].border = 1.f;
    t[b].color = i == 0 ? Color{0.2f, 0.45f, 0.95f, 1.f} : Color{0.14f, 0.16f, 0.24f, 1.f};
    t[b].border_color = i == 0 ? Color{0.55f, 0.75f, 1.f, 1.f} : Color{0.28f, 0.32f, 0.45f, 1.f};
    NodeId l = label(b, items[i], 16.f, {1.f, 1.f, 1.f, 1.f}, i == 0 ? bold : regular, Align::Center);
    t[l].pointer = Pointer::Pass;
  }

  NodeId main = t.add(body, "main");
  t[main].layout = LayoutKind::Column;
  t[main].padding[0] = t[main].padding[1] = t[main].padding[2] = t[main].padding[3] = 16.f;
  t[main].spacing = 12.f;

  NodeId cards = t.add(main, "cards");
  t[cards].height = Size::px(120);
  t[cards].layout = LayoutKind::Grid;
  t[cards].columns = 3;
  t[cards].spacing = 10.f;
  t[cards].cell_height = 55.f;
  const Color tints[6] = {{0.85f, 0.35f, 0.3f, 1.f}, {0.9f, 0.65f, 0.2f, 1.f}, {0.35f, 0.75f, 0.45f, 1.f},
                          {0.3f, 0.6f, 0.9f, 1.f},   {0.6f, 0.4f, 0.85f, 1.f}, {0.85f, 0.45f, 0.7f, 1.f}};
  for (int i = 0; i < 6; ++i) {
    NodeId c = t.add(cards, "card");
    t[c].color = tints[i];
    t[c].radius = 10.f;
    label(c, std::string("Card ") + char('A' + i), 15.f, {0.08f, 0.08f, 0.1f, 1.f}, bold, Align::Center);
  }

  NodeId bar = t.add(main, "progress");
  t[bar].height = Size::px(14);
  t[bar].radius = 7.f;
  t[bar].color = {0.14f, 0.16f, 0.24f, 1.f};
  NodeId fill = t.add(bar, "fill");
  t[fill].width = Size::percent(0.65f);
  t[fill].radius = 7.f;
  t[fill].color = {0.3f, 0.8f, 0.55f, 1.f};

  NodeId para = label(main, "Rows, columns and grids share the leftover space by grow factors; text wraps at spaces to whatever width its box ends up with, "
                            "and rounded boxes, borders and glyphs are drawn at the device resolution.",
                      14.f, {0.82f, 0.86f, 0.95f, 1.f}, regular, Align::Start, Align::Start);
  t[para].height = Size::fit();
}

}  // namespace ignis
