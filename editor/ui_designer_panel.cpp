// The editor's "UI Designer": outline, property inspector and viewport preview of a .ui file, over editor/ui_designer.h (the model).
// The viewport shows the real UI renderer's output (the host draws EditorUi::designer_frame() into the viewport texture); picking and outlines are
// drawn here with ImGui.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include "editor_ui.h"

namespace ignis::editor {
namespace fs = std::filesystem;
namespace {

bool applies(const UiKeyDef& k, const std::string& type) {
  const std::string t = k.types;
  if (t == "*") return true;
  size_t pos = 0;
  while (pos <= t.size()) {
    size_t e = t.find(',', pos);
    if (e == std::string::npos) e = t.size();
    if (t.compare(pos, e - pos, type) == 0 && e - pos == type.size()) return true;
    pos = e + 1;
  }
  return false;
}

int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// Reads a colour value ("#rrggbb[aa]" or [r, g, b, a]) into 4 floats.
bool read_color(const json::Value* v, float out[4]) {
  if (!v) return false;
  if (v->is_array() && (v->as_array().size() == 3 || v->as_array().size() == 4)) {
    out[3] = 1.f;
    for (size_t i = 0; i < v->as_array().size(); ++i) if (v->as_array()[i].is_number()) out[i] = float(v->as_array()[i].as_number());
    return true;
  }
  if (v->is_string()) {
    const std::string& s = v->as_string();
    if (s.size() < 2 || s[0] != '#') return false;
    std::vector<int> d;
    for (size_t i = 1; i < s.size(); ++i) { const int h = hexv(s[i]); if (h < 0) return false; d.push_back(h); }
    float ch[4] = {0, 0, 0, 1};
    if (d.size() == 3 || d.size() == 4) for (size_t i = 0; i < d.size(); ++i) ch[i] = float(d[i] * 17) / 255.f;
    else if (d.size() == 6 || d.size() == 8) for (size_t i = 0; i < d.size() / 2; ++i) ch[i] = float(d[2 * i] * 16 + d[2 * i + 1]) / 255.f;
    else return false;
    std::memcpy(out, ch, sizeof ch);
    return true;
  }
  return false;
}

json::Value color_value(const float c[4]) {
  json::Value a = json::Value::array();
  for (int i = 0; i < 4; ++i) a.push(json::Value(std::round(double(c[i]) * 1000.0) / 1000.0));
  return a;
}

json::Value floats_value(const float* f, int n) {
  json::Value a = json::Value::array();
  for (int i = 0; i < n; ++i) a.push(json::Value(std::round(double(f[i]) * 1000.0) / 1000.0));
  return a;
}

// numbers / arrays of 2 or 4 (insets accept 1 number or [x, y])
void read_floats(const json::Value* v, const float def[4], int n, float* out) {
  for (int i = 0; i < n; ++i) out[i] = def[i];
  if (!v) return;
  if (v->is_number()) { for (int i = 0; i < n; ++i) out[i] = float(v->as_number()); return; }
  if (v->is_array()) {
    const auto& a = v->as_array();
    if (n == 4 && a.size() == 2 && a[0].is_number() && a[1].is_number()) {
      out[0] = out[2] = float(a[0].as_number());
      out[1] = out[3] = float(a[1].as_number());
      return;
    }
    for (int i = 0; i < n && size_t(i) < a.size(); ++i) if (a[size_t(i)].is_number()) out[i] = float(a[size_t(i)].as_number());
  }
}

}  // namespace

void EditorUi::designer_ensure_fonts() {
  if (designer_fonts_tried_) return;
  designer_fonts_tried_ = true;
  std::vector<std::string> dirs = {"samples/assets/fonts"};
#ifdef IGNIS_SAMPLE_ASSETS
  dirs.push_back(std::string(IGNIS_SAMPLE_ASSETS) + "/fonts");
#endif
  std::string err;
  for (const std::string& d : dirs) {
    auto regular = ui::Font::from_file(d + "/DejaVuSans.ttf", &err);
    if (!regular) continue;
    auto bold = ui::Font::from_file(d + "/DejaVuSans-Bold.ttf", &err);
    uid_->theme = ui::Theme::dark(regular, bold ? bold : regular);
    uid_->env.regular = regular;
    uid_->env.bold = bold ? bold : regular;
    uid_->rebuild();
    return;
  }
  designer_msg_ = "no UI font found (samples/assets/fonts/DejaVuSans.ttf): the preview cannot draw text";
}

bool EditorUi::open_ui_file(const std::string& path) {
  designer_ensure_fonts();
  std::string err;
  if (!uid_->load(path, &err)) { error("ui: " + err); return false; }
  designer_on_ = true;
  focus_panel_ = "UI Designer";
  log("opened " + path + " in the UI designer");
  return true;
}

void EditorUi::select_ui_node(const std::string& name) {
  const ui::NodeId id = uid_->preview_doc().find(name);
  if (id == ui::kNoNode) return;
  const auto it = uid_->preview_doc().source.find(id);
  if (it != uid_->preview_doc().source.end()) uid_->select(it->second);
}

// ---- viewport: build the frame, outlines, click to select ------------------------------------------------------------------------------
void EditorUi::designer_viewport(const ImVec2& origin, const ImVec2& size) {
  ImGuiIO& io = ImGui::GetIO();
  designer_ensure_fonts();
  const float fb = io.DisplayFramebufferScale.x;
  const float zoom = std::clamp(designer_zoom_, 0.25f, 4.f);
  uid_->build_frame(vp_px_w_, vp_px_h_, zoom * fb, last_dt_, &dframe_);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  auto to_screen = [&](const ui::Rect& r) { return std::pair<ImVec2, ImVec2>(ImVec2(origin.x + r.x * zoom, origin.y + r.y * zoom), ImVec2(origin.x + (r.x + r.w) * zoom, origin.y + (r.y + r.h) * zoom)); };
  const bool over = vp_hovered_ && ImGui::IsWindowHovered();
  bool found = false;
  UiPath hover;
  if (over) hover = uid_->pick((io.MousePos.x - origin.x) / zoom, (io.MousePos.y - origin.y) / zoom, &found);
  ui::Rect r;
  if (found && uid_->preview_rect(hover, &r) && hover != uid_->selection()) {
    auto [a, b] = to_screen(r);
    dl->AddRect(a, b, overlay_color(0.9f, 0.9f, 1.f, 0.45f), 0.f, 0, 1.f);
  }
  if (!uid_->selection().empty() || uid_->node({})) {
    if (uid_->preview_rect(uid_->selection(), &r)) {
      auto [a, b] = to_screen(r);
      dl->AddRect(a, b, overlay_color(1.f, 0.75f, 0.2f, 1.f), 0.f, 0, 2.f);
      dl->AddText(ImVec2(a.x + 2, std::max(a.y - 16.f, origin.y + 2)), overlay_color(1.f, 0.85f, 0.4f, 1.f), uid_->label_of(uid_->selection()).c_str());
    }
  }
  if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    if (found) uid_->select(hover);
  }
  char t[160];
  std::snprintf(t, sizeof t, "UI preview  %.0f%%  (%.0f x %.0f logical)   click a node to select it", zoom * 100.f, size.x / zoom, size.y / zoom);
  dl->AddText(ImVec2(origin.x + 8, origin.y + 6), overlay_color(1, 1, 1, 0.7f), t);
  if (!uid_->last_error().empty()) dl->AddText(ImVec2(origin.x + 8, origin.y + 24), overlay_color(1.f, 0.4f, 0.35f, 1.f), uid_->last_error().c_str());
}

