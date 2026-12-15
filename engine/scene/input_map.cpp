#include "scene/input_map.h"

#include <cctype>
#include <cstring>

namespace ignis {

namespace {
const char* const kNames[size_t(InputKey::Count)] = {
    "",
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "Space", "Enter", "Escape", "Tab", "Backspace", "Insert", "Delete", "Home", "End", "PageUp", "PageDown",
    "Up", "Down", "Left", "Right",
    "Shift", "Ctrl", "Alt",
    "Minus", "Equals", "LeftBracket", "RightBracket", "Semicolon", "Apostrophe", "Comma", "Period", "Slash", "Backslash", "Grave",
    "Keypad0", "Keypad1", "Keypad2", "Keypad3", "Keypad4", "Keypad5", "Keypad6", "Keypad7", "Keypad8", "Keypad9", "KeypadPlus", "KeypadMinus", "KeypadEnter",
    "MouseLeft", "MouseRight", "MouseMiddle", "MouseX1", "MouseX2",
};

struct Alias { const char* name; InputKey key; };
const Alias kAliases[] = {
    {"control", InputKey::Ctrl}, {"esc", InputKey::Escape}, {"return", InputKey::Enter}, {"spacebar", InputKey::Space}, {"del", InputKey::Delete},
    {"ins", InputKey::Insert}, {"pgup", InputKey::PageUp}, {"pgdn", InputKey::PageDown}, {"pagedn", InputKey::PageDown}, {"option", InputKey::Alt},
    {"uparrow", InputKey::Up}, {"downarrow", InputKey::Down}, {"leftarrow", InputKey::Left}, {"rightarrow", InputKey::Right},
    {"num0", InputKey::Num0}, {"num1", InputKey::Num1}, {"num2", InputKey::Num2}, {"num3", InputKey::Num3}, {"num4", InputKey::Num4},
    {"num5", InputKey::Num5}, {"num6", InputKey::Num6}, {"num7", InputKey::Num7}, {"num8", InputKey::Num8}, {"num9", InputKey::Num9},
    {"lmb", InputKey::MouseLeft}, {"rmb", InputKey::MouseRight}, {"mmb", InputKey::MouseMiddle}, {"mouse1", InputKey::MouseLeft},
    {"mouse2", InputKey::MouseRight}, {"mouse3", InputKey::MouseMiddle}, {"mouse4", InputKey::MouseX1}, {"mouse5", InputKey::MouseX2},
    {"-", InputKey::Minus}, {"=", InputKey::Equals}, {"[", InputKey::LeftBracket}, {"]", InputKey::RightBracket}, {";", InputKey::Semicolon},
    {"'", InputKey::Apostrophe}, {",", InputKey::Comma}, {".", InputKey::Period}, {"/", InputKey::Slash}, {"\\", InputKey::Backslash}, {"`", InputKey::Grave},
};

std::string lower(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
  return o;
}
}  // namespace

const char* input_key_name(InputKey k) { return size_t(k) < size_t(InputKey::Count) ? kNames[size_t(k)] : ""; }

InputKey parse_input_key(const std::string& name) {
  if (name.empty()) return InputKey::None;
  const std::string l = lower(name);
  for (size_t i = 1; i < size_t(InputKey::Count); ++i)
    if (l == lower(kNames[i])) return InputKey(i);
  for (const Alias& a : kAliases)
    if (l == a.name) return a.key;
  return InputKey::None;
}

void InputActionMap::set_actions(const std::vector<InputAction>& actions) {
  if (actions.size() == source_.size()) {   // the same list: keep the states (the editor calls this every frame)
    bool same = true;
    for (size_t i = 0; i < actions.size() && same; ++i) same = actions[i].name == source_[i].name && actions[i].keys == source_[i].keys;
    if (same) return;
  }
  source_ = actions;
  bound_.clear();
  for (const InputAction& a : actions) {
    Bound b;
    b.name = a.name;
    for (const std::string& k : a.keys)
      if (const InputKey key = parse_input_key(k); key != InputKey::None) b.keys.push_back(key);
    for (const InputKey k : b.keys) b.flags |= now_[size_t(k)] ? kInputHeld : 0u;   // no edge for keys already held
    bound_.push_back(std::move(b));
  }
}

void InputActionMap::update(const std::function<bool(InputKey)>& down) {
  std::memcpy(before_, now_, sizeof now_);
  for (size_t i = 1; i < size_t(InputKey::Count); ++i) now_[i] = down && down(InputKey(i));
  for (Bound& b : bound_) {
    const bool was = (b.flags & kInputHeld) != 0;
    bool is = false;
    for (const InputKey k : b.keys) is = is || now_[size_t(k)];
    b.flags = (is ? kInputHeld : 0u) | (is && !was ? kInputPressed : 0u) | (!is && was ? kInputReleased : 0u);
  }
  ++frames_;
}

bool InputActionMap::action(const std::string& name, uint32_t* flags) const {
  for (const Bound& b : bound_)
    if (b.name == name) { if (flags) *flags = b.flags; return true; }
  if (flags) *flags = 0;
  return false;
}

uint32_t InputActionMap::key(InputKey k) const {
  const size_t i = size_t(k);
  if (i == 0 || i >= size_t(InputKey::Count)) return 0;
  return (now_[i] ? kInputHeld : 0u) | (now_[i] && !before_[i] ? kInputPressed : 0u) | (!now_[i] && before_[i] ? kInputReleased : 0u);
}

}  // namespace ignis
