#include "ui/widgets.h"

#include <algorithm>
#include <cmath>

namespace ignis::ui {
namespace {

float clampf(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }

uint32_t prev_boundary(const std::string& s, uint32_t i) {
  if (i == 0) return 0;
  --i;
  while (i > 0 && (uint8_t(s[i]) & 0xC0) == 0x80) --i;
  return i;
}
uint32_t next_boundary(const std::string& s, uint32_t i) {
  if (i >= s.size()) return uint32_t(s.size());
  ++i;
  while (i < s.size() && (uint8_t(s[i]) & 0xC0) == 0x80) ++i;
  return i;
}
size_t count_chars(std::string_view s) {
  size_t n = 0;
  for (char c : s) n += (uint8_t(c) & 0xC0) != 0x80;
  return n;
}

}  // namespace

Context::Context() = default;
Context::Context(Theme t) : theme(std::move(t)) {}

// ---- helpers ----------------------------------------------------------------------------------------------------------------------------
Widget* Context::widget(NodeId id) {
  auto it = widgets_.find(id);
  return it == widgets_.end() ? nullptr : &it->second;
}
const Widget* Context::widget(NodeId id) const {
  auto it = widgets_.find(id);
  return it == widgets_.end() ? nullptr : &it->second;
}

NodeId Context::widget_of(NodeId node) const {
  for (NodeId n = node; n != kNoNode && tree.valid(n); n = tree[n].parent)
    if (widgets_.count(n)) return n;
  return kNoNode;
}
NodeId Context::scroller_of(NodeId node) const {
  for (NodeId n = node; n != kNoNode && tree.valid(n); n = tree[n].parent) {
    auto it = widgets_.find(n);
    if (it != widgets_.end() && (it->second.kind == WidgetKind::Scroll || it->second.kind == WidgetKind::List)) return n;
  }
  return kNoNode;
}
bool Context::shown(NodeId id) const {
  for (NodeId n = id; n != kNoNode && tree.valid(n); n = tree[n].parent)
    if (!tree[n].visible) return false;
  return true;
}

void Context::emit(UiEvent e) { pending_.push_back(std::move(e)); }
void Context::dispatch() {
  if (dispatching_) return;
  dispatching_ = true;
  for (size_t i = 0; i < pending_.size(); ++i) {   // callbacks may emit more
    const UiEvent e = pending_[i];
    events_.push_back(e);
    if (auto it = callbacks_.find(e.node); it != callbacks_.end()) { auto fn = it->second; fn(e); }
    if (on_event) on_event(e);
  }
  pending_.clear();
  dispatching_ = false;
}
std::vector<UiEvent> Context::take_events() {
  std::vector<UiEvent> out;
  out.swap(events_);
  return out;
}
void Context::set_callback(NodeId id, std::function<void(const UiEvent&)> fn) {
  if (fn) callbacks_[id] = std::move(fn);
  else callbacks_.erase(id);
}

// ---- styling ------------------------------------------------------------------------------------------------------------------------------
Look Context::target_look(const Widget& w) const {
  const WidgetStyle& s = w.style;
  Look l = !w.enabled ? s.disabled : (w.pressed || w.flash > 0.f) ? s.pressed : w.hovered ? s.hover : w.checked ? s.checked : s.normal;
  if (w.enabled && w.checked && (w.pressed || w.hovered || w.flash > 0.f)) {   // a checked toggle keeps its fill while hovered / pressed
    Look c = s.checked;
    c.border = l.border;
    if (w.pressed) { const float k = 0.4f; l.bg = {c.bg.r + (l.bg.r - c.bg.r) * k, c.bg.g + (l.bg.g - c.bg.g) * k, c.bg.b + (l.bg.b - c.bg.b) * k, c.bg.a}; }
    else l.bg = c.bg;
    l.accent = c.accent;
    l.text = c.text;
  }
  if (w.focused && w.enabled) {
    l.border = s.focus;
    l.border_width = std::max(l.border_width, s.focus_width);
  }
  return l;
}

static void set_font(const Theme& th, Node& n, bool bold = false) {
  n.text_style.font = bold && th.bold ? th.bold : th.font;
  n.text_style.size = th.font_size;
}

void Context::restyle(NodeId id) {
  Widget& w = widgets_[id];
  Theme& th = theme;
  switch (w.kind) {
    case WidgetKind::Button: w.style = th.button; break;
    case WidgetKind::Toggle: w.style = th.toggle; break;
    case WidgetKind::Slider: w.style = th.slider; break;
    case WidgetKind::TextField: w.style = th.text_field; break;
    case WidgetKind::Scroll: w.style = th.scroll; break;
    case WidgetKind::List: w.style = th.list; break;
    case WidgetKind::ListItem: w.style = th.list_item; break;
  }
  Node& n = tree[id];
  switch (w.kind) {
    case WidgetKind::Button:
    case WidgetKind::ListItem:
      n.radius = w.style.radius;
      if (tree.valid(w.part[0])) set_font(th, tree[w.part[0]]);
      break;
    case WidgetKind::Toggle:
      if (tree.valid(w.part[0])) tree[w.part[0]].radius = w.style.radius;
      if (tree.valid(w.part[1])) tree[w.part[1]].radius = std::max(w.style.radius - 2.f, 0.f);
      if (tree.valid(w.part[2])) set_font(th, tree[w.part[2]]);
      break;
    case WidgetKind::Slider:
      for (int i = 0; i < 2; ++i) if (tree.valid(w.part[i])) tree[w.part[i]].radius = 3.f;
      if (tree.valid(w.part[2])) tree[w.part[2]].radius = tree[w.part[2]].width.value * 0.5f;
      break;
    case WidgetKind::TextField:
      n.radius = w.style.radius;
      if (tree.valid(w.part[0])) set_font(th, tree[w.part[0]]);
      for (int i = 1; i < 3; ++i) if (tree.valid(w.part[i])) tree[w.part[i]].height = Size::px(th.font_size * 1.25f);
      break;
    case WidgetKind::Scroll:
    case WidgetKind::List:
      n.radius = w.style.radius;
      break;
  }
  w.cur = w.from = w.to = target_look(w);
  w.tween = 1.f;
  apply_look(id, w);
}

void Context::set_theme(const Theme& t) {
  theme = t;
  for (auto& [id, w] : widgets_)
    if (tree.valid(id)) restyle(id);
}

void Context::apply_look(NodeId id, Widget& w) {
  const Look& l = w.cur;
  Node& n = tree[id];
  auto part = [&](int i) -> Node* { return tree.valid(w.part[i]) ? &tree[w.part[i]] : nullptr; };
  switch (w.kind) {
    case WidgetKind::Button:
    case WidgetKind::ListItem:
      n.color = l.bg;
      n.border_color = l.border;
      n.border = l.border_width;
      if (Node* t = part(0)) t->text_color = l.text;
      break;
    case WidgetKind::Toggle:
      if (Node* b = part(0)) { b->color = l.bg; b->border_color = l.border; b->border = l.border_width; }
      if (Node* c = part(1)) c->color = l.accent;
      if (Node* t = part(2)) t->text_color = l.text;
      break;
    case WidgetKind::Slider:
      if (Node* t = part(0)) t->color = l.bg;
      if (Node* f = part(1)) f->color = l.accent;
      if (Node* th = part(2)) { th->color = l.text; th->border_color = l.border; th->border = l.border_width; }
      break;
    case WidgetKind::TextField:
      n.color = l.bg;
      n.border_color = l.border;
      n.border = l.border_width;
      if (Node* c = part(1)) c->color = l.accent;
      if (Node* s = part(2)) s->color = {l.accent.r, l.accent.g, l.accent.b, l.accent.a * 0.4f};
      break;
    case WidgetKind::Scroll:
    case WidgetKind::List:
      n.color = l.bg;
      n.border_color = l.border;
      n.border = l.border_width;
      if (Node* th = part(2)) th->color = l.accent;
      break;
  }
}

// ---- building -----------------------------------------------------------------------------------------------------------------------------
NodeId Context::panel(NodeId parent, LayoutKind layout) {
  NodeId id = tree.add(parent, "panel");
  Node& n = tree[id];
  n.layout = layout;
  n.spacing = theme.spacing;
  if (layout == LayoutKind::Column || layout == LayoutKind::Row) n.height = Size::fit();
  return id;
}

NodeId Context::label(NodeId parent, const std::string& text, bool bold) {
  NodeId id = tree.add(parent, "label");
  Node& n = tree[id];
  n.text = text;
  set_font(theme, n, bold);
  n.text_color = theme.text;
  n.height = Size::fit();
  n.pointer = Pointer::Pass;
  return id;
}

NodeId Context::button(NodeId parent, const std::string& text) {
  NodeId id = tree.add(parent, "button");
  Node& n = tree[id];
  n.height = Size::px(theme.control_height);
  n.pointer = Pointer::Block;
  NodeId l = tree.add(id, "label");
  tree[l].text = text;
  tree[l].text_style.h_align = tree[l].text_style.v_align = Align::Center;
  tree[l].text_style.wrap = false;
  tree[l].pointer = Pointer::Pass;
  Widget w;
  w.kind = WidgetKind::Button;
  w.part[0] = l;
  widgets_[id] = w;
  restyle(id);
  return id;
}

NodeId Context::toggle(NodeId parent, const std::string& text, bool checked) {
  NodeId id = tree.add(parent, "toggle");
  Node& n = tree[id];
  n.layout = LayoutKind::Row;
  n.height = Size::px(28.f);
  n.spacing = 10.f;
  n.align = CrossAlign::Center;
  n.pointer = Pointer::Block;
  NodeId box = tree.add(id, "box");
  tree[box].width = tree[box].height = Size::px(22.f);
  tree[box].pointer = Pointer::Pass;
  NodeId check = tree.add(box, "check");
  tree[check].width = tree[check].height = Size::px(10.f);
  tree[check].anchor_min[0] = tree[check].anchor_max[0] = tree[check].anchor_min[1] = tree[check].anchor_max[1] = 0.5f;
  tree[check].pivot[0] = tree[check].pivot[1] = 0.5f;
  tree[check].pointer = Pointer::Pass;
  NodeId l = tree.add(id, "label");
  tree[l].text = text;
  tree[l].text_style.v_align = Align::Center;
  tree[l].text_style.wrap = false;
  tree[l].pointer = Pointer::Pass;
  Widget w;
  w.kind = WidgetKind::Toggle;
  w.checked = checked;
  w.part[0] = box;
  w.part[1] = check;
  w.part[2] = l;
  widgets_[id] = w;
  restyle(id);
  return id;
}

NodeId Context::slider(NodeId parent, float value, float min, float max, float step) {
  NodeId id = tree.add(parent, "slider");
  Node& n = tree[id];
  n.height = Size::px(26.f);
  n.padding[0] = n.padding[2] = 10.f;
  n.pointer = Pointer::Block;
  NodeId track = tree.add(id, "track"), fill = tree.add(id, "fill"), thumb = tree.add(id, "thumb");
  for (NodeId p : {track, fill}) {
    Node& t = tree[p];
    t.height = Size::px(6.f);
    t.anchor_min[1] = t.anchor_max[1] = 0.5f;
    t.pivot[1] = 0.5f;
    t.margin[0] = t.margin[2] = -10.f;
    t.pointer = Pointer::Pass;
  }
  Node& th = tree[thumb];
  th.width = th.height = Size::px(20.f);
  th.anchor_min[1] = th.anchor_max[1] = 0.5f;
  th.pivot[0] = th.pivot[1] = 0.5f;
  th.pointer = Pointer::Pass;
  Widget w;
  w.kind = WidgetKind::Slider;
  w.min = min;
  w.max = max;
  w.step = step;
  w.value = clampf(value, std::min(min, max), std::max(min, max));
  w.part[0] = track;
  w.part[1] = fill;
  w.part[2] = thumb;
  widgets_[id] = w;
  restyle(id);
  return id;
}

NodeId Context::text_field(NodeId parent, const std::string& text, const std::string& placeholder) {
  NodeId id = tree.add(parent, "text_field");
  Node& n = tree[id];
  n.height = Size::px(theme.control_height);
  n.padding[0] = n.padding[2] = 10.f;
  n.clip = true;
  n.pointer = Pointer::Block;
  NodeId t = tree.add(id, "text"), caret = tree.add(id, "caret"), sel = tree.add(id, "selection");
  tree[t].width = Size::fit();
  tree[t].anchor_max[0] = 0.f;
  tree[t].text_style.v_align = Align::Center;
  tree[t].text_style.wrap = false;
  tree[t].pointer = Pointer::Pass;
  for (NodeId p : {caret, sel}) {
    Node& c = tree[p];
    c.anchor_min[0] = c.anchor_max[0] = 0.f;
    c.anchor_min[1] = c.anchor_max[1] = 0.5f;
    c.pivot[1] = 0.5f;
    c.pointer = Pointer::Pass;
  }
  tree[caret].width = Size::px(2.f);
  tree[sel].width = Size::px(0.f);
  tree.reparent(sel, id, 0);   // the selection sits behind the text
  Widget w;
  w.kind = WidgetKind::TextField;
  w.text = text;
  w.placeholder = placeholder;
  w.caret = w.anchor = uint32_t(text.size());
  w.part[0] = t;
  w.part[1] = caret;
  w.part[2] = sel;
  widgets_[id] = w;
  restyle(id);
  return id;
}

NodeId Context::scroll_view(NodeId parent) {
  NodeId id = tree.add(parent, "scroll");
  tree[id].clip = true;
  tree[id].pointer = Pointer::Block;
  NodeId content = tree.add(id, "content");
  Node& c = tree[content];
  c.layout = LayoutKind::Column;
  c.spacing = theme.spacing;
  c.height = Size::fit();
  c.anchor_min[1] = c.anchor_max[1] = 0.f;
  c.pointer = Pointer::Pass;
  NodeId bar = tree.add(id, "bar"), thumb = tree.add(bar, "thumb");
  Node& b = tree[bar];
  b.width = Size::px(6.f);
  b.anchor_min[0] = b.anchor_max[0] = 1.f;
  b.pivot[0] = 1.f;
  b.offset[0] = -2.f;
  b.margin[1] = b.margin[3] = 2.f;
  b.pointer = Pointer::Pass;
  b.visible = false;
  tree[thumb].radius = 3.f;
  tree[thumb].pointer = Pointer::Pass;
  Widget w;
  w.kind = WidgetKind::Scroll;
  w.focusable = false;
  w.part[0] = content;
  w.part[1] = bar;
  w.part[2] = thumb;
  widgets_[id] = w;
  restyle(id);
  tree[bar].radius = 3.f;
  return id;
}

NodeId Context::content_of(NodeId id) const {
  const Widget* w = widget(id);
  return w && (w->kind == WidgetKind::Scroll || w->kind == WidgetKind::List) ? w->part[0] : kNoNode;
}

NodeId Context::list(NodeId parent) {
  NodeId id = scroll_view(parent);
  Widget& w = widgets_[id];
  w.kind = WidgetKind::List;
  w.focusable = true;
  tree[w.part[0]].spacing = 2.f;
  tree[w.part[0]].padding[0] = tree[w.part[0]].padding[1] = tree[w.part[0]].padding[2] = tree[w.part[0]].padding[3] = 4.f;
  restyle(id);
  return id;
}

NodeId Context::list_add(NodeId list_id, const std::string& text) {
  Widget* lw = widget(list_id);
  if (!lw || lw->kind != WidgetKind::List) return kNoNode;
  NodeId item = tree.add(lw->part[0], "item");
  tree[item].height = Size::px(std::max(theme.control_height - 6.f, 20.f));
  tree[item].pointer = Pointer::Block;
  NodeId l = tree.add(item, "label");
  tree[l].text = text;
  tree[l].text_style.v_align = Align::Center;
  tree[l].text_style.wrap = false;
  tree[l].padding[0] = 10.f;
  tree[l].pointer = Pointer::Pass;
  Widget w;
  w.kind = WidgetKind::ListItem;
  w.focusable = false;
  w.list = list_id;
  w.part[0] = l;
  const int idx = int(tree[lw->part[0]].children.size()) - 1;
  w.checked = idx == widgets_[list_id].selected;
  widgets_[item] = w;
  restyle(item);
  return item;
}

void Context::list_clear(NodeId list_id) {
  Widget* lw = widget(list_id);
  if (!lw || lw->kind != WidgetKind::List) return;
  const std::vector<NodeId> kids = tree[lw->part[0]].children;
  for (NodeId k : kids) remove(k);
  widgets_[list_id].selected = -1;
  widgets_[list_id].scroll = widgets_[list_id].scroll_target = 0.f;
}

void Context::remove(NodeId id) {
  if (id == 0 || !tree.valid(id)) return;
  std::vector<NodeId> stack{id};
  std::vector<NodeId> all;
  while (!stack.empty()) {
    NodeId n = stack.back();
    stack.pop_back();
    all.push_back(n);
    for (NodeId c : tree[n].children) stack.push_back(c);
  }
  for (NodeId n : all) {
    widgets_.erase(n);
    callbacks_.erase(n);
    if (focus_ == n) focus_ = kNoNode;
    if (hover_ == n) hover_ = kNoNode;
    if (captured_ == n) captured_ = kNoNode;
    anims_.erase(std::remove_if(anims_.begin(), anims_.end(), [n](const Anim& a) { return a.node == n; }), anims_.end());
  }
  tree.remove(id);
}

// ---- state --------------------------------------------------------------------------------------------------------------------------------
void Context::set_enabled(NodeId id, bool on) {
  Widget* w = widget(id);
  if (!w) return;
  w->enabled = on;
  if (!on) {
    w->pressed = false;
    if (focus_ == id) focus(kNoNode);
    if (captured_ == id) captured_ = kNoNode;
  }
}

void Context::set_label(NodeId id, const std::string& text) {
  Widget* w = widget(id);
  if (!w) return;
  const int part = w->kind == WidgetKind::Toggle ? 2 : 0;
  if (w->kind == WidgetKind::Button || w->kind == WidgetKind::Toggle || w->kind == WidgetKind::ListItem)
    if (tree.valid(w->part[part])) tree[w->part[part]].text = text;
}

void Context::set_checked(NodeId id, bool on, bool do_emit) {
  Widget* w = widget(id);
  if (!w || w->kind != WidgetKind::Toggle || w->checked == on) return;
  w->checked = on;
  if (do_emit) { UiEvent e; e.type = UiEvent::Type::Toggled; e.node = id; e.value = on ? 1.f : 0.f; emit(e); dispatch(); }
}

static float snap_value(const Widget& w, float v) {
  const float lo = std::min(w.min, w.max), hi = std::max(w.min, w.max);
  if (w.step > 0.f) v = w.min + std::round((v - w.min) / w.step) * w.step;
  return clampf(v, lo, hi);
}

void Context::set_value(NodeId id, float v, bool do_emit) {
  Widget* w = widget(id);
  if (!w || w->kind != WidgetKind::Slider) return;
  v = snap_value(*w, v);
  if (v == w->value) return;
  w->value = v;
  if (do_emit) { UiEvent e; e.type = UiEvent::Type::SliderChanged; e.node = id; e.value = v; emit(e); dispatch(); }
}

void Context::set_range(NodeId id, float min, float max, float step) {
  Widget* w = widget(id);
  if (!w || w->kind != WidgetKind::Slider) return;
  w->min = min;
  w->max = max;
  w->step = step;
  w->value = snap_value(*w, w->value);
}

void Context::set_text(NodeId id, const std::string& text, bool do_emit) {
  Widget* w = widget(id);
  if (!w || w->kind != WidgetKind::TextField || w->text == text) return;
  w->text = text;
  w->caret = w->anchor = uint32_t(text.size());
  if (do_emit) text_changed(id);
}
void Context::set_placeholder(NodeId id, const std::string& text) {
  if (Widget* w = widget(id)) w->placeholder = text;
}

void Context::set_selected(NodeId list_id, int index, bool do_emit) {
  Widget* lw = widget(list_id);
  if (!lw || lw->kind != WidgetKind::List) return;
  const auto& kids = tree[lw->part[0]].children;
  index = index < 0 || index >= int(kids.size()) ? -1 : index;
  if (index == lw->selected) return;
  lw->selected = index;
  for (size_t i = 0; i < kids.size(); ++i)
    if (Widget* iw = widget(kids[i])) iw->checked = int(i) == index;
  if (index >= 0) scroll_into_view(list_id, kids[size_t(index)]);
  if (do_emit) { UiEvent e; e.type = UiEvent::Type::ListSelected; e.node = list_id; e.index = index; emit(e); }
}
void Context::select(NodeId list_id, int index, bool do_emit) { set_selected(list_id, index, do_emit); dispatch(); }
int Context::list_size(NodeId list_id) const {
  const Widget* w = widget(list_id);
  return w && w->kind == WidgetKind::List ? int(tree[w->part[0]].children.size()) : 0;
}

void Context::scroll_metrics(NodeId id, const Widget& w, float* view, float* content) const {
  *view = tree[id].content_rect().h;
  *content = tree.valid(w.part[0]) ? tree[w.part[0]].rect.h : 0.f;
}
void Context::scroll_to(NodeId id, float offset, bool smooth) {
  Widget* w = widget(id);
  if (!w || (w->kind != WidgetKind::Scroll && w->kind != WidgetKind::List)) return;
  float view, content;
  scroll_metrics(id, *w, &view, &content);
  w->scroll_target = clampf(offset, 0.f, std::max(content - view, 0.f));
  if (!smooth) w->scroll = w->scroll_target;
}
void Context::scroll_into_view(NodeId id, NodeId child) {
  Widget* w = widget(id);
  if (!w || (w->kind != WidgetKind::Scroll && w->kind != WidgetKind::List) || !tree.valid(child)) return;
  float view, content;
  scroll_metrics(id, *w, &view, &content);
  const float top = tree[child].rect.y - tree[w->part[0]].rect.y, bottom = top + tree[child].rect.h;
  float t = w->scroll_target;
  if (top < t) t = top;
  else if (bottom > t + view) t = bottom - view;
  w->scroll_target = clampf(t, 0.f, std::max(content - view, 0.f));
}

bool Context::wants_text_input() const {
  const Widget* w = widget(focus_);
  return w && w->kind == WidgetKind::TextField;
}

// ---- focus --------------------------------------------------------------------------------------------------------------------------------
void Context::focus(NodeId id) {
  if (id != kNoNode) {
    const Widget* w = widget(id);
    if (!w || !w->focusable || !w->enabled || !tree.valid(id)) id = kNoNode;
  }
  if (id == focus_) return;
  if (Widget* old = widget(focus_)) {
    old->focused = false;
    UiEvent e; e.type = UiEvent::Type::FocusLost; e.node = focus_; emit(e);
  }
  focus_ = id;
  if (Widget* w = widget(id)) {
    w->focused = true;
    blink_ = 0.f;
    UiEvent e; e.type = UiEvent::Type::FocusGained; e.node = id; emit(e);
    for (NodeId p = tree[id].parent; p != kNoNode && tree.valid(p); p = tree[p].parent) scroll_into_view(p, id);
  }
  dispatch();
}

std::vector<NodeId> Context::focusables() const {
  std::vector<NodeId> out;
  std::vector<NodeId> stack{0};
  while (!stack.empty()) {
    const NodeId n = stack.back();
    stack.pop_back();
    if (!tree[n].visible) continue;
    if (auto it = widgets_.find(n); it != widgets_.end() && it->second.focusable && it->second.enabled) out.push_back(n);
    const auto& kids = tree[n].children;
    for (size_t i = kids.size(); i-- > 0;) stack.push_back(kids[i]);
  }
  return out;
}

void Context::move_focus(Nav n) {
  const std::vector<NodeId> fs = focusables();
  if (fs.empty()) return;
  auto cur = std::find(fs.begin(), fs.end(), focus_);
  if (n == Nav::Next || n == Nav::Prev) {
    size_t i = cur == fs.end() ? (n == Nav::Next ? fs.size() - 1 : 0) : size_t(cur - fs.begin());
    i = n == Nav::Next ? (i + 1) % fs.size() : (i + fs.size() - 1) % fs.size();
    focus(fs[i]);
    return;
  }
  if (cur == fs.end()) { focus(fs[0]); return; }
  // Directional: among widgets lying in that direction, prefer the ones overlapping this one's extent across the direction (nearest edge first), then
  // the rest by edge distance plus how far off to the side they are.
  const Rect a = tree[focus_].rect;
  const bool horiz = n == Nav::Left || n == Nav::Right;
  NodeId best = kNoNode;
  float best_score = 1e30f;
  for (NodeId c : fs) {
    if (c == focus_) continue;
    const Rect r = tree[c].rect;
    const float dx = r.x + r.w * 0.5f - (a.x + a.w * 0.5f), dy = r.y + r.h * 0.5f - (a.y + a.h * 0.5f);
    float along_c, gap;
    switch (n) {
      case Nav::Left: along_c = -dx; gap = a.x - (r.x + r.w); break;
      case Nav::Right: along_c = dx; gap = r.x - (a.x + a.w); break;
      case Nav::Up: along_c = -dy; gap = a.y - (r.y + r.h); break;
      default: along_c = dy; gap = r.y - (a.y + a.h); break;
    }
    if (along_c <= 1e-3f || gap < -1.f) continue;   // must lie beyond this widget's edge in that direction
    gap = std::max(gap, 0.f);
    const float lo = horiz ? std::max(a.y, r.y) : std::max(a.x, r.x), hi = horiz ? std::min(a.y + a.h, r.y + r.h) : std::min(a.x + a.w, r.x + r.w);
    const float across = std::fabs(horiz ? dy : dx);
    const float score = hi > lo ? gap : 10000.f + gap + across * 2.f;
    if (score < best_score) { best_score = score; best = c; }
  }
  if (best != kNoNode) focus(best);
}

// ---- input ----------------------------------------------------------------------------------------------------------------------------------
void Context::click(NodeId id) {
  Widget* w = widget(id);
  if (!w || !w->enabled) return;
  UiEvent e;
  e.node = id;
  if (w->kind == WidgetKind::Toggle) {
    w->checked = !w->checked;
    e.type = UiEvent::Type::Toggled;
    e.value = w->checked ? 1.f : 0.f;
  } else {
    e.type = UiEvent::Type::Click;
  }
  emit(e);
}

void Context::set_value_from_x(NodeId id, float x) {
  Widget* w = widget(id);
  const Rect c = tree[id].content_rect();
  const float f = c.w > 0.f ? clampf((x - c.x) / c.w, 0.f, 1.f) : 0.f;
  set_value(id, w->min + f * (w->max - w->min), true);
}

uint32_t Context::caret_from_x(NodeId id, float x) const {
  const Widget& w = widgets_.at(id);
  const Node& t = tree[w.part[0]];
  const TextLayout l = layout_text(nullptr, t.text_style, w.text, 0.f);
  if (l.lines.empty()) return 0;
  return std::min<uint32_t>(index_at(l, x - t.rect.x, l.line_height * 0.5f), uint32_t(w.text.size()));
}

bool Context::on_pointer_move(float x, float y) {
  const NodeId hit = tree.hit_test(x, y);
  over_ui_ = hit != kNoNode;
  NodeId target = widget_of(hit);
  if (target != kNoNode && !widgets_[target].enabled) target = kNoNode;
  if (target != hover_) {
    if (Widget* o = widget(hover_)) { o->hovered = false; UiEvent e; e.type = UiEvent::Type::Unhover; e.node = hover_; emit(e); }
    hover_ = target;
    if (Widget* n = widget(hover_)) { n->hovered = true; UiEvent e; e.type = UiEvent::Type::Hover; e.node = hover_; emit(e); }
  }
  if (Widget* c = widget(captured_)) {
    if (c->kind == WidgetKind::Slider) set_value_from_x(captured_, x);
    else if (c->kind == WidgetKind::TextField) { c->caret = caret_from_x(captured_, x); begin_edit_blink(); }
    else if ((c->kind == WidgetKind::Scroll || c->kind == WidgetKind::List) && c->dragging_thumb) {
      float view, content;
      scroll_metrics(captured_, *c, &view, &content);
      const Rect track = tree[c->part[1]].rect;
      if (track.h > 0.f && content > view) {
        const float top = y - c->thumb_grab - track.y;
        scroll_to(captured_, top / track.h * content, false);
      }
    }
  }
  dispatch();
  return over_ui_;
}

bool Context::on_pointer_button(float x, float y, int button, bool down) {
  const NodeId hit = tree.hit_test(x, y);
  over_ui_ = hit != kNoNode;
  if (button != 0) return over_ui_;
  NodeId id = widget_of(hit);
  if (down) {
    // a scroll bar thumb under the pointer takes precedence over whatever is under it
    if (NodeId sc = scroller_of(hit); sc != kNoNode) {
      Widget& s = widgets_[sc];
      float view, content;
      scroll_metrics(sc, s, &view, &content);
      if (tree[s.part[1]].visible && tree[s.part[1]].rect.contains(x, y) && content > view) {
        const Rect th = tree[s.part[2]].rect;
        s.dragging_thumb = true;
        s.thumb_grab = th.contains(x, y) ? y - th.y : th.h * 0.5f;
        captured_ = sc;
        on_pointer_move(x, y);
        return true;
      }
    }
    if (id == kNoNode || !widgets_[id].enabled) {
      focus(kNoNode);
      dispatch();
      return over_ui_;
    }
    Widget& w = widgets_[id];
    const NodeId fid = w.kind == WidgetKind::ListItem ? w.list : id;
    focus(widgets_[fid].focusable ? fid : kNoNode);
    w.pressed = true;
    captured_ = id;
    switch (w.kind) {
      case WidgetKind::Slider: set_value_from_x(id, x); break;
      case WidgetKind::TextField: w.caret = w.anchor = caret_from_x(id, x); begin_edit_blink(); break;
      case WidgetKind::ListItem: {
        const auto& kids = tree[tree[id].parent].children;
        set_selected(w.list, int(std::find(kids.begin(), kids.end(), id) - kids.begin()), true);
        break;
      }
      default: break;
    }
    dispatch();
    return true;
  }
  if (Widget* c = widget(captured_)) {
    const bool inside = id == captured_;
    c->pressed = false;
    c->dragging_thumb = false;
    if (inside && (c->kind == WidgetKind::Button || c->kind == WidgetKind::Toggle)) click(captured_);
  }
  captured_ = kNoNode;
  dispatch();
  return over_ui_;
}

bool Context::on_scroll(float x, float y, float, float dy) {
  const NodeId sc = scroller_of(tree.hit_test(x, y));
  if (sc == kNoNode) return false;
  Widget& w = widgets_[sc];
  scroll_to(sc, w.scroll_target - dy * 48.f, true);
  return true;
}

bool Context::on_text(std::string_view s) {
  if (!wants_text_input()) return false;
  insert_text(focus_, s);
  dispatch();
  return true;
}

void Context::text_changed(NodeId id) {
  UiEvent e;
  e.type = UiEvent::Type::TextChanged;
  e.node = id;
  e.text = widgets_[id].text;
  emit(e);
  begin_edit_blink();
}

void Context::erase_range(Widget& w, uint32_t a, uint32_t b) {
  if (a > b) std::swap(a, b);
  b = std::min<uint32_t>(b, uint32_t(w.text.size()));
  if (a >= b) return;
  w.text.erase(a, b - a);
  w.caret = w.anchor = a;
}

void Context::insert_text(NodeId id, std::string_view s) {
  Widget& w = widgets_[id];
  std::string clean;
  for (size_t i = 0; i < s.size(); ++i) {
    const uint8_t c = uint8_t(s[i]);
    if (c == '\n' || c == '\r' || c == '\t') clean += ' ';
    else if (c >= 0x20 && c != 0x7F) clean += char(c);
  }
  if (clean.empty()) return;
  if (w.caret != w.anchor) erase_range(w, w.anchor, w.caret);
  if (w.max_chars) {
    const size_t room = w.max_chars > count_chars(w.text) ? w.max_chars - count_chars(w.text) : 0;
    size_t chars = 0, cut = 0;
    while (cut < clean.size() && chars < room) { cut = next_boundary(clean, uint32_t(cut)); ++chars; }
    clean.resize(cut);
    if (clean.empty()) return;
  }
  w.text.insert(w.caret, clean);
  w.caret += uint32_t(clean.size());
  w.anchor = w.caret;
  text_changed(id);
}

bool Context::edit_key(NodeId id, Key key, uint8_t mods) {
  Widget& w = widgets_[id];
  const bool shift = mods & kShift, ctrl = mods & kCtrl;
  const bool has_sel = w.caret != w.anchor;
  auto move = [&](uint32_t to) { w.caret = to; if (!shift) w.anchor = to; begin_edit_blink(); };
  switch (key) {
    case Key::Left:
      if (has_sel && !shift) move(std::min(w.caret, w.anchor)); else move(prev_boundary(w.text, w.caret));
      return true;
    case Key::Right:
      if (has_sel && !shift) move(std::max(w.caret, w.anchor)); else move(next_boundary(w.text, w.caret));
      return true;
    case Key::Home: move(0); return true;
    case Key::End: move(uint32_t(w.text.size())); return true;
    case Key::Backspace:
      if (has_sel) erase_range(w, w.anchor, w.caret);
      else if (w.caret > 0) erase_range(w, prev_boundary(w.text, w.caret), w.caret);
      else return true;
      text_changed(id);
      return true;
    case Key::Delete:
      if (has_sel) erase_range(w, w.anchor, w.caret);
      else if (w.caret < w.text.size()) erase_range(w, w.caret, next_boundary(w.text, w.caret));
      else return true;
      text_changed(id);
      return true;
    case Key::Enter: {
      UiEvent e; e.type = UiEvent::Type::TextSubmitted; e.node = id; e.text = w.text; emit(e);
      return true;
    }
    case Key::Escape: {
      UiEvent e; e.type = UiEvent::Type::Cancel; e.node = id; emit(e);
      focus(kNoNode);
      return true;
    }
    case Key::A:
      if (!ctrl) return false;
      w.anchor = 0;
      w.caret = uint32_t(w.text.size());
      return true;
    case Key::C:
    case Key::X:
      if (!ctrl) return false;
      if (has_sel) {
        const uint32_t a = std::min(w.anchor, w.caret), b = std::max(w.anchor, w.caret);
        clip_set(w.text.substr(a, b - a));
        if (key == Key::X) { erase_range(w, a, b); text_changed(id); }
      }
      return true;
    case Key::V:
      if (!ctrl) return false;
      insert_text(id, clip_get());
      return true;
    default: return false;
  }
}

bool Context::on_key(Key key, bool down, uint8_t mods) {
  if (!down || key == Key::None) return false;
  bool handled = false;
  if (wants_text_input()) {
    handled = edit_key(focus_, key, mods);
    if (!handled && key == Key::Space) handled = true;   // the space arrives as text
    if (handled) { dispatch(); return true; }
  }
  bool r = false;
  switch (key) {
    case Key::Tab: r = on_nav((mods & kShift) ? Nav::Prev : Nav::Next); break;
    case Key::Left: r = on_nav(Nav::Left); break;
    case Key::Right: r = on_nav(Nav::Right); break;
    case Key::Up: r = on_nav(Nav::Up); break;
    case Key::Down: r = on_nav(Nav::Down); break;
    case Key::Enter:
    case Key::Space: r = on_nav(Nav::Accept); break;
    case Key::Escape: r = on_nav(Nav::Cancel); break;
    default: break;
  }
  return r;
}

bool Context::on_nav(Nav n) {
  Widget* f = widget(focus_);
  if (!f) {
    if (n == Nav::Cancel || n == Nav::Accept) return false;
    const auto fs = focusables();
    if (fs.empty()) return false;
    focus(n == Nav::Prev || n == Nav::Up || n == Nav::Left ? fs.back() : fs.front());
    return true;
  }
  const NodeId id = focus_;
  bool done = false;
  switch (n) {
    case Nav::Cancel: {
      UiEvent e; e.type = UiEvent::Type::Cancel; e.node = id; emit(e);
      if (f->kind == WidgetKind::TextField) focus(kNoNode);
      done = true;
      break;
    }
    case Nav::Accept:
      done = true;
      if (f->kind == WidgetKind::Button || f->kind == WidgetKind::Toggle) { f->flash = 0.12f; click(id); }
      else if (f->kind == WidgetKind::List) { UiEvent e; e.type = UiEvent::Type::ListActivated; e.node = id; e.index = f->selected; if (f->selected >= 0) emit(e); }
      else if (f->kind == WidgetKind::TextField) { UiEvent e; e.type = UiEvent::Type::TextSubmitted; e.node = id; e.text = f->text; emit(e); }
      else done = false;
      break;
    case Nav::Left:
    case Nav::Right:
      if (f->kind == WidgetKind::Slider) {
        const float step = f->step > 0.f ? f->step : std::fabs(f->max - f->min) * 0.05f;
        set_value(id, f->value + (n == Nav::Right ? step : -step), true);
        done = true;
      }
      break;
    case Nav::Up:
    case Nav::Down:
      if (f->kind == WidgetKind::List) {
        const int count = list_size(id), want = f->selected < 0 ? (n == Nav::Down ? 0 : count - 1) : f->selected + (n == Nav::Down ? 1 : -1);
        if (want >= 0 && want < count) { set_selected(id, want, true); done = true; }
      }
      break;
    default: break;
  }
  if (!done) {
    const NodeId before = focus_;
    move_focus(n);
    done = focus_ != before;
  }
  dispatch();
  return done;
}

// ---- time -----------------------------------------------------------------------------------------------------------------------------------

void Context::sync(NodeId id, Widget& w, float dt) {
  auto part = [&](int i) -> Node* { return tree.valid(w.part[i]) ? &tree[w.part[i]] : nullptr; };
  switch (w.kind) {
    case WidgetKind::Slider: {
      const float f = w.max != w.min ? clampf((w.value - w.min) / (w.max - w.min), 0.f, 1.f) : 0.f;
      if (Node* fill = part(1)) fill->anchor_max[0] = f;
      if (Node* th = part(2)) th->anchor_min[0] = th->anchor_max[0] = f;
      break;
    }
    case WidgetKind::TextField: {
      Node &t = *part(0), &caret = *part(1), &sel = *part(2);
      const bool placeholder = w.text.empty();
      t.text = placeholder ? w.placeholder : w.text;
      if (placeholder) t.text_color = w.style.normal.text, t.text_color.a *= 0.5f; else t.text_color = w.cur.text;
      const TextLayout l = layout_text(nullptr, t.text_style, w.text, 0.f);
      auto x_of = [&](uint32_t byte) { float x = 0.f; uint32_t line; if (!l.lines.empty()) caret_position(l, byte, &x, &line); return x; };
      const float cx = x_of(w.caret);
      const float inner = tree[id].content_rect().w;
      if (inner > 4.f) {
        if (cx - w.text_scroll > inner - 2.f) w.text_scroll = cx - inner + 2.f;
        if (cx - w.text_scroll < 0.f) w.text_scroll = cx;
        w.text_scroll = clampf(w.text_scroll, 0.f, std::max(l.width - inner + 2.f, 0.f));
      }
      t.offset[0] = -w.text_scroll;
      caret.offset[0] = cx - w.text_scroll;
      caret.visible = w.focused && std::fmod(blink_, 1.1f) < 0.6f;
      sel.visible = w.focused && w.caret != w.anchor;
      if (sel.visible) {
        const float a = x_of(std::min(w.caret, w.anchor)), b = x_of(std::max(w.caret, w.anchor));
        sel.offset[0] = a - w.text_scroll;
        sel.width = Size::px(b - a);
      }
      break;
    }
    case WidgetKind::Scroll:
    case WidgetKind::List: {
      float view, content;
      scroll_metrics(id, w, &view, &content);
      const float max_scroll = std::max(content - view, 0.f);
      w.scroll_target = clampf(w.scroll_target, 0.f, max_scroll);
      const float diff = w.scroll_target - w.scroll;
      w.scroll = std::fabs(diff) < 0.1f ? w.scroll_target : w.scroll + diff * (1.f - std::exp(-dt * 18.f));
      w.scroll = clampf(w.scroll, 0.f, max_scroll);
      tree[w.part[0]].offset[1] = -w.scroll;
      Node& bar = tree[w.part[1]];
      bar.visible = max_scroll > 0.5f;
      if (bar.visible) {
        Node& th = tree[w.part[2]];
        th.anchor_min[1] = w.scroll / content;
        th.anchor_max[1] = (w.scroll + view) / content;
      }
      break;
    }
    default: break;
  }
}

void Context::update(float dt) {
  time_ += dt;
  blink_ += dt;
  // widgets whose nodes were removed behind our back
  for (auto it = widgets_.begin(); it != widgets_.end();) {
    if (!tree.valid(it->first)) {
      if (focus_ == it->first) focus_ = kNoNode;
      if (hover_ == it->first) hover_ = kNoNode;
      if (captured_ == it->first) captured_ = kNoNode;
      it = widgets_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto& [id, w] : widgets_) {
    if (w.flash > 0.f) w.flash = std::max(w.flash - dt, 0.f);
    const Look target = target_look(w);
    if (!same(target, w.to)) { w.from = w.cur; w.to = target; w.tween = 0.f; }
    if (w.tween < 1.f) {
      w.tween = w.style.duration > 1e-5f ? std::min(w.tween + dt / w.style.duration, 1.f) : 1.f;
      w.cur = mix(w.from, w.to, ease(w.style.easing, w.tween));
    }
    sync(id, w, dt);
    apply_look(id, w);
  }
  // property tweens
  for (size_t i = 0; i < anims_.size();) {
    Anim& a = anims_[i];
    if (!tree.valid(a.node)) { anims_.erase(anims_.begin() + long(i)); continue; }
    a.t = a.dur > 1e-5f ? std::min(a.t + dt / a.dur, 1.f) : 1.f;
    const float v = a.from + (a.to - a.from) * ease(a.ease, a.t);
    Node& n = tree[a.node];
    switch (a.prop) {
      case Prop::Opacity: n.opacity = v; break;
      case Prop::OffsetX: n.offset[0] = v; break;
      case Prop::OffsetY: n.offset[1] = v; break;
      case Prop::Width: n.width = Size::px(v); break;
      case Prop::Height: n.height = Size::px(v); break;
    }
    if (a.t >= 1.f) {
      UiEvent e;
      e.type = UiEvent::Type::AnimationDone;
      e.node = a.node;
      e.value = a.to;
      emit(e);
      anims_.erase(anims_.begin() + long(i));
    } else {
      ++i;
    }
  }
  dispatch();
}

void Context::animate(NodeId node, Prop p, float to, float seconds, Ease e) {
  if (!tree.valid(node)) return;
  const Node& n = tree[node];
  float from = 0.f;
  switch (p) {
    case Prop::Opacity: from = n.opacity; break;
    case Prop::OffsetX: from = n.offset[0]; break;
    case Prop::OffsetY: from = n.offset[1]; break;
    case Prop::Width: from = n.width.mode == SizeMode::Fixed ? n.width.value : n.rect.w; break;
    case Prop::Height: from = n.height.mode == SizeMode::Fixed ? n.height.value : n.rect.h; break;
  }
  anims_.erase(std::remove_if(anims_.begin(), anims_.end(), [&](const Anim& a) { return a.node == node && a.prop == p; }), anims_.end());
  anims_.push_back({node, p, from, to, 0.f, seconds, e});
}

bool Context::animating(NodeId node) const {
  for (const Anim& a : anims_)
    if (a.node == node) return true;
  return false;
}

}  // namespace ignis::ui
