// SDL3 events -> the runtime UI: pointer, wheel, keys with modifiers, typed text and gamepad buttons, using synthesised events (no window needed).
#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "check.h"
#include "platform/ui_input.h"
using namespace ignis;
using namespace ignis::ui;

static std::shared_ptr<Font> load(const char* file) {
  std::string err;
  auto f = Font::from_file(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts/" + file, &err);
  CHECK(f);
  return f;
}

int main() {
  World world;
  SceneSchema schema;
  register_core_components(world, schema);
  register_ui_components(world, schema);
  GlyphAtlas atlas;
  UiSystem sys(world);
  sys.theme = Theme::dark(load("DejaVuSans.ttf"), load("DejaVuSans-Bold.ttf"));
  sys.atlas = &atlas;
  UiCanvas c;
  std::snprintf(c.asset, sizeof c.asset, "%s/ui/menu.ui", IGNIS_SAMPLE_ASSETS);
  Entity e = world.create(c);
  sys.update(0.016f);
  sys.build(800, 600, nullptr, nullptr);
  Context& cx = *sys.context(e);
  const UiDocument& doc = *sys.document(e);
  std::vector<std::string> clicked;
  sys.on_event = [&](const UiSystemEvent& ev) { if (ev.event.type == UiEvent::Type::Click) clicked.push_back(ev.name); };

  auto motion = [&](float x, float y) { SDL_Event ev{}; ev.type = SDL_EVENT_MOUSE_MOTION; ev.motion.x = x; ev.motion.y = y; return ev; };
  auto button = [&](float x, float y, bool down, Uint8 b = SDL_BUTTON_LEFT) {
    SDL_Event ev{}; ev.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP; ev.button.x = x; ev.button.y = y; ev.button.down = down; ev.button.button = b; return ev;
  };
  auto key = [&](SDL_Keycode k, bool down, SDL_Keymod m = 0) { SDL_Event ev{}; ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP; ev.key.key = k; ev.key.down = down; ev.key.mod = m; return ev; };

  // a click at 2x pixel density: window coordinates are half the device pixels
  const Rect r = cx.tree[doc.find("quit")].rect;
  const float wx = (r.x + r.w * 0.5f) * 0.5f, wy = (r.y + r.h * 0.5f) * 0.5f;
  SDL_Event ev = motion(wx, wy);
  CHECK(ui_handle_sdl_event(sys, &ev, 2.f) && sys.pointer_over_ui());
  ev = button(wx, wy, true);
  CHECK(ui_handle_sdl_event(sys, &ev, 2.f));
  ev = button(wx, wy, false);
  CHECK(ui_handle_sdl_event(sys, &ev, 2.f));
  CHECK(clicked.size() == 1 && clicked[0] == "quit");
  ev = motion(790.f, 590.f);
  CHECK(!ui_handle_sdl_event(sys, &ev, 1.f) && !sys.pointer_over_ui());   // empty corner: not consumed
  ev = button(790.f, 590.f, true);
  CHECK(!ui_handle_sdl_event(sys, &ev, 1.f));

  // wheel over the list scrolls it (the list is 96 px tall with 3 items of ~30 px + padding: it overflows a little)
  {
    const Rect lr = cx.tree[doc.find("levels")].rect;
    SDL_Event w{};
    w.type = SDL_EVENT_MOUSE_WHEEL;
    w.wheel.mouse_x = lr.x + 10;
    w.wheel.mouse_y = lr.y + 10;
    w.wheel.y = -1.f;
    CHECK(ui_handle_sdl_event(sys, &w, 1.f));
    w.wheel.mouse_x = 790.f;
    w.wheel.mouse_y = 590.f;
    CHECK(!ui_handle_sdl_event(sys, &w, 1.f));
  }

  // keyboard: Tab moves focus, Space presses the focused button; typing goes to a focused text field with Ctrl+A / Backspace
  ev = key(SDLK_TAB, true);
  CHECK(ui_handle_sdl_event(sys, &ev, 1.f) && cx.focused() != kNoNode);
  const NodeId field = doc.find("player");
  cx.focus(field);
  CHECK(sys.wants_text_input());
  SDL_Event t{};
  t.type = SDL_EVENT_TEXT_INPUT;
  t.text.text = "Ada";
  CHECK(ui_handle_sdl_event(sys, &t, 1.f) && cx.widget(field)->text == "Ada");
  ev = key(SDLK_BACKSPACE, true);
  CHECK(ui_handle_sdl_event(sys, &ev, 1.f) && cx.widget(field)->text == "Ad");
  ev = key(SDLK_A, true, SDL_KMOD_LCTRL);
  CHECK(ui_handle_sdl_event(sys, &ev, 1.f));
  CHECK(cx.widget(field)->anchor == 0 && cx.widget(field)->caret == 2);   // everything selected
  t.text.text = "Bo";
  CHECK(ui_handle_sdl_event(sys, &t, 1.f) && cx.widget(field)->text == "Bo");
  ev = key(SDLK_F5, true);
  CHECK(!ui_handle_sdl_event(sys, &ev, 1.f));   // unmapped keys are not consumed
  CHECK(!ui_is_escape_press(&ev));
  ev = key(SDLK_ESCAPE, true);
  CHECK(ui_is_escape_press(&ev));

  // gamepad: A on a focused button clicks it
  clicked.clear();
  cx.focus(doc.find("play"));
  SDL_Event g{};
  g.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
  g.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
  g.gbutton.down = true;
  CHECK(ui_handle_sdl_event(sys, &g, 1.f));
  sys.update(0.016f);
  CHECK(clicked.size() == 1 && clicked[0] == "play");
  g.gbutton.button = SDL_GAMEPAD_BUTTON_DPAD_DOWN;
  CHECK(ui_handle_sdl_event(sys, &g, 1.f) && cx.focused() != doc.find("play"));
  g.gbutton.button = SDL_GAMEPAD_BUTTON_START;
  CHECK(!ui_handle_sdl_event(sys, &g, 1.f));
  std::printf("ui input ok\n");
  return 0;
}