// ---- outline ------------------------------------------------------------------------------------------------------------------------------
namespace {
struct NodeDrag { uint32_t n; uint32_t p[15]; };
}  // namespace

void EditorUi::designer_outline(const UiPath& p) {
  UiDesigner& d = *uid_;
  const size_t kids = d.child_count(p);
  ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_DefaultOpen;
  if (kids == 0) fl |= ImGuiTreeNodeFlags_Leaf;
  if (d.selection() == p) fl |= ImGuiTreeNodeFlags_Selected;
  std::string id = "n";
  for (uint32_t i : p) id += "." + std::to_string(i);
  ImGui::PushID(id.c_str());
  const bool open = ImGui::TreeNodeEx("##node", fl, "%s", d.label_of(p).c_str());
  if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) d.select(p);
  if (ImGui::BeginPopupContextItem("ctx")) {
    d.select(p);
    if (ImGui::BeginMenu("Add child")) {
      for (const char* t : ui_node_types()) if (ImGui::MenuItem(t)) { d.add_child(p, t); }
      ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Duplicate", nullptr, false, !p.empty())) d.duplicate(p);
    if (ImGui::MenuItem("Wrap in panel")) d.wrap_in_panel(p);
    if (ImGui::MenuItem("Move up", nullptr, false, !p.empty())) d.move(p, -1);
    if (ImGui::MenuItem("Move down", nullptr, false, !p.empty())) d.move(p, +1);
    ImGui::Separator();
    if (ImGui::MenuItem("Delete", "Del", false, !p.empty())) d.remove(p);
    ImGui::EndPopup();
  }
  if (!p.empty() && ImGui::BeginDragDropSource()) {
    NodeDrag nd{};
    nd.n = uint32_t(std::min<size_t>(p.size(), 15));
    for (uint32_t i = 0; i < nd.n; ++i) nd.p[i] = p[i];
    ImGui::SetDragDropPayload("UI_NODE", &nd, sizeof nd);
    ImGui::TextUnformatted(d.label_of(p).c_str());
    ImGui::EndDragDropSource();
  }
  if (ImGui::BeginDragDropTarget()) {
    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("UI_NODE")) {
      const NodeDrag* nd = static_cast<const NodeDrag*>(pl->Data);
      d.reparent(UiPath(nd->p, nd->p + nd->n), p);
    }
    ImGui::EndDragDropTarget();
  }
  if (open) {
    for (size_t i = 0; i < kids; ++i) {
      UiPath c = p;
      c.push_back(uint32_t(i));
      designer_outline(c);
    }
    ImGui::TreePop();
  }
  ImGui::PopID();
}

