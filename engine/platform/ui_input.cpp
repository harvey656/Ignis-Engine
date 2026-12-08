#include "platform/ui_input.h"

#include <SDL3/SDL.h>

#include "platform/window.h"

namespace ignis {
namespace {

ui::Key map_key(SDL_Keycode k) {
  switch (k) {
    case SDLK_LEFT: return ui::Key::Left;
    case SDLK_RIGHT: return ui::Key::Right;
    case SDLK_UP: return ui::Key::Up;
    case SDLK_DOWN: return ui::Key::Down;
    case SDLK_HOME: return ui::Key::Home;
    case SDLK_END: return ui::Key::End;
    case SDLK_BACKSPACE: return ui::Key::Backspace;
    case SDLK_DELETE: return ui::Key::Delete;
    case SDLK_RETURN: case SDLK_KP_ENTER: return ui::Key::Enter;
    case SDLK_ESCAPE: return ui::Key::Escape;
    case SDLK_TAB: return ui::Key::Tab;
    case SDLK_SPACE: return ui::Key::Space;
    case SDLK_A: return ui::Key::A;
    case SDLK_C: return ui::Key::C;
    case SDLK_V: return ui::Key::V;
    case SDLK_X: return ui::Key::X;
    default: return ui::Key::None;
  }
}

uint8_t map_mods(SDL_Keymod m) {
  uint8_t r = 0;
  if (m & SDL_KMOD_SHIFT) r |= ui::kShift;
  if (m & SDL_KMOD_CTRL) r |= ui::kCtrl;
  if (m & SDL_KMOD_ALT) r |= ui::kAlt;
  return r;
}

}  // namespace

bool ui_handle_sdl_event(ui::UiSystem& ui, const void* ev, float s) {
  const SDL_Event& e = *static_cast<const SDL_Event*>(ev);
  switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION: return ui.pointer_move(e.motion.x * s, e.motion.y * s);
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
      const int b = e.button.button == SDL_BUTTON_LEFT ? 0 : e.button.button == SDL_BUTTON_RIGHT ? 1 : e.button.button == SDL_BUTTON_MIDDLE ? 2 : 3;
      return ui.pointer_button(e.button.x * s, e.button.y * s, b, e.button.down);
    }
    case SDL_EVENT_MOUSE_WHEEL: return ui.scroll(e.wheel.mouse_x * s, e.wheel.mouse_y * s, e.wheel.x, e.wheel.y);
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
      const ui::Key k = map_key(e.key.key);
      if (k == ui::Key::None) return false;
      return ui.key(k, e.key.down, map_mods(e.key.mod));
    }
    case SDL_EVENT_TEXT_INPUT: return e.text.text ? ui.text(e.text.text) : false;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
      switch (e.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ui.nav(ui::Nav::Left);
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ui.nav(ui::Nav::Right);
        case SDL_GAMEPAD_BUTTON_DPAD_UP: return ui.nav(ui::Nav::Up);
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ui.nav(ui::Nav::Down);
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ui.nav(ui::Nav::Prev);
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ui.nav(ui::Nav::Next);
        case SDL_GAMEPAD_BUTTON_SOUTH: return ui.nav(ui::Nav::Accept);
        case SDL_GAMEPAD_BUTTON_EAST: return ui.nav(ui::Nav::Cancel);
        default: return false;
      }
    }
    default: return false;
  }
}

bool ui_is_escape_press(const void* ev) {
  const SDL_Event& e = *static_cast<const SDL_Event*>(ev);
  return e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE;
}

float ui_pixel_scale(Window& window) {
  const float d = SDL_GetWindowPixelDensity(static_cast<SDL_Window*>(window.sdl_window()));
  return d > 0.f ? d : 1.f;
}

void ui_sync_text_input(const ui::UiSystem& ui, Window& window) {
  SDL_Window* w = static_cast<SDL_Window*>(window.sdl_window());
  const bool want = ui.wants_text_input(), on = SDL_TextInputActive(w);
  if (want && !on) SDL_StartTextInput(w);
  else if (!want && on) SDL_StopTextInput(w);
}

}  // namespace ignis
