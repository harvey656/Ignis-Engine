#include "ui/theme.h"

#include <cmath>

namespace ignis::ui {

float ease(Ease e, float t) {
  t = std::min(std::max(t, 0.f), 1.f);
  switch (e) {
    case Ease::Linear: return t;
    case Ease::InQuad: return t * t;
    case Ease::OutQuad: return 1.f - (1.f - t) * (1.f - t);
    case Ease::InOutQuad: return t < 0.5f ? 2.f * t * t : 1.f - 2.f * (1.f - t) * (1.f - t);
    case Ease::OutCubic: return 1.f - std::pow(1.f - t, 3.f);
    case Ease::InOutCubic: return t < 0.5f ? 4.f * t * t * t : 1.f - std::pow(-2.f * t + 2.f, 3.f) * 0.5f;
    case Ease::OutBack: { const float c1 = 1.70158f, c3 = c1 + 1.f; return 1.f + c3 * std::pow(t - 1.f, 3.f) + c1 * std::pow(t - 1.f, 2.f); }
    case Ease::OutBounce: {
      const float n1 = 7.5625f, d1 = 2.75f;
      if (t < 1.f / d1) return n1 * t * t;
      if (t < 2.f / d1) { t -= 1.5f / d1; return n1 * t * t + 0.75f; }
      if (t < 2.5f / d1) { t -= 2.25f / d1; return n1 * t * t + 0.9375f; }
      t -= 2.625f / d1;
      return n1 * t * t + 0.984375f;
    }
  }
  return t;
}

static Color mixc(const Color& a, const Color& b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; }
Look mix(const Look& a, const Look& b, float t) {
  return {mixc(a.bg, b.bg, t), mixc(a.border, b.border, t), mixc(a.text, b.text, t), mixc(a.accent, b.accent, t), a.border_width + (b.border_width - a.border_width) * t};
}
static bool samec(const Color& a, const Color& b) { return std::fabs(a.r - b.r) + std::fabs(a.g - b.g) + std::fabs(a.b - b.b) + std::fabs(a.a - b.a) < 1e-4f; }
bool same(const Look& a, const Look& b) {
  return samec(a.bg, b.bg) && samec(a.border, b.border) && samec(a.text, b.text) && samec(a.accent, b.accent) && std::fabs(a.border_width - b.border_width) < 1e-4f;
}

Theme Theme::dark(std::shared_ptr<Font> f, std::shared_ptr<Font> b) {
  Theme t;
  t.font = f;
  t.bold = b ? b : f;
  t.rebuild();
  return t;
}

Theme Theme::light_theme(std::shared_ptr<Font> f, std::shared_ptr<Font> b) {
  Theme t;
  t.font = f;
  t.bold = b ? b : f;
  t.light = true;
  t.window = {0.93f, 0.94f, 0.96f, 1.f};
  t.panel = {1.f, 1.f, 1.f, 1.f};
  t.control = {0.9f, 0.92f, 0.96f, 1.f};
  t.border = {0.72f, 0.76f, 0.84f, 1.f};
  t.accent = {0.2f, 0.45f, 0.92f, 1.f};
  t.text = {0.1f, 0.12f, 0.18f, 1.f};
  t.text_dim = {0.45f, 0.5f, 0.6f, 1.f};
  t.focus = {0.1f, 0.35f, 0.85f, 1.f};
  t.rebuild();
  return t;
}

void Theme::rebuild() {
  const Color clear{0, 0, 0, 0};
  auto shade = [&](Color c, float k) {   // toward white (dark theme) or black (light theme)
    const float target = light ? 0.f : 1.f;
    return Color{c.r + (target - c.r) * k, c.g + (target - c.g) * k, c.b + (target - c.b) * k, c.a};
  };
  auto dim = [&](Color c) { return Color{c.r, c.g, c.b, c.a * 0.4f}; };
  auto finish = [&](WidgetStyle& s) {
    s.focus = focus;
    s.radius = radius;
    s.disabled = s.normal;
    s.disabled.bg = dim(s.normal.bg);
    s.disabled.text = dim(s.normal.text);
    s.disabled.border = dim(s.normal.border);
    s.disabled.accent = dim(s.normal.accent);
  };
  {  // button: bg, border, text
    WidgetStyle& s = button;
    s = WidgetStyle{};
    s.normal = {control, border, text, clear, 1.f};
    s.hover = s.normal;  s.hover.bg = shade(control, 0.08f);  s.hover.border = shade(border, 0.25f);
    s.pressed = s.normal; s.pressed.bg = shade(control, light ? 0.12f : -0.35f); s.pressed.border = accent;
    s.checked = s.normal;
    finish(s);
  }
  {  // toggle: bg / border = the box, accent = the check mark, text = the label
    WidgetStyle& s = toggle;
    s = WidgetStyle{};
    s.normal = {control, border, text, Color{accent.r, accent.g, accent.b, 0.f}, 2.f};
    s.hover = s.normal;  s.hover.border = shade(border, 0.3f);
    s.pressed = s.hover; s.pressed.bg = shade(control, light ? 0.12f : -0.3f);
    s.checked = s.normal; s.checked.bg = accent; s.checked.border = accent; s.checked.accent = accent_text;
    s.hover = s.normal; s.hover.border = shade(border, 0.3f);
    finish(s);
    s.radius = 5.f;
  }
  {  // slider: bg = track, accent = fill, text = thumb, border = thumb outline
    WidgetStyle& s = slider;
    s = WidgetStyle{};
    s.normal = {control, shade(border, 0.2f), shade(text, 0.f), accent, 2.f};
    s.hover = s.normal; s.hover.text = shade(text, light ? 0.15f : -0.1f); s.hover.border = shade(border, 0.5f);
    s.pressed = s.hover; s.pressed.border = accent;
    s.checked = s.normal;
    finish(s);
    s.radius = 3.f;
  }
  {  // text field: bg, border, text; accent = caret and selection
    WidgetStyle& s = text_field;
    s = WidgetStyle{};
    s.normal = {light ? Color{1.f, 1.f, 1.f, 1.f} : Color{0.09f, 0.1f, 0.15f, 1.f}, border, text, accent, 1.f};
    s.hover = s.normal; s.hover.border = shade(border, 0.3f);
    s.pressed = s.hover;
    s.checked = s.normal;
    finish(s);
  }
  {  // list and scroll view: bg, border; accent = scrollbar thumb
    for (WidgetStyle* sp : {&list, &scroll}) {
      WidgetStyle& s = *sp;
      s = WidgetStyle{};
      s.normal = {sp == &list ? panel : clear, sp == &list ? border : clear, text, Color{border.r, border.g, border.b, 0.9f}, sp == &list ? 1.f : 0.f};
      s.hover = s.normal; s.hover.accent = shade(border, 0.3f);
      s.pressed = s.hover; s.pressed.accent = accent;
      s.checked = s.normal;
      finish(s);
    }
  }
  {  // list item: bg (transparent until hovered / selected), text
    WidgetStyle& s = list_item;
    s = WidgetStyle{};
    s.normal = {clear, clear, text, clear, 0.f};
    s.hover = s.normal; s.hover.bg = Color{control.r, control.g, control.b, 1.f};
    s.pressed = s.hover; s.pressed.bg = shade(control, light ? 0.12f : -0.3f);
    s.checked = s.normal; s.checked.bg = accent; s.checked.text = accent_text;
    finish(s);
    s.radius = 4.f;
    s.duration = 0.08f;
  }
}

}  // namespace ignis::ui