// ---- properties ---------------------------------------------------------------------------------------------------------------------------
void EditorUi::designer_prop_row(const UiPath& p, const UiKeyDef& k) {
  UiDesigner& d = *uid_;
  const json::Value* n = d.node(p);
  const json::Value* cur = n ? n->find(k.key) : nullptr;
  ImGui::PushID(k.key);
  ImGui::AlignTextToFramePadding();
  if (cur) ImGui::TextUnformatted(k.key);
  else ImGui::TextDisabled("%s", k.key);
  ImGui::SameLine(150.f);
  ImGui::SetNextItemWidth(-28.f);
  using K = UiKeyKind;
  switch (k.kind) {
    case K::Text: {
      char buf[256];
      std::snprintf(buf, sizeof buf, "%s", cur && cur->is_string() ? cur->as_string().c_str() : "");
      if (ImGui::InputText("##v", buf, sizeof buf)) {
        if (buf[0] == 0 && std::strcmp(k.key, "text") != 0) d.clear_prop(p, k.key);
        else d.set_prop(p, k.key, json::Value(std::string(buf)));
      }
      break;
    }
    case K::Bool: {
      bool b = cur && cur->is_bool() ? cur->as_bool() : k.def[0] != 0.f;
      if (ImGui::Checkbox("##v", &b)) d.set_prop(p, k.key, json::Value(b));
      break;
    }
    case K::Float: {
      float f = cur && cur->is_number() ? float(cur->as_number()) : k.def[0];
      if (ImGui::DragFloat("##v", &f, 0.1f)) d.set_prop(p, k.key, json::Value(std::round(double(f) * 1000.0) / 1000.0));
      break;
    }
    case K::Int: {
      int i = cur && cur->is_number() ? int(cur->as_number()) : int(k.def[0]);
      if (ImGui::DragInt("##v", &i, 0.2f)) d.set_prop(p, k.key, json::Value(i));
      break;
    }
    case K::Size: {
      int mode = 0;   // fill, fit, px, %
      float v = 0.f;
      if (cur && cur->is_number()) { mode = 2; v = float(cur->as_number()); }
      else if (cur && cur->is_string()) {
        const std::string& s = cur->as_string();
        if (s == "fit" || s == "auto") mode = 1;
        else if (!s.empty() && s.back() == '%') { mode = 3; v = std::strtof(s.c_str(), nullptr); }
      }
      bool ch = false;
      ImGui::SetNextItemWidth(70.f);
      ch |= ImGui::Combo("##m", &mode, "fill\0fit\0px\0%\0");
      if (mode >= 2) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-28.f);
        ch |= ImGui::DragFloat("##n", &v, 0.5f);
      }
      if (ch) {
        if (mode == 0) d.set_prop(p, k.key, json::Value("fill"));
        else if (mode == 1) d.set_prop(p, k.key, json::Value("fit"));
        else if (mode == 2) d.set_prop(p, k.key, json::Value(std::round(double(v) * 100.0) / 100.0));
        else { char b[32]; std::snprintf(b, sizeof b, "%g%%", double(v)); d.set_prop(p, k.key, json::Value(std::string(b))); }
      }
      break;
    }
    case K::Color: {
      float c[4] = {k.def[0], k.def[1], k.def[2], k.def[3]};
      read_color(cur, c);
      if (ImGui::ColorEdit4("##v", c, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf)) d.set_prop(p, k.key, color_value(c));
      break;
    }
    case K::Enum: {
      int idx = int(k.def[0]);
      if (cur && cur->is_string())
        for (size_t i = 0; i < k.options.size(); ++i) if (cur->as_string() == k.options[i]) idx = int(i);
      if (ImGui::BeginCombo("##v", k.options[size_t(std::clamp(idx, 0, int(k.options.size()) - 1))])) {
        for (size_t i = 0; i < k.options.size(); ++i)
          if (ImGui::Selectable(k.options[i], int(i) == idx)) d.set_prop(p, k.key, json::Value(k.options[i]));
        ImGui::EndCombo();
      }
      break;
    }
    case K::Float2: {
      float f[2];
      read_floats(cur, k.def, 2, f);
      if (ImGui::DragFloat2("##v", f, 0.01f)) d.set_prop(p, k.key, floats_value(f, 2));
      break;
    }
    case K::Float4: {
      float f[4];
      read_floats(cur, k.def, 4, f);
      if (ImGui::DragFloat4("##v", f, 0.1f)) d.set_prop(p, k.key, floats_value(f, 4));
      break;
    }
  }
  if (cur) {
    ImGui::SameLine();
    if (ImGui::SmallButton("x")) d.clear_prop(p, k.key);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Remove the key (back to the default)");
  }
  ImGui::PopID();
}

