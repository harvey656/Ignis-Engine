// Named keys and input actions (docs/PROJECTS.md, "Input actions").
//
// Key names are the ones a project's config/settings.json uses ("Space", "W", "F5", "MouseLeft", ...): case does not matter on reading and a few
// aliases are accepted ("Control", "Esc", "Return", "LMB", ...); input_key_name() gives the canonical spelling. Modifiers mean either side
// (Shift is left or right Shift).
//
// InputActionMap turns key states into action states once per frame: an action is held while any of its keys is held, pressed on the frame it
// became held and released on the frame it stopped. The platform layer (Window::input_down, the editor's ImGui keys) supplies the key states.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "scene/project_settings.h"

namespace ignis {

enum class InputKey : uint16_t {
  None = 0,
  A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
  Num0, Num1, Num2, Num3, Num4, Num5, Num6, Num7, Num8, Num9,
  F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
  Space, Enter, Escape, Tab, Backspace, Insert, Delete, Home, End, PageUp, PageDown,
  Up, Down, Left, Right,
  Shift, Ctrl, Alt,
  Minus, Equals, LeftBracket, RightBracket, Semicolon, Apostrophe, Comma, Period, Slash, Backslash, Grave,
  Keypad0, Keypad1, Keypad2, Keypad3, Keypad4, Keypad5, Keypad6, Keypad7, Keypad8, Keypad9, KeypadPlus, KeypadMinus, KeypadEnter,
  MouseLeft, MouseRight, MouseMiddle, MouseX1, MouseX2,
  Count
};

const char* input_key_name(InputKey k);              // "Space"; "" for None / out of range
InputKey parse_input_key(const std::string& name);   // None when unknown

// Action flags (also the script ABI's IGNIS_INPUT_*): held now, went down this frame, went up this frame.
enum : uint32_t { kInputHeld = 1, kInputPressed = 2, kInputReleased = 4 };

class InputActionMap {
public:
  // The actions to track (keys with unknown names are skipped). Keeps the key states, so it can be called while running.
  void set_actions(const std::vector<InputAction>& actions);
  const std::vector<InputAction>& actions() const { return source_; }
  // Once per frame: reads every key through `down` and works out the edges. A null function releases everything (focus lost, typing).
  void update(const std::function<bool(InputKey)>& down);
  // Flags of an action by name; false (and 0) when there is no such action.
  bool action(const std::string& name, uint32_t* flags) const;
  uint32_t key(InputKey k) const;   // flags of one key
  uint64_t frames() const { return frames_; }

private:
  struct Bound { std::string name; std::vector<InputKey> keys; uint32_t flags = 0; };
  std::vector<InputAction> source_;
  std::vector<Bound> bound_;
  bool now_[size_t(InputKey::Count)] = {}, before_[size_t(InputKey::Count)] = {};
  uint64_t frames_ = 0;
};

}  // namespace ignis
