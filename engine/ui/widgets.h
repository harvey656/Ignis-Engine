// Interactive widgets for the runtime UI (docs/UI.md): a Context owns a Tree and a Theme and turns input into widget state, focus movement, events and
// animation. Widgets are ordinary tree nodes with a few child nodes (parts) that the context keeps in sync, so a game can still restyle or reposition
// them through ctx.tree. Per frame: input calls -> update(dt) -> tree.layout(w, h) -> build_draw (input uses the rectangles of the previous layout).
//
//   button      click on release over it, Enter / Space / gamepad A when focused
//   toggle      a box + label, click flips `checked`
//   slider      horizontal value in [min, max] with optional step; drag, click on the track, Left / Right when focused
//   text_field  single-line editing: caret, selection (mouse drag, Shift + arrows, Ctrl+A), clipboard, max length, horizontal scrolling
//   scroll_view clipping view over a Column content node, wheel + thumb drag + smooth scrolling, scroll_to
//   list        scroll view of selectable items: click, Up / Down when focused, Accept activates
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ui/theme.h"

namespace ignis::ui {

enum class Key : uint8_t { None, Left, Right, Up, Down, Home, End, Backspace, Delete, Enter, Escape, Tab, Space, A, C, V, X };
enum Mod : uint8_t { kShift = 1, kCtrl = 2, kAlt = 4 };
// Navigation actions (what a gamepad's d-pad / stick / A / B produce; keys map to them too).
enum class Nav : uint8_t { Left, Right, Up, Down, Next, Prev, Accept, Cancel };

struct UiEvent {
  enum class Type : uint8_t { Click, Toggled, SliderChanged, TextChanged, TextSubmitted, ListSelected, ListActivated, FocusGained, FocusLost, Cancel, Hover, Unhover,
                              AnimationDone };
  Type type = Type::Click;
  NodeId node = kNoNode;
  float value = 0.f;     // Toggled: 0 / 1; SliderChanged: the value
  int index = -1;        // ListSelected / ListActivated: item index
  std::string text;      // TextChanged / TextSubmitted: the text
};

enum class WidgetKind : uint8_t { Button, Toggle, Slider, TextField, Scroll, List, ListItem };

struct Widget {
  WidgetKind kind = WidgetKind::Button;
  bool enabled = true, focusable = true;
  bool hovered = false, pressed = false, focused = false;
  bool checked = false;                                   // toggle
  float value = 0.f, min = 0.f, max = 1.f, step = 0.f;    // slider
  std::string text, placeholder;                          // text field
  uint32_t caret = 0, anchor = 0, max_chars = 0;          // byte offsets; selection = [anchor, caret]; 0 = unlimited
  float text_scroll = 0.f;
  float scroll = 0.f, scroll_target = 0.f;                // scroll view / list
  int selected = -1;                                      // list
  NodeId list = kNoNode;                                  // list item: its list
  NodeId part[3] = {kNoNode, kNoNode, kNoNode};           // child nodes, see widgets.cpp for what each kind puts where
  WidgetStyle style;
  Look cur, from, to;                                     // blended look
  float tween = 1.f;
  float flash = 0.f;                                      // pressed look held for a moment (keyboard / gamepad activation)
  bool dragging_thumb = false;
  float thumb_grab = 0.f;
};

enum class Prop : uint8_t { Opacity, OffsetX, OffsetY, Width, Height };

class Context {
public:
  Context();
  explicit Context(Theme theme);
  Tree tree;
  Theme theme;
  void set_theme(const Theme& t);   // restyles every widget (and the text of their labels)

  // ---- building (all return the new node; adjust it through tree[id]) ----
  NodeId panel(NodeId parent, LayoutKind layout = LayoutKind::Column);
  NodeId label(NodeId parent, const std::string& text, bool bold = false);
  NodeId button(NodeId parent, const std::string& text);
  NodeId toggle(NodeId parent, const std::string& text, bool checked = false);
  NodeId slider(NodeId parent, float value = 0.f, float min = 0.f, float max = 1.f, float step = 0.f);
  NodeId text_field(NodeId parent, const std::string& text = {}, const std::string& placeholder = {});
  NodeId scroll_view(NodeId parent);
  NodeId content_of(NodeId scroll_or_list) const;   // the Column inside a scroll view / list that holds the children
  NodeId list(NodeId parent);
  NodeId list_add(NodeId list, const std::string& text);
  void list_clear(NodeId list);
  void remove(NodeId id);           // the node, its subtree and their widget state (use this instead of tree.remove)