void EditorUi::designer_properties() {
  UiDesigner& d = *uid_;
  const UiPath p = d.selection();
  const json::Value* n = d.node(p);
  if (!n) { ImGui::TextDisabled("Select a node in the outline or the viewport."); return; }
  const std::string type = d.type_of(p);
  // type
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("type");
  ImGui::SameLine(150.f);
  ImGui::SetNextItemWidth(-28.f);
  if (ImGui::BeginCombo("##type", type.c_str())) {
    for (const char* t : ui_node_types()) if (ImGui::Selectable(t, type == t)) d.set_prop(p, "type", json::Value(t));
    ImGui::EndCombo();
  }
  if (type == "list") {   // items: one per line
    std::string text;
    if (const auto* it = n->find("items"); it && it->is_array())
      for (const auto& v : it->as_array()) if (v.is_string()) text += v.as_string() + "\n";
    static std::string edit_buf;
    static UiPath edit_for;
    if (edit_for != p || edit_buf.empty()) { edit_buf = text; edit_for = p; }
    edit_buf.resize(std::max<size_t>(edit_buf.size() + 256, 512));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("items");
    ImGui::SameLine(150.f);
    if (ImGui::InputTextMultiline("##items", edit_buf.data(), edit_buf.size(), ImVec2(-28.f, 60.f))) {
      json::Value arr = json::Value::array();
      std::string s(edit_buf.c_str()), line;
      for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == '\n') { if (!line.empty()) arr.push(json::Value(line)); line.clear(); }
        else line += s[i];
      }
      d.set_prop(p, "items", arr);
    }
    edit_buf.resize(std::strlen(edit_buf.c_str()));
  }
  std::string group;
  bool open = false;
  for (const UiKeyDef& k : ui_key_defs()) {
    if (!applies(k, type)) continue;
    if (group != k.group) {
      group = k.group;
      open = ImGui::CollapsingHeader(k.group, group == "Node" || group == "Layout" ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    }
    if (open) designer_prop_row(p, k);
  }
}

