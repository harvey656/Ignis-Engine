// SDL3 events -> the runtime UI (docs/UI.md): pointer, wheel, keys (+ modifiers), typed text and gamepad buttons go to a ui::UiSystem.
#pragma once
#include "ui/ui_scene.h"

namespace ignis {

class Window;

// Feeds one SDL_Event (passed as `const void*`, like Window::set_event_hook) to `ui`. `pixel_scale` converts window coordinates to the drawable's device
// pixels (SDL_GetWindowPixelDensity; 1 on non-HiDPI). Returns true when the UI consumed the event (the game should ignore it).
bool ui_handle_sdl_event(ui::UiSystem& ui, const void* sdl_event, float pixel_scale = 1.f);

// True for a key-down of Escape (what ends a program that has no UI to cancel).
bool ui_is_escape_press(const void* sdl_event);

// Starts / stops SDL text input (on-screen keyboards, IME) to match ui.wants_text_input(). Call once per frame.
void ui_sync_text_input(const ui::UiSystem& ui, Window& window);

// The pixel density of a window (drawable pixels per window coordinate).
float ui_pixel_scale(Window& window);

}  // namespace ignis
