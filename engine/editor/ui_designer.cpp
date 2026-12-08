#include "editor/ui_designer.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <set>
#include <sstream>

namespace ignis::editor {
namespace {

json::Value arr(std::initializer_list<double> v) {
  json::Value a = json::Value::array();
  for (double d : v) a.push(json::Value(d));
  return a;
}

void collect_names(const json::Value& n, std::set<std::string>* out) {
  if (!n.is_object()) return;
  if (const auto* nm = n.find("name"); nm && nm->is_string()) out->insert(nm->as_string());
  if (const auto* ch = n.find("children"); ch && ch->is_array())
    for (const auto& c : ch->as_array()) collect_names(c, out);
}

}  // namespace

const std::vector<const char*>& ui_node_types() {
  static const std::vector<const char*> t = {"panel", "label", "button", "toggle", "slider", "text_field", "scroll_view", "list", "image"};
  return t;
}

const std::vector<UiKeyDef>& ui_key_defs() {
  using K = UiKeyKind;
  static const std::vector<UiKeyDef> d = {
      {"name", K::Text, "Node", {}, {}, "*"},
      {"visible", K::Bool, "Node", {}, {1, 0, 0, 0}, "*"},
      {"enabled", K::Bool, "Node", {}, {1, 0, 0, 0}, "button,toggle,slider,text_field,list"},
      {"width", K::Size, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"height", K::Size, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"anchor_min", K::Float2, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"anchor_max", K::Float2, "Layout", {}, {1, 1, 0, 0}, "*"},
      {"pivot", K::Float2, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"offset", K::Float2, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"margin", K::Float4, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"min_size", K::Float2, "Layout", {}, {0, 0, 0, 0}, "*"},
      {"max_size", K::Float2, "Layout", {}, {1e9f, 1e9f, 0, 0}, "*"},
      {"grow", K::Float, "Layout", {}, {1, 0, 0, 0}, "*"},
      {"align_self", K::Enum, "Layout", {"start", "center", "end"}, {0, 0, 0, 0}, "*"},
      {"layout", K::Enum, "Children", {"free", "row", "column", "grid"}, {2, 0, 0, 0}, "*"},
      {"padding", K::Float4, "Children", {}, {0, 0, 0, 0}, "*"},
      {"spacing", K::Float, "Children", {}, {0, 0, 0, 0}, "*"},
      {"justify", K::Enum, "Children", {"start", "center", "end", "space_between", "space_around"}, {0, 0, 0, 0}, "*"},
      {"align", K::Enum, "Children", {"start", "center", "end"}, {0, 0, 0, 0}, "*"},
      {"wrap", K::Bool, "Children", {}, {0, 0, 0, 0}, "*"},
      {"reverse", K::Bool, "Children", {}, {0, 0, 0, 0}, "*"},
      {"columns", K::Int, "Children", {}, {1, 0, 0, 0}, "*"},
      {"cell_height", K::Float, "Children", {}, {0, 0, 0, 0}, "*"},
      {"color", K::Color, "Look", {}, {0, 0, 0, 0}, "*"},
      {"border_color", K::Color, "Look", {}, {1, 1, 1, 1}, "*"},
      {"border", K::Float, "Look", {}, {0, 0, 0, 0}, "*"},
      {"radius", K::Float, "Look", {}, {0, 0, 0, 0}, "*"},
      {"opacity", K::Float, "Look", {}, {1, 0, 0, 0}, "*"},
      {"clip", K::Bool, "Look", {}, {0, 0, 0, 0}, "*"},
      {"pointer", K::Enum, "Look", {"auto", "block", "pass"}, {0, 0, 0, 0}, "*"},
      {"text", K::Text, "Text", {}, {0, 0, 0, 0}, "panel,label,button,toggle,text_field,image"},
      {"bold", K::Bool, "Text", {}, {0, 0, 0, 0}, "label,button,toggle"},
      {"text_size", K::Float, "Text", {}, {16, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"text_color", K::Color, "Text", {}, {1, 1, 1, 1}, "panel,label,button,toggle,list,image"},
      {"text_align", K::Enum, "Text", {"start", "center", "end"}, {0, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"text_valign", K::Enum, "Text", {"start", "center", "end"}, {0, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"text_wrap", K::Bool, "Text", {}, {1, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"line_spacing", K::Float, "Text", {}, {1, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"letter_spacing", K::Float, "Text", {}, {0, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"max_lines", K::Int, "Text", {}, {0, 0, 0, 0}, "panel,label,button,toggle,list,image"},
      {"image", K::Text, "Image", {}, {0, 0, 0, 0}, "*"},
      {"tint", K::Color, "Image", {}, {1, 1, 1, 1}, "*"},
      {"image_mode", K::Enum, "Image", {"stretch", "slice", "fit", "cover"}, {0, 0, 0, 0}, "*"},
      {"slice", K::Float4, "Image", {}, {0, 0, 0, 0}, "*"},
      {"uv_rect", K::Float4, "Image", {}, {0, 0, 1, 1}, "*"},
      {"checked", K::Bool, "Widget", {}, {0, 0, 0, 0}, "toggle"},
      {"value", K::Float, "Widget", {}, {0, 0, 0, 0}, "slider"},
      {"min", K::Float, "Widget", {}, {0, 0, 0, 0}, "slider"},
      {"max", K::Float, "Widget", {}, {1, 0, 0, 0}, "slider"},
      {"step", K::Float, "Widget", {}, {0, 0, 0, 0}, "slider"},
      {"placeholder", K::Text, "Widget", {}, {0, 0, 0, 0}, "text_field"},
      {"max_chars", K::Int, "Widget", {}, {0, 0, 0, 0}, "text_field"},
      {"selected", K::Int, "Widget", {}, {-1, 0, 0, 0}, "list"},
      {"focusable", K::Bool, "Widget", {}, {1, 0, 0, 0}, "button,toggle,slider,text_field,list"},
  };
  return d;
}

UiDesigner::UiDesigner() { new_document(); }

void UiDesigner::new_document() {
  doc_ = json::Value::object();
  json::Value root = json::Value::object();
  root.set("type", "panel");
  root.set("name", "root");
  root.set("layout", "column");
  root.set("padding", 16);
  root.set("spacing", 8);
  json::Value kids = json::Value::array();
  json::Value l = json::Value::object();
  l.set("type", "label");
  l.set("text", "New UI");
  l.set("bold", true);
  l.set("text_size", 24);
  kids.push(l);
  root.set("children", kids);
  doc_.set("version", 1);
  doc_.set("root", root);
  path_.clear();
  dirty_ = false;
  sel_.clear();
  undo_.clear();
  redo_.clear();
  last_coalesce_.clear();
  rebuild();
}

bool UiDesigner::load(const std::string& path, std::string* err) {
  std::ifstream f(path, std::ios::binary);
  if (!f) { if (err) *err = "cannot open " + path; return false; }
  std::stringstream ss;
  ss << f.rdbuf();
  try {
    json::Value v = json::Value::parse(ss.str());
    if (!v.is_object() || !v.find("root") || !v.find("root")->is_object()) { if (err) *err = "not a .ui file (needs an object \"root\")"; return false; }
    doc_ = std::move(v);
  } catch (const std::exception& e) {
    if (err) *err = e.what();
    return false;
  }
  path_ = path;
  dirty_ = false;
  sel_.clear();
  undo_.clear();
  redo_.clear();
  last_coalesce_.clear();
  rebuild();
  return true;
}

bool UiDesigner::save(const std::string& path, std::string* err) {
  const std::string target = path.empty() ? path_ : path;
  if (target.empty()) { if (err) *err = "no file name"; return false; }
  std::ofstream f(target, std::ios::binary);
  if (!f) { if (err) *err = "cannot write " + target; return false; }
  f << doc_.dump(2) << "\n";
  if (!f) { if (err) *err = "write failed: " + target; return false; }
  path_ = target;
  dirty_ = false;
  return true;
}

json::Value* UiDesigner::node(const UiPath& p) {
  json::Value* n = doc_.find("root") ? const_cast<json::Value*>(doc_.find("root")) : nullptr;
  for (uint32_t i : p) {
    if (!n || !n->is_object()) return nullptr;
    auto* ch = const_cast<json::Value*>(n->find("children"));
    if (!ch || !ch->is_array() || i >= ch->as_array().size()) return nullptr;
    n = &ch->as_array()[i];
  }
  return n && n->is_object() ? n : nullptr;
}
const json::Value* UiDesigner::node(const UiPath& p) const { return const_cast<UiDesigner*>(this)->node(p); }

size_t UiDesigner::child_count(const UiPath& p) const {
  const json::Value* n = node(p);
  const json::Value* ch = n ? n->find("children") : nullptr;
  return ch && ch->is_array() ? ch->as_array().size() : 0;
}

std::string UiDesigner::type_of(const UiPath& p) const {
  const json::Value* n = node(p);
  const json::Value* t = n ? n->find("type") : nullptr;
  return t && t->is_string() ? t->as_string() : "panel";
}

std::string UiDesigner::label_of(const UiPath& p) const {
  const json::Value* n = node(p);
  if (!n) return "?";
  std::string s = type_of(p);
  if (const auto* nm = n->find("name"); nm && nm->is_string() && !nm->as_string().empty()) s += "  \"" + nm->as_string() + "\"";
  else if (const auto* t = n->find("text"); t && t->is_string() && !t->as_string().empty()) s += "  " + t->as_string().substr(0, 24);
  return s;
}

void UiDesigner::select(const UiPath& p) {
  if (node(p)) sel_ = p;
}

json::Value* UiDesigner::children_of(json::Value* n, bool create) {
  auto* ch = const_cast<json::Value*>(n->find("children"));
  if (ch && ch->is_array()) return ch;
  if (!create) return nullptr;
  n->set("children", json::Value::array());
  return const_cast<json::Value*>(n->find("children"));
}

void UiDesigner::push_undo(const std::string& coalesce_key) {
  if (!coalesce_key.empty() && coalesce_key == last_coalesce_ && !undo_.empty()) { redo_.clear(); return; }
  undo_.push_back({doc_, sel_});
  if (undo_.size() > 200) undo_.erase(undo_.begin());
  redo_.clear();
  last_coalesce_ = coalesce_key;
}

void UiDesigner::changed() {
  dirty_ = true;
  rebuild();
}

bool UiDesigner::undo() {
  if (undo_.empty()) return false;
  redo_.push_back({doc_, sel_});
  doc_ = std::move(undo_.back().doc);
  sel_ = undo_.back().sel;
  undo_.pop_back();
  last_coalesce_.clear();
  changed();
  if (!node(sel_)) sel_.clear();
  return true;
}

bool UiDesigner::redo() {
  if (redo_.empty()) return false;
  undo_.push_back({doc_, sel_});
  doc_ = std::move(redo_.back().doc);
  sel_ = redo_.back().sel;
  redo_.pop_back();
  last_coalesce_.clear();
  changed();
  if (!node(sel_)) sel_.clear();
  return true;
}

bool UiDesigner::add_child(const UiPath& parent, const std::string& type, int index) {
  if (std::find_if(ui_node_types().begin(), ui_node_types().end(), [&](const char* t) { return type == t; }) == ui_node_types().end()) return false;
  if (!node(parent)) return false;
  push_undo("");
  json::Value n = json::Value::object();
  n.set("type", type);
  std::set<std::string> names;
  collect_names(*doc_.find("root"), &names);
  std::string nm = type;
  for (int i = 1; names.count(nm); ++i) nm = type + "_" + std::to_string(i);
  n.set("name", nm);
  if (type == "label") n.set("text", "Label");
  else if (type == "button") n.set("text", "Button");
  else if (type == "toggle") n.set("text", "Toggle");
  else if (type == "slider") n.set("value", 0.5);
  else if (type == "text_field") n.set("placeholder", "Type here");
  else if (type == "scroll_view") n.set("height", 120);
  else if (type == "list") {
    json::Value items = json::Value::array();
    items.push("Item 1");
    items.push("Item 2");
    n.set("items", items);
    n.set("height", 96);
  } else if (type == "image") {
    n.set("width", 64);
    n.set("height", 64);
    n.set("color", "#3a4260");
  }
  json::Value* ch = children_of(node(parent), true);
  auto& a = ch->as_array();
  const size_t at = index < 0 || size_t(index) > a.size() ? a.size() : size_t(index);
  a.insert(a.begin() + long(at), std::move(n));
  sel_ = parent;
  sel_.push_back(uint32_t(at));
  changed();
  return true;
}

bool UiDesigner::remove(const UiPath& p) {
  if (p.empty() || !node(p)) return false;
  push_undo("");
  UiPath parent(p.begin(), p.end() - 1);
  auto& a = children_of(node(parent), false)->as_array();
  a.erase(a.begin() + long(p.back()));
  if (a.empty()) {
    auto& o = node(parent)->as_object();
    o.erase(std::remove_if(o.begin(), o.end(), [](const auto& kv) { return kv.first == "children"; }), o.end());
  }
  sel_ = parent;
  changed();
  return true;
}

bool UiDesigner::duplicate(const UiPath& p) {
  if (p.empty() || !node(p)) return false;
  push_undo("");
  UiPath parent(p.begin(), p.end() - 1);
  json::Value copy = *node(p);
  // names stay unique: "play" -> "play_1"
  std::set<std::string> names;
  collect_names(*doc_.find("root"), &names);
  std::function<void(json::Value&)> rename = [&](json::Value& n) {
    if (!n.is_object()) return;
    for (auto& [k, v] : n.as_object()) {
      if (k == "name" && v.is_string()) {
        std::string base = v.as_string(), nm = base;
        for (int i = 1; names.count(nm); ++i) nm = base + "_" + std::to_string(i);
        names.insert(nm);
        v = json::Value(nm);
      } else if (k == "children" && v.is_array()) {
        for (auto& c : v.as_array()) rename(c);
      }
    }
  };
  rename(copy);
  auto& a = children_of(node(parent), false)->as_array();
  a.insert(a.begin() + long(p.back()) + 1, std::move(copy));
  sel_ = parent;
  sel_.push_back(p.back() + 1);
  changed();
  return true;
}

bool UiDesigner::move(const UiPath& p, int delta) {
  if (p.empty() || !node(p)) return false;
  UiPath parent(p.begin(), p.end() - 1);
  auto& a = children_of(node(parent), false)->as_array();
  const long to = long(p.back()) + delta;
  if (to < 0 || to >= long(a.size()) || delta == 0) return false;
  push_undo("");
  std::swap(a[p.back()], a[size_t(to)]);
  sel_ = parent;
  sel_.push_back(uint32_t(to));
  changed();
  return true;
}

bool UiDesigner::reparent(const UiPath& p, const UiPath& new_parent, int index) {
  if (p.empty() || !node(p) || !node(new_parent)) return false;
  if (new_parent.size() >= p.size() && std::equal(p.begin(), p.end(), new_parent.begin())) return false;   // into itself / its own subtree
  push_undo("");
  UiPath old_parent(p.begin(), p.end() - 1);
  json::Value moved = *node(p);
  UiPath np = new_parent;
  // removing p shifts later siblings of p (and everything below them) down by one
  if (np.size() >= p.size() && std::equal(p.begin(), p.end() - 1, np.begin()) && np[p.size() - 1] > p.back()) --np[p.size() - 1];
  auto& oa = children_of(node(old_parent), false)->as_array();
  oa.erase(oa.begin() + long(p.back()));
  if (oa.empty()) {
    auto& o = node(old_parent)->as_object();
    o.erase(std::remove_if(o.begin(), o.end(), [](const auto& kv) { return kv.first == "children"; }), o.end());
  }
  auto& na = children_of(node(np), true)->as_array();
  size_t at = index < 0 || size_t(index) > na.size() ? na.size() : size_t(index);
  na.insert(na.begin() + long(at), std::move(moved));
  sel_ = np;
  sel_.push_back(uint32_t(at));
  changed();
  return true;
}

bool UiDesigner::wrap_in_panel(const UiPath& p) {
  if (!node(p)) return false;
  push_undo("");
  json::Value inner = *node(p);
  json::Value wrapper = json::Value::object();
  wrapper.set("type", "panel");
  wrapper.set("layout", "column");
  json::Value kids = json::Value::array();
  kids.push(std::move(inner));
  wrapper.set("children", std::move(kids));
  *node(p) = std::move(wrapper);
  sel_ = p;
  changed();
  return true;
}

bool UiDesigner::set_prop(const UiPath& p, const std::string& key, json::Value v) {
  json::Value* n = node(p);
  if (!n || key == "children" || key.empty()) return false;
  if (const json::Value* old = n->find(key); old && old->dump(0) == v.dump(0)) return true;   // unchanged
  std::string path_key = key + "@";
  for (uint32_t i : p) path_key += std::to_string(i) + ".";
  push_undo(path_key);
  n->set(key, std::move(v));
  changed();
  return true;
}

bool UiDesigner::clear_prop(const UiPath& p, const std::string& key) {
  json::Value* n = node(p);
  if (!n || !n->find(key)) return false;
  push_undo("");
  auto& o = n->as_object();
  o.erase(std::remove_if(o.begin(), o.end(), [&](const auto& kv) { return kv.first == key; }), o.end());
  changed();
  return true;
}

bool UiDesigner::set_theme_prop(const std::string& key, json::Value v) {
  push_undo("theme:" + key);
  json::Value* t = const_cast<json::Value*>(doc_.find("theme"));
  if (!t || !t->is_object()) { doc_.set("theme", json::Value::object()); t = const_cast<json::Value*>(doc_.find("theme")); }
  t->set(key, std::move(v));
  changed();
  return true;
}

void UiDesigner::rebuild() {
  if (!env.regular) env.regular = theme.font;
  if (!env.bold) env.bold = theme.bold;
  auto nc = std::make_unique<ui::Context>(theme);
  ui::UiDocument d;
  std::string err;
  if (!ui::apply_ui_theme(*nc, doc_, env, &err) || !ui::build_ui(*nc, 0, doc_, env, &d, &err)) {
    error_ = err;   // keep showing the last good preview
    if (!ctx_) { ctx_ = std::make_unique<ui::Context>(theme); }
    return;
  }
  error_.clear();
  warnings_ = d.warnings;
  ctx_ = std::move(nc);
  pdoc_ = std::move(d);
}

void UiDesigner::build_frame(uint32_t w, uint32_t h, float scale, float dt, ui::UiFrame* frame) {
  scale_ = std::max(scale, 0.1f);
  ctx_->update(dt);
  ctx_->tree.layout(float(w) / scale_, float(h) / scale_);
  ui::build_draw(ctx_->tree, atlas, scale_, frame);
}

bool UiDesigner::preview_rect(const UiPath& p, ui::Rect* out) const {
  for (const auto& [id, src] : pdoc_.source)
    if (src == p && ctx_->tree.valid(id)) { *out = ctx_->tree[id].rect; return true; }
  return false;
}

UiPath UiDesigner::pick(float lx, float ly, bool* found) const {
  UiPath best;
  float best_area = 1e30f;
  bool any = false;
  for (const auto& [id, src] : pdoc_.source) {
    if (!ctx_->tree.valid(id)) continue;
    // hidden nodes (or nodes inside hidden ones) cannot be picked
    bool shown = true;
    for (ui::NodeId n = id; n != ui::kNoNode; n = ctx_->tree[n].parent) shown &= ctx_->tree[n].visible;
    if (!shown) continue;
    const ui::Rect& r = ctx_->tree[id].rect;
    if (!r.contains(lx, ly)) continue;
    const float area = r.w * r.h;
    if (!any || src.size() > best.size() || (src.size() == best.size() && area < best_area)) { best = src; best_area = area; any = true; }
  }
  if (found) *found = any;
  return best;
}

}  // namespace ignis::editor