void EditorUi::ui_designer_panel() {
  if (!ImGui::Begin(panel_id("UI Designer").c_str())) { ImGui::End(); return; }
  designer_ensure_fonts();
  UiDesigner& d = *uid_;
  if (ImGui::Button("New")) { d.new_document(); designer_on_ = true; }
  ImGui::SameLine();
  if (ImGui::Button("Open...")) dialog_.open(FileDialog::Mode::Open, "Open .ui file", files_.dir(), {".ui"}, "", [this](const std::string& path) { open_ui_file(path); });
  ImGui::SameLine();
  ImGui::BeginDisabled(d.path().empty());
  if (ImGui::Button("Save")) { std::string e; if (!d.save({}, &e)) error("ui: " + e); else log("saved " + d.path()); }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Save as...")) dialog_.open(FileDialog::Mode::Save, "Save .ui file", files_.dir(), {".ui"}, d.path().empty() ? "screen.ui" : fs::path(d.path()).filename().string(),
                                                 [this](const std::string& path) { std::string e; if (!uid_->save(path, &e)) error("ui: " + e); else log("saved " + path); });
  ImGui::SameLine();
  ImGui::BeginDisabled(!d.can_undo());
  if (ImGui::Button("Undo")) d.undo();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::BeginDisabled(!d.can_redo());
  if (ImGui::Button("Redo")) d.redo();
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::Checkbox("Preview in viewport", &designer_on_);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90.f);
  ImGui::SliderFloat("zoom", &designer_zoom_, 0.5f, 3.f, "%.2f");
  ImGui::TextDisabled("%s%s", d.path().empty() ? "(unsaved)" : d.path().c_str(), d.dirty() ? " *" : "");
  if (!d.last_error().empty()) ImGui::TextColored(ImVec4(1.f, 0.45f, 0.4f, 1.f), "%s", d.last_error().c_str());
  else if (!d.warnings().empty()) ImGui::TextColored(ImVec4(1.f, 0.8f, 0.4f, 1.f), "%zu warning(s): %s", d.warnings().size(), d.warnings()[0].c_str());
  if (!designer_msg_.empty()) ImGui::TextColored(ImVec4(1.f, 0.8f, 0.4f, 1.f), "%s", designer_msg_.c_str());

  const float w = ImGui::GetContentRegionAvail().x;
  ImGui::BeginChild("outline", ImVec2(w * 0.32f, 0), ImGuiChildFlags_Borders);
  designer_outline({});
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_Delete) && !d.selection().empty()) d.remove(d.selection());
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z)) d.undo();
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y)) d.redo();
  }
  ImGui::EndChild();
  ImGui::SameLine();
  ImGui::BeginChild("props", ImVec2(0, 0), ImGuiChildFlags_Borders);
  designer_properties();
  if (ImGui::CollapsingHeader("Document theme")) {
    const json::Value* th = d.doc().find("theme");
    const json::Value* pr = th ? th->find("preset") : nullptr;
    int preset = pr && pr->is_string() && pr->as_string() == "light" ? 1 : 0;
    ImGui::SetNextItemWidth(120.f);
    if (ImGui::Combo("preset", &preset, "dark\0light\0")) d.set_theme_prop("preset", json::Value(preset ? "light" : "dark"));
    for (const char* key : {"accent", "panel", "control", "text", "window"}) {
      float c[4] = {0.3f, 0.5f, 0.9f, 1.f};
      const bool has = th && th->find(key);
      if (has) read_color(th->find(key), c);
      else if (std::strcmp(key, "accent") != 0) { const ui::Theme& t = d.theme; const ui::Color& tc = !std::strcmp(key, "panel") ? t.panel : !std::strcmp(key, "control") ? t.control : !std::strcmp(key, "text") ? t.text : t.window; c[0] = tc.r; c[1] = tc.g; c[2] = tc.b; c[3] = tc.a; }
      ImGui::SetNextItemWidth(200.f);
      if (ImGui::ColorEdit4(key, c, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar)) d.set_theme_prop(key, color_value(c));
    }
  }
  ImGui::EndChild();
  ImGui::End();
}

}  // namespace ignis::editor