  // ---- state ----
  Widget* widget(NodeId id);
  const Widget* widget(NodeId id) const;
  void set_enabled(NodeId id, bool on);
  void set_label(NodeId id, const std::string& text);   // button / toggle / list item text
  void set_checked(NodeId id, bool on, bool emit = false);
  void set_value(NodeId id, float v, bool emit = false);
  void set_range(NodeId id, float min, float max, float step = 0.f);
  void set_text(NodeId id, const std::string& text, bool emit = false);
  void set_placeholder(NodeId id, const std::string& text);
  void select(NodeId list, int index, bool emit = false);
  int list_size(NodeId list) const;
  void scroll_to(NodeId scroll_or_list, float offset, bool smooth = true);
  void scroll_into_view(NodeId scroll_or_list, NodeId child);
  void focus(NodeId id);            // kNoNode clears
  NodeId focused() const { return focus_; }
  NodeId hovered() const { return hover_; }
  bool wants_text_input() const;    // a text field has focus: the host should route typed characters here (and open an on-screen keyboard)
  bool pointer_over_ui() const { return over_ui_; }   // the last pointer position is over something that blocks the pointer: the game should ignore the click
  std::function<std::string()> clipboard_get;          // optional: system clipboard (an internal one is used otherwise)
  std::function<void(const std::string&)> clipboard_set;

  // ---- input (each returns true when the UI consumed it) ----
  bool on_pointer_move(float x, float y);
  bool on_pointer_button(float x, float y, int button, bool down);   // button 0 = primary
  bool on_scroll(float x, float y, float dx, float dy);              // dy > 0: wheel up (content moves down)
  bool on_key(Key key, bool down, uint8_t mods = 0);
  bool on_text(std::string_view utf8);
  bool on_nav(Nav n);

  // ---- time ----
  void update(float dt);
  // Property tweens: animate(node, Prop, target, seconds). Width / Height switch the node to a fixed size. Starting one on the same node and property
  // replaces the running one; an AnimationDone event follows the last frame.
  void animate(NodeId node, Prop p, float to, float seconds, Ease e = Ease::OutQuad);
  bool animating(NodeId node) const;

  // ---- events ----
  std::vector<UiEvent> take_events();                       // everything since the last call
  void set_callback(NodeId id, std::function<void(const UiEvent&)> fn);   // called synchronously for events of this node
  std::function<void(const UiEvent&)> on_event;             // ... and for every event

private:
  struct Anim { NodeId node; Prop prop; float from, to, t, dur; Ease ease; };
  NodeId widget_of(NodeId node) const;         // nearest ancestor-or-self with a widget
  NodeId scroller_of(NodeId node) const;       // nearest ancestor-or-self that scrolls
  bool shown(NodeId id) const;
  std::vector<NodeId> focusables() const;
  void move_focus(Nav n);
  void emit(UiEvent e);
  void dispatch();
  void restyle(NodeId id);
  Look target_look(const Widget& w) const;
  void apply_look(NodeId id, Widget& w);
  void sync(NodeId id, Widget& w, float dt);
  void click(NodeId id);
  void set_value_from_x(NodeId id, float x);
  void scroll_metrics(NodeId id, const Widget& w, float* view, float* content) const;
  void set_selected(NodeId list, int index, bool emit);
  // text field editing
  void insert_text(NodeId id, std::string_view s);
  void erase_range(Widget& w, uint32_t a, uint32_t b);
  bool edit_key(NodeId id, Key key, uint8_t mods);
  void text_changed(NodeId id);
  uint32_t caret_from_x(NodeId id, float x) const;
  std::string clip_get() const { return clipboard_get ? clipboard_get() : clip_; }
  void clip_set(const std::string& s) { if (clipboard_set) clipboard_set(s); else clip_ = s; }
  void begin_edit_blink() { blink_ = 0.f; }

  std::unordered_map<NodeId, Widget> widgets_;
  std::unordered_map<NodeId, std::function<void(const UiEvent&)>> callbacks_;
  std::vector<UiEvent> pending_, events_;
  std::vector<Anim> anims_;
  NodeId focus_ = kNoNode, hover_ = kNoNode, captured_ = kNoNode;
  bool over_ui_ = false, dispatching_ = false;
  float time_ = 0.f, blink_ = 0.f;
  std::string clip_;
};

}  // namespace ignis::ui
