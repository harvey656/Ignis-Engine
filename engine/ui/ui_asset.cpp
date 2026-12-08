#include "ui/ui_asset.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

namespace ignis::ui {
namespace {

struct Fail { std::string msg; };
[[noreturn]] void fail(const std::string& m) { throw Fail{m}; }

float num(const json::Value& v, const char* what) {
  if (!v.is_number()) fail(std::string(what) + ": expected a number");
  return float(v.as_number());
}

void floats(const json::Value& v, const char* what, float* out, size_t n) {
  if (v.is_number()) { for (size_t i = 0; i < n; ++i) out[i] = float(v.as_number()); return; }
  if (!v.is_array() || v.as_array().size() != n) fail(std::string(what) + ": expected a number or an array of " + std::to_string(n));
  for (size_t i = 0; i < n; ++i) out[i] = num(v.as_array()[i], what);
}

// margin / padding: one number, [horizontal, vertical] or [left, top, right, bottom]
void insets(const json::Value& v, const char* what, float* out) {
  if (v.is_array() && v.as_array().size() == 2) {
    out[0] = out[2] = num(v.as_array()[0], what);
    out[1] = out[3] = num(v.as_array()[1], what);
    return;
  }
  floats(v, what, out, 4);
}

int hexv(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

Color color(const json::Value& v, const char* what) {
  Color c;
  if (v.is_string()) {
    const std::string& s = v.as_string();
    if (s.empty() || s[0] != '#' || (s.size() != 7 && s.size() != 9 && s.size() != 4 && s.size() != 5)) fail(std::string(what) + ": colour must be #rgb, #rgba, #rrggbb or #rrggbbaa");
    std::vector<int> d;
    for (size_t i = 1; i < s.size(); ++i) {
      const int h = hexv(s[i]);
      if (h < 0) fail(std::string(what) + ": bad hex digit in colour");
      d.push_back(h);
    }
    float ch[4] = {0, 0, 0, 1};
    if (s.size() <= 5)
      for (size_t i = 0; i < d.size(); ++i) ch[i] = float(d[i] * 17) / 255.f;
    else
      for (size_t i = 0; i < d.size() / 2; ++i) ch[i] = float(d[2 * i] * 16 + d[2 * i + 1]) / 255.f;
    c = {ch[0], ch[1], ch[2], ch[3]};
    return c;
  }
  if (!v.is_array() || (v.as_array().size() != 3 && v.as_array().size() != 4)) fail(std::string(what) + ": colour must be \"#rrggbb[aa]\" or [r, g, b, a]");
  float f[4] = {0, 0, 0, 1};
  for (size_t i = 0; i < v.as_array().size(); ++i) f[i] = num(v.as_array()[i], what);
  return {f[0], f[1], f[2], f[3]};
}

Size size(const json::Value& v, const char* what) {
  if (v.is_number()) return Size::px(float(v.as_number()));
  if (v.is_string()) {
    const std::string& s = v.as_string();
    if (s == "fill") return Size::fill();
    if (s == "fit" || s == "auto") return Size::fit();
    if (!s.empty() && s.back() == '%') {
      char* end = nullptr;
      const double p = std::strtod(s.c_str(), &end);
      if (end == s.c_str() + s.size() - 1) return Size::percent(float(p / 100.0));
    }
  }
  fail(std::string(what) + ": expected pixels, \"fill\", \"fit\" or \"NN%\"");
}

template <class E>
E enum_of(const json::Value& v, const char* what, std::initializer_list<std::pair<const char*, E>> table) {
  if (v.is_string())
    for (auto& [name, e] : table)
      if (v.as_string() == name) return e;
  std::string opts;
  for (auto& [name, e] : table) { if (!opts.empty()) opts += "|"; opts += name; (void)e; }
  fail(std::string(what) + ": expected one of " + opts);
}

const std::set<std::string>& known_keys() {
  static const std::set<std::string> k = {
      "type", "name", "children", "visible", "enabled", "width", "height", "anchor_min", "anchor_max", "pivot", "offset", "margin", "padding", "min_size",
      "max_size", "grow", "align_self", "layout", "spacing", "justify", "align", "wrap", "reverse", "columns", "cell_height", "color", "border_color",
      "border", "radius", "opacity", "clip", "pointer", "image", "tint", "image_mode", "slice", "uv_rect", "text", "text_size", "text_color", "text_align",
      "text_valign", "bold", "line_spacing", "letter_spacing", "text_wrap", "max_lines", "checked", "value", "min", "max", "step", "placeholder",
      "max_chars", "items", "selected", "focusable", "font"};
  return k;
}

struct Builder {
  Context& ctx;
  const UiAssetEnv& env;
  UiDocument& doc;
  std::string path;
  std::vector<uint32_t> idx;   // child indices of the node being built (see UiDocument::source)

  void warn(const std::string& m) { doc.warnings.push_back(path + ": " + m); }

  NodeId text_node(NodeId id) {
    if (const Widget* w = ctx.widget(id)) {
      switch (w->kind) {
        case WidgetKind::Button: case WidgetKind::ListItem: return w->part[0];
        case WidgetKind::Toggle: return w->part[2];
        default: return kNoNode;
      }
    }
    return id;
  }

  NodeId build(NodeId parent, const json::Value& j, const std::string& where) {
    if (!j.is_object()) fail(where + ": a node must be an object");
    const std::string saved = path;
    path = where;
    std::string type = "panel";
    if (const auto* t = j.find("type")) {
      if (!t->is_string()) fail(where + ": type must be a string");
      type = t->as_string();
    }
    auto get = [&](const char* k) { return j.find(k); };
    const std::string text = get("text") && get("text")->is_string() ? get("text")->as_string() : std::string();
    const bool bold = get("bold") && get("bold")->is_bool() && get("bold")->as_bool();
    NodeId id = kNoNode;
    if (type == "panel") {
      LayoutKind lk = LayoutKind::Column;
      if (const auto* l = get("layout")) lk = enum_of<LayoutKind>(*l, "layout", {{"free", LayoutKind::Free}, {"row", LayoutKind::Row}, {"column", LayoutKind::Column}, {"grid", LayoutKind::Grid}});
      id = ctx.panel(parent, lk);
    } else if (type == "label") {
      id = ctx.label(parent, text, bold);
    } else if (type == "button") {
      id = ctx.button(parent, text);
    } else if (type == "toggle") {
      id = ctx.toggle(parent, text, get("checked") && get("checked")->is_bool() && get("checked")->as_bool());
    } else if (type == "slider") {
      id = ctx.slider(parent, get("value") ? num(*get("value"), "value") : 0.f, get("min") ? num(*get("min"), "min") : 0.f, get("max") ? num(*get("max"), "max") : 1.f,
                      get("step") ? num(*get("step"), "step") : 0.f);
    } else if (type == "text_field") {
      id = ctx.text_field(parent, text, get("placeholder") && get("placeholder")->is_string() ? get("placeholder")->as_string() : std::string());
    } else if (type == "scroll_view") {
      id = ctx.scroll_view(parent);
    } else if (type == "list") {
      id = ctx.list(parent);
    } else if (type == "image") {
      id = ctx.tree.add(parent, "image");
    } else {
      fail(where + ": unknown node type \"" + type + "\"");
    }
    if (doc.root == kNoNode) doc.root = id;   // so a failure further down can remove the partial tree
    doc.source[id] = idx;
    Node& n = ctx.tree[id];
    if (const auto* v = get("name")) {
      if (!v->is_string()) fail(where + ": name must be a string");
      n.name = v->as_string();
      doc.names.emplace(n.name, id);
    }
    for (const auto& [k, v] : j.as_object())
      if (!known_keys().count(k)) warn("unknown key \"" + k + "\"");

    // ---- placement ----
    if (const auto* v = get("width")) n.width = size(*v, "width");
    if (const auto* v = get("height")) n.height = size(*v, "height");
    if (const auto* v = get("anchor_min")) floats(*v, "anchor_min", n.anchor_min, 2);
    if (const auto* v = get("anchor_max")) floats(*v, "anchor_max", n.anchor_max, 2);
    if (const auto* v = get("pivot")) floats(*v, "pivot", n.pivot, 2);
    if (const auto* v = get("offset")) floats(*v, "offset", n.offset, 2);
    if (const auto* v = get("margin")) insets(*v, "margin", n.margin);
    if (const auto* v = get("padding")) insets(*v, "padding", n.padding);
    if (const auto* v = get("min_size")) floats(*v, "min_size", n.min_size, 2);
    if (const auto* v = get("max_size")) floats(*v, "max_size", n.max_size, 2);
    if (const auto* v = get("grow")) n.grow = num(*v, "grow");
    if (const auto* v = get("align_self")) n.self_align = int8_t(enum_of<int>(*v, "align_self", {{"start", 0}, {"center", 1}, {"end", 2}}));
    if (type != "panel")
      if (const auto* v = get("layout")) n.layout = enum_of<LayoutKind>(*v, "layout", {{"free", LayoutKind::Free}, {"row", LayoutKind::Row}, {"column", LayoutKind::Column}, {"grid", LayoutKind::Grid}});
    if (const auto* v = get("spacing")) n.spacing = num(*v, "spacing");
    if (const auto* v = get("justify"))
      n.justify = enum_of<Justify>(*v, "justify", {{"start", Justify::Start}, {"center", Justify::Center}, {"end", Justify::End}, {"space_between", Justify::SpaceBetween}, {"space_around", Justify::SpaceAround}});
    if (const auto* v = get("align")) n.align = enum_of<CrossAlign>(*v, "align", {{"start", CrossAlign::Start}, {"center", CrossAlign::Center}, {"end", CrossAlign::End}});
    if (const auto* v = get("wrap")) n.wrap = v->as_bool();
    if (const auto* v = get("reverse")) n.reverse = v->as_bool();
    if (const auto* v = get("columns")) n.columns = uint32_t(std::max(num(*v, "columns"), 1.f));
    if (const auto* v = get("cell_height")) n.cell_height = num(*v, "cell_height");
    if (const auto* v = get("visible")) n.visible = v->as_bool();
    // ---- look ----
    if (const auto* v = get("color")) n.color = color(*v, "color");
    if (const auto* v = get("border_color")) n.border_color = color(*v, "border_color");
    if (const auto* v = get("border")) n.border = num(*v, "border");
    if (const auto* v = get("radius")) n.radius = num(*v, "radius");
    if (const auto* v = get("opacity")) n.opacity = num(*v, "opacity");
    if (const auto* v = get("clip")) n.clip = v->as_bool();
    if (const auto* v = get("pointer")) n.pointer = enum_of<Pointer>(*v, "pointer", {{"auto", Pointer::Auto}, {"block", Pointer::Block}, {"pass", Pointer::Pass}});
    if (const auto* v = get("tint")) n.tint = color(*v, "tint");
    if (const auto* v = get("image_mode")) n.image_mode = enum_of<ImageMode>(*v, "image_mode", {{"stretch", ImageMode::Stretch}, {"slice", ImageMode::Slice}, {"fit", ImageMode::Fit}, {"cover", ImageMode::Cover}});
    if (const auto* v = get("slice")) insets(*v, "slice", n.slice);
    if (const auto* v = get("uv_rect")) floats(*v, "uv_rect", n.uv_rect, 4);
    if (const auto* v = get("image")) {
      if (!v->is_string()) fail(where + ": image must be a path");
      n.image = v->as_string();
      if (env.load_image) {
        uint32_t tex = kNoTexture;
        float w = 0, h = 0;
        if (env.load_image(n.image, &tex, &w, &h)) { n.texture = tex; n.image_size[0] = w; n.image_size[1] = h; }
        else warn("cannot load image \"" + n.image + "\"");
      } else {
        warn("no image loader: \"" + n.image + "\" stays untextured");
      }
    }
    // ---- text (the label of a button / toggle / list item, or the node itself) ----
    NodeId tn = text_node(id);
    const bool has_text_keys = get("text_size") || get("text_color") || get("text_align") || get("text_valign") || get("line_spacing") || get("letter_spacing") ||
                               get("text_wrap") || get("max_lines") || get("font") || (get("bold") && type != "label");
    if (type == "image" || type == "panel") {
      if (!text.empty()) { n.text = text; n.text_style.font = ctx.theme.font; n.text_style.size = ctx.theme.font_size; n.text_color = ctx.theme.text; }
      tn = id;
    }
    if (has_text_keys && tn != kNoNode && ctx.tree.valid(tn)) {
      Node& t = ctx.tree[tn];
      if (const auto* v = get("font")) {
        std::shared_ptr<Font> f = env.load_font && v->is_string() ? env.load_font(v->as_string()) : nullptr;
        if (f) t.text_style.font = f; else warn("cannot load font");
      } else if (bold && ctx.theme.bold) {
        t.text_style.font = ctx.theme.bold;
      }
      if (!t.text_style.font) t.text_style.font = ctx.theme.font;
      if (const auto* v = get("text_size")) t.text_style.size = num(*v, "text_size");
      if (const auto* v = get("text_color")) t.text_color = color(*v, "text_color");
      auto al = [&](const json::Value& x, const char* w) { return enum_of<Align>(x, w, {{"start", Align::Start}, {"center", Align::Center}, {"end", Align::End}}); };
      if (const auto* v = get("text_align")) t.text_style.h_align = al(*v, "text_align");
      if (const auto* v = get("text_valign")) t.text_style.v_align = al(*v, "text_valign");
      if (const auto* v = get("line_spacing")) t.text_style.line_spacing = num(*v, "line_spacing");
      if (const auto* v = get("letter_spacing")) t.text_style.letter_spacing = num(*v, "letter_spacing");
      if (const auto* v = get("text_wrap")) t.text_style.wrap = v->as_bool();
      if (const auto* v = get("max_lines")) t.text_style.max_lines = uint32_t(std::max(num(*v, "max_lines"), 0.f));
    }
    // ---- widget state ----
    if (Widget* w = ctx.widget(id)) {
      if (const auto* v = get("enabled")) ctx.set_enabled(id, v->as_bool());
      if (const auto* v = get("focusable")) w->focusable = v->as_bool();
      if (const auto* v = get("max_chars")) w->max_chars = uint32_t(std::max(num(*v, "max_chars"), 0.f));
      if (w->kind == WidgetKind::List || w->kind == WidgetKind::Scroll) {
        // children go into the content column
      }
    }
    if (type == "list") {
      if (const auto* v = get("items")) {
        if (!v->is_array()) fail(where + ": items must be an array of strings");
        for (const auto& it : v->as_array()) {
          if (!it.is_string()) fail(where + ": items must be strings");
          ctx.list_add(id, it.as_string());
        }
      }
      if (const auto* v = get("selected")) ctx.select(id, int(num(*v, "selected")));
    }
    // ---- children ----
    if (const auto* ch = get("children")) {
      if (!ch->is_array()) fail(where + ": children must be an array");
      const Widget* w = ctx.widget(id);
      const NodeId into = (w && (w->kind == WidgetKind::Scroll)) ? ctx.content_of(id) : id;
      size_t i = 0;
      for (const auto& c : ch->as_array()) {
        std::string nm;
        if (c.is_object())
          if (const auto* cn = c.find("name"); cn && cn->is_string()) nm = cn->as_string();
        idx.push_back(uint32_t(i));
        build(into, c, where + "/" + (nm.empty() ? std::to_string(i) : nm));
        idx.pop_back();
        ++i;
      }
    }
    path = saved;
    return id;
  }
};

}  // namespace

bool apply_ui_theme(Context& ctx, const json::Value& docj, const UiAssetEnv& env, std::string* err) {
  try {
    const json::Value* t = docj.is_object() ? docj.find("theme") : nullptr;
    if (!t) return true;
    if (!t->is_object()) fail("theme: expected an object");
    Theme th = ctx.theme;
    std::shared_ptr<Font> reg = env.regular ? env.regular : ctx.theme.font, bold = env.bold ? env.bold : ctx.theme.bold;
    if (const auto* f = t->find("fonts")) {
      if (!env.load_font) fail("theme.fonts: this host cannot load fonts");
      if (const auto* r = f->find("regular")) { auto fn = env.load_font(r->as_string()); if (!fn) fail("theme.fonts.regular: cannot load"); reg = fn; }
      if (const auto* b = f->find("bold")) { auto fn = env.load_font(b->as_string()); if (!fn) fail("theme.fonts.bold: cannot load"); bold = fn; }
    }
    if (const auto* p = t->find("preset")) {
      const std::string s = p->as_string();
      if (s == "dark") th = Theme::dark(reg, bold);
      else if (s == "light") th = Theme::light_theme(reg, bold);
      else fail("theme.preset: expected dark or light");
    } else {
      th.font = reg;
      th.bold = bold ? bold : reg;
    }
    if (const auto* v = t->find("font_size")) th.font_size = num(*v, "theme.font_size");
    if (const auto* v = t->find("control_height")) th.control_height = num(*v, "theme.control_height");
    if (const auto* v = t->find("spacing")) th.spacing = num(*v, "theme.spacing");
    if (const auto* v = t->find("radius")) th.radius = num(*v, "theme.radius");
    struct P { const char* k; Color Theme::*m; };
    static const P pal[] = {{"window", &Theme::window}, {"panel", &Theme::panel}, {"control", &Theme::control}, {"border", &Theme::border}, {"accent", &Theme::accent},
                            {"accent_text", &Theme::accent_text}, {"text", &Theme::text}, {"text_dim", &Theme::text_dim}, {"focus", &Theme::focus}};
    for (const P& p : pal)
      if (const auto* v = t->find(p.k)) th.*(p.m) = color(*v, p.k);
    th.rebuild();
    ctx.set_theme(th);
    return true;
  } catch (const Fail& f) {
    if (err) *err = f.msg;
  } catch (const json::ParseError& e) {
    if (err) *err = e.what();
  }
  return false;
}

bool build_ui(Context& ctx, NodeId parent, const json::Value& docj, const UiAssetEnv& env, UiDocument* out, std::string* err) {
  UiDocument local;
  UiDocument& d = out ? *out : local;
  d = UiDocument{};
  try {
    if (!docj.is_object()) fail("the .ui file must be a JSON object");
    const json::Value* root = docj.find("root");
    if (!root) fail("missing \"root\"");
    for (const auto& [k, v] : docj.as_object()) {
      (void)v;
      if (k != "root" && k != "theme" && k != "version") d.warnings.push_back("unknown top-level key \"" + k + "\"");
    }
    Builder b{ctx, env, d, "root"};
    b.build(parent, *root, "root");
    return true;
  } catch (const Fail& f) {
    if (err) *err = f.msg;
  } catch (const json::ParseError& e) {
    if (err) *err = e.what();
  }
  if (d.root != kNoNode && ctx.tree.valid(d.root)) ctx.remove(d.root);
  d.root = kNoNode;
  return false;
}

bool load_ui_text(Context& ctx, NodeId parent, const std::string& text, const UiAssetEnv& env, UiDocument* out, std::string* err, bool with_theme) {
  try {
    json::Value j = json::Value::parse(text);
    if (with_theme && !apply_ui_theme(ctx, j, env, err)) return false;
    return build_ui(ctx, parent, j, env, out, err);
  } catch (const json::ParseError& e) {
    if (err) *err = std::string("json: ") + e.what();
    return false;
  }
}

bool load_ui_file(Context& ctx, NodeId parent, const std::string& path, const UiAssetEnv& env, UiDocument* out, std::string* err, bool with_theme) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (err) *err = "cannot open " + path;
    return false;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  return load_ui_text(ctx, parent, ss.str(), env, out, err, with_theme);
}

UiState capture_ui_state(const Context& ctx, const UiDocument& doc) {
  UiState st;
  for (const auto& [name, id] : doc.names) {
    const Widget* w = ctx.widget(id);
    if (!w) continue;
    UiState::Item it;
    it.value = w->value;
    it.checked = w->checked;
    it.text = w->text;
    it.selected = w->selected;
    it.scroll = w->scroll_target;
    st.by_name[name] = it;
  }
  return st;
}

void restore_ui_state(Context& ctx, const UiDocument& doc, const UiState& st) {
  for (const auto& [name, it] : st.by_name) {
    const NodeId id = doc.find(name);
    const Widget* w = id == kNoNode ? nullptr : ctx.widget(id);
    if (!w) continue;
    switch (w->kind) {
      case WidgetKind::Toggle: ctx.set_checked(id, it.checked); break;
      case WidgetKind::Slider: ctx.set_value(id, it.value); break;
      case WidgetKind::TextField: ctx.set_text(id, it.text); break;
      case WidgetKind::List: ctx.select(id, it.selected); ctx.scroll_to(id, it.scroll, false); break;
      case WidgetKind::Scroll: ctx.scroll_to(id, it.scroll, false); break;
      default: break;
    }
  }
}

}  // namespace ignis::ui
