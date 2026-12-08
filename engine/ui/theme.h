// Styling for the runtime UI widgets (docs/UI.md): per-state looks, easing curves and a palette-driven Theme that builds the looks.
#pragma once
#include <cstdint>
#include <memory>

#include "ui/ui.h"

namespace ignis::ui {

enum class Ease : uint8_t { Linear, InQuad, OutQuad, InOutQuad, OutCubic, InOutCubic, OutBack, OutBounce };
float ease(Ease e, float t);   // t in 0..1 -> 0..1 (OutBack overshoots)

// What a widget's parts look like in one state. Which part uses which field is per widget kind (see widgets.h): bg = body / track, border = outline,
// text = label text / thumb, accent = check mark / slider fill / caret + selection.
struct Look {
  Color bg{0, 0, 0, 0}, border{0, 0, 0, 0}, text{1, 1, 1, 1}, accent{0, 0, 0, 0};
  float border_width = 0.f;
};
Look mix(const Look& a, const Look& b, float t);
bool same(const Look& a, const Look& b);

struct WidgetStyle {
  Look normal, hover, pressed, checked, disabled;   // checked: toggle on / selected list item
  Color focus{0.55f, 0.75f, 1.f, 1.f};              // keyboard / gamepad focus outline
  float focus_width = 2.f;
  float radius = 6.f;
  float duration = 0.12f;                           // seconds a state change takes to blend
  Ease easing = Ease::OutQuad;
};

struct Theme {
  std::shared_ptr<Font> font, bold;
  float font_size = 16.f, control_height = 36.f, spacing = 8.f, radius = 6.f;
  // palette: change these and call rebuild()
  Color window{0.07f, 0.08f, 0.11f, 1.f}, panel{0.11f, 0.13f, 0.19f, 1.f}, control{0.15f, 0.17f, 0.25f, 1.f}, border{0.28f, 0.32f, 0.45f, 1.f},
      accent{0.22f, 0.48f, 0.96f, 1.f}, accent_text{1.f, 1.f, 1.f, 1.f}, text{0.93f, 0.95f, 1.f, 1.f}, text_dim{0.55f, 0.6f, 0.72f, 1.f},
      focus{0.6f, 0.8f, 1.f, 1.f};
  bool light = false;   // hover / press blend toward black instead of white
  WidgetStyle button, toggle, slider, text_field, list, list_item, scroll;

  static Theme dark(std::shared_ptr<Font> font, std::shared_ptr<Font> bold = nullptr);
  static Theme light_theme(std::shared_ptr<Font> font, std::shared_ptr<Font> bold = nullptr);
  void rebuild();   // derives the widget styles from the palette
};

}  // namespace ignis::ui
