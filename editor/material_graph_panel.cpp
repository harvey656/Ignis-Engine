// The editor's "Material Graph" panel (docs/MATERIALS.md#editor): a node canvas for the graphs of Document::material_graph_files().
// Nodes, pins and links are drawn with ImGui draw lists; every edit recompiles the graph on the CPU at once (errors appear on their nodes)
// and hands it to the document when the edit settles, so the renderers rebuild their pipelines and the viewport shows the result.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>

#include "editor_icons.h"
#include "editor_ui.h"
#include "imgui.h"
#include "theme.h"

namespace ignis::editor {

namespace fs = std::filesystem;
namespace mg = ::ignis::matgraph;

struct EditorUi::GraphEditor {
  int index = -1;                  // into doc.material_graph_files()
  mg::Graph g;                     // the working copy
  mg::Compiled compiled;           // of `g`, for the diagnostics
  std::vector<mg::Graph> undo, redo;
  std::vector<uint32_t> selection;
  ImVec2 pan{40.f, 40.f};
  float zoom = 1.f;
  bool frame_next = true;          // fit the view to the nodes on the next draw (a graph was just shown)
  bool pending = false;            // edited since the document last got it
  double last_edit = 0.0;
  bool moving = false, moved = false;
  bool linking = false;            // dragging a new link
  uint32_t link_node = 0;
  uint32_t link_pin = 0;
  bool link_from_output = true;
  ImVec2 menu_at{};                // canvas position of the add-node menu
  char search[64] = {};
  std::string status;              // last message (refused link, saved, ...)
  uint64_t project_seen = ~0ull;   // world_epoch the editor last synced with
  bool is_selected(uint32_t id) const { return std::find(selection.begin(), selection.end(), id) != selection.end(); }
};

EditorUi::GraphEditor& EditorUi::graph_editor() {
  if (!graph_ed_) graph_ed_ = std::make_shared<GraphEditor>();
  GraphEditor& e = *graph_ed_;
  const auto& files = doc_.material_graph_files();
  if (e.project_seen != doc_.world_epoch() || e.index >= int(files.size())) {   // another project: start over
    e.project_seen = doc_.world_epoch();
    e.index = -1;
    e.undo.clear(); e.redo.clear(); e.selection.clear();
    e.pending = false;
  }
  if (e.index < 0 && !files.empty()) {
    e.index = 0;
    e.frame_next = true;
    e.g = files[0].graph;
    e.compiled = mg::compile(e.g);
  }
  return e;
}

namespace {

uint32_t width_of(mg::Type t) { return t == mg::Type::Any ? 4u : uint32_t(t); }

ImU32 category_color(const std::string& c) {
  if (c == "Output") return theme::col(0.55f, 0.22f, 0.22f);
  if (c == "Inputs") return theme::col(0.20f, 0.36f, 0.52f);
  if (c == "Constants") return theme::col(0.30f, 0.30f, 0.34f);
  if (c == "Parameters") return theme::col(0.22f, 0.45f, 0.30f);
  if (c == "Math") return theme::col(0.40f, 0.30f, 0.52f);
  if (c == "Vector") return theme::col(0.50f, 0.38f, 0.18f);
  return theme::col(0.20f, 0.42f, 0.44f);
}

ImU32 type_color(mg::Type t) {
  switch (t) {
    case mg::Type::Float: return theme::col(0.62f, 0.62f, 0.62f);
    case mg::Type::Float2: return theme::col(0.45f, 0.80f, 0.45f);
    case mg::Type::Float3: return theme::col(0.95f, 0.80f, 0.30f);
    case mg::Type::Float4: return theme::col(0.90f, 0.45f, 0.85f);
    default: return theme::col(0.55f, 0.70f, 0.95f);
  }
}

// Node geometry in canvas units (zoom 1).
constexpr float kNodeW = 170.f, kTitleH = 24.f, kRowH = 20.f, kPinR = 5.f;
float node_h(const mg::NodeDef& d) { return kTitleH + kRowH * float(std::max<size_t>(std::max(d.inputs.size(), d.outputs.size()), 1)) + 8.f; }

std::string value_text(const std::array<float, 4>& v, uint32_t n) {
  char b[64];
  if (n <= 1) std::snprintf(b, sizeof b, "%.2f", v[0]);
  else if (n == 2) std::snprintf(b, sizeof b, "%.2f, %.2f", v[0], v[1]);
  else std::snprintf(b, sizeof b, "%.2f, %.2f, %.2f", v[0], v[1], v[2]);
  return b;
}

}  // namespace

// ---- edits: every change goes through begin_change() (history) and changed() (recompile, hand to the document later) ----------------
namespace {
void begin_change(EditorUi::GraphEditor& e) {
  e.undo.push_back(e.g);
  if (e.undo.size() > 200) e.undo.erase(e.undo.begin());
  e.redo.clear();
}
void changed(EditorUi::GraphEditor& e) {
  e.compiled = mg::compile(e.g);
  e.pending = true;
  e.last_edit = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0;
}
}  // namespace

void EditorUi::graph_undo() {
  GraphEditor& e = graph_editor();
  if (e.undo.empty()) return;
  e.redo.push_back(e.g);
  e.g = e.undo.back();
  e.undo.pop_back();
  changed(e);
  e.last_edit = -1.0;   // hand it over at once
}

void EditorUi::graph_redo() {
  GraphEditor& e = graph_editor();
  if (e.redo.empty()) return;
  e.undo.push_back(e.g);
  e.g = e.redo.back();
  e.redo.pop_back();
  changed(e);
  e.last_edit = -1.0;
}

std::string EditorUi::material_graph_demo(uint32_t material, bool broken) {
  GraphEditor& e = graph_editor();
  // what New does
  const fs::path base = doc_.project_path().empty() ? fs::current_path() : fs::path(doc_.project_path()).parent_path();
  const uint32_t gi = doc_.add_material_graph((base / "materials" / "demo.igmat").generic_string(), mg::default_graph());
  e.index = int(gi);
  e.g = doc_.material_graph_files()[gi].graph;
  e.undo.clear(); e.redo.clear();
  e.frame_next = true;
  // what the canvas does: add nodes from the menu, drag links between pins, edit values
  const uint32_t out = e.g.output_node();
  begin_change(e);
  const uint32_t noise = e.g.add("Noise", -330, 0), lerp = e.g.add("Lerp", -150, 0);
  const uint32_t a = e.g.add("VectorParameter", -330, 140), b = e.g.add("Color", -330, 260);
  e.g.prop(a, "Name")->s = "Tint";
  e.g.prop(a, "Value")->v = {0.9f, 0.2f, 0.1f, 1.f};
  e.g.prop(b, "Value")->v = {0.1f, 0.3f, 0.9f, 1.f};
  bool ok = e.g.connect(noise, 0, lerp, uint32_t(e.g.input_index(*e.g.find(lerp), "Alpha")));
  ok &= e.g.connect(a, 0, lerp, 0);
  ok &= e.g.connect(b, 0, lerp, 1);
  ok &= e.g.connect(lerp, 0, out, uint32_t(e.g.input_index(*e.g.find(out), "BaseColor")));
  const bool cycle_refused = !e.g.connect(lerp, 0, noise, 0);   // Lerp -> Noise.Position would close a loop (Noise feeds Lerp)
  if (broken) {   // two components into a three-component pin: an error on the Cross node
    const uint32_t uv = e.g.add("TexCoord", -520, 380), cross = e.g.add("Cross", -330, 380);
    e.g.connect(uv, 0, cross, 0);
    e.g.connect(cross, 0, out, uint32_t(e.g.input_index(*e.g.find(out), "Normal")));
  }
  changed(e);
  doc_.set_material_graph(gi, e.g);
  e.pending = false;
  const uint32_t mat = material != ~0u ? material : selected_material();
  bool assigned = false;
  if (mat < doc_.assets.materials.size()) {
    MaterialLook look = look_of(doc_.assets.materials[mat]);
    look.graph = int32_t(gi);
    assigned = doc_.set_material_look(mat, look);
  }
  std::string r = "material-graph: graph " + std::to_string(gi) + " nodes=" + std::to_string(e.g.nodes.size()) + " links=" + (ok ? "ok" : "failed") +
                  " cycle_refused=" + (cycle_refused ? "1" : "0") + " compiled=" + (e.compiled.ok ? "ok" : "errors") +
                  " params=" + std::to_string(e.compiled.params.size()) + " errors=" + std::to_string(e.compiled.errors.size());
  for (const mg::Diagnostic& d : e.compiled.errors) {
    const mg::Node* n = e.g.find(d.node);
    r += "\n  error on " + (n ? n->type + " " + std::to_string(n->id) : std::string("graph")) + ": " + d.message;
  }
  r += "\nmaterial-graph: material " + std::to_string(mat) + (assigned ? " uses it" : " not assigned");
  return r;
}

void EditorUi::material_graph_panel() {
  graph_focused_ = false;
  if (!ImGui::Begin(panel_id("Material Graph").c_str())) { ImGui::End(); return; }
  GraphEditor& e = graph_editor();
  const auto& files = doc_.material_graph_files();
  const fs::path base = doc_.project_path().empty() ? fs::current_path() : fs::path(doc_.project_path()).parent_path();

  // ---- toolbar: which graph, new / open / save, assignment ----
  auto label_of = [&](size_t i) {
    std::string n = fs::path(files[i].path).stem().string();
    if (files[i].modified || (int(i) == e.index && e.pending)) n += " *";
    return n + "##g" + std::to_string(i);
  };
  auto switch_to = [&](int i) {
    e.index = i;
    e.g = files[size_t(i)].graph;
    e.compiled = mg::compile(e.g);
    e.undo.clear(); e.redo.clear(); e.selection.clear();
    e.pending = false;
    e.frame_next = true;
  };
  ImGui::SetNextItemWidth(180.f * ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi);
  if (ImGui::BeginCombo("##graph", e.index >= 0 ? label_of(size_t(e.index)).c_str() : "(no graph)")) {
    for (size_t i = 0; i < files.size(); ++i)
      if (ImGui::Selectable(label_of(i).c_str(), int(i) == e.index) && int(i) != e.index) {
        if (e.pending && e.index >= 0) doc_.set_material_graph(uint32_t(e.index), e.g);
        switch_to(int(i));
      }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (theme::icon_button(ICON_FILE_PLUS, "New material graph (saved in materials/ next to the project)")) {
    int n = 1;
    std::string p;
    do { p = (base / "materials" / ("material" + std::to_string(n++) + ".igmat")).generic_string(); } while (fs::exists(p) || std::any_of(files.begin(), files.end(), [&](const auto& f) { return f.path == p; }));
    if (e.pending && e.index >= 0) doc_.set_material_graph(uint32_t(e.index), e.g);
    switch_to(int(doc_.add_material_graph(p, mg::default_graph())));
  }
  ImGui::SameLine();
  if (theme::icon_button(ICON_FOLDER_OPEN, "Open a .igmat file")) {
    dialog_.open(FileDialog::Mode::Open, "Open Material Graph", base, {".igmat"}, "", [this](const std::string& p) {
      uint32_t i = 0;
      std::string err;
      GraphEditor& ge = graph_editor();
      if (!doc_.open_material_graph(p, &i, &err)) { error("Cannot open " + p + ": " + err); return; }
      if (ge.pending && ge.index >= 0) doc_.set_material_graph(uint32_t(ge.index), ge.g);
      ge.index = int(i);
      ge.g = doc_.material_graph_files()[i].graph;
      ge.compiled = mg::compile(ge.g);
      ge.undo.clear(); ge.redo.clear(); ge.selection.clear();
      ge.pending = false;
      ge.frame_next = true;
    });
  }
  const bool have = e.index >= 0 && e.index < int(files.size());
  ImGui::SameLine();
  ImGui::BeginDisabled(!have);
  if (theme::icon_button(ICON_SAVE, "Save this graph (Save Project also saves every changed graph)")) {
    if (e.pending) { doc_.set_material_graph(uint32_t(e.index), e.g); e.pending = false; }
    std::string err;
    if (!doc_.save_material_graph(uint32_t(e.index), "", &err)) error("Cannot save the material graph: " + err);
    else e.status = "Saved " + files[size_t(e.index)].path;
  }
  ImGui::SameLine();
  if (ImGui::Button("Save As")) {
    if (e.pending) { doc_.set_material_graph(uint32_t(e.index), e.g); e.pending = false; }
    const uint32_t gi = uint32_t(e.index);
    dialog_.open(FileDialog::Mode::Save, "Save Material Graph As", base / "materials", {".igmat"}, fs::path(files[gi].path).filename().string(), [this, gi](const std::string& p) {
      std::string err;
      if (!doc_.save_material_graph(gi, p, &err)) error("Cannot save the material graph: " + err);
    });
  }
  ImGui::SameLine();
  // assignment: the material the Materials panel shows, or the selection's
  const uint32_t mcount = uint32_t(doc_.assets.materials.size());
  if (material_sel_ >= mcount) material_sel_ = 0;
  ImGui::SetNextItemWidth(130.f * ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi);
  if (ImGui::BeginCombo("##mat", mcount ? ("Material " + std::to_string(material_sel_)).c_str() : "(none)")) {
    for (uint32_t i = 0; i < mcount; ++i) {
      const int gr = doc_.assets.materials[i].graph;
      std::string l = "Material " + std::to_string(i);
      if (gr >= 0 && size_t(gr) < files.size()) l += "  (" + fs::path(files[size_t(gr)].path).stem().string() + ")";
      if (ImGui::Selectable((l + "##m" + std::to_string(i)).c_str(), i == material_sel_)) material_sel_ = i;
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (mcount) {
    MaterialLook look = look_of(doc_.assets.materials[material_sel_]);
    const bool uses = have && look.graph == e.index;
    if (ImGui::Button(uses ? "Unassign" : "Assign")) {
      if (e.pending && have) { doc_.set_material_graph(uint32_t(e.index), e.g); e.pending = false; }
      look.graph = uses ? -1 : (have ? e.index : -1);
      doc_.set_material_look(material_sel_, look);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip(uses ? "Material %u draws without this graph" : "Material %u draws with this graph (undoable)", material_sel_);
    ImGui::SameLine();
    if (ImGui::Button("Pick")) { const uint32_t m = selected_material(); if (m != ~0u) material_sel_ = m; }
  }
  ImGui::EndDisabled();
  if (have) {
    ImGui::SameLine();
    if (e.compiled.ok) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.f), "%s Compiled  (%zu parameters)", ICON_CIRCLE_CHECK, e.compiled.params.size());
    else ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.35f, 1.f), "%s %zu error%s", ICON_TRIANGLE_ALERT, e.compiled.errors.size(), e.compiled.errors.size() == 1 ? "" : "s");
  }
  if (!have) {
    ImGui::Separator();
    ImGui::TextDisabled("No material graph yet. Create one with the + button or open a .igmat file.");
    ImGui::End();
    return;
  }

  // ---- body: canvas | details ----
  const float scale = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;
  const float details_w = 270.f * scale;
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  ImGui::BeginChild("##canvas", ImVec2(std::max(100.f, avail.x - details_w - ImGui::GetStyle().ItemSpacing.x), avail.y), true,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
  graph_focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 c0 = ImGui::GetCursorScreenPos(), csz = ImGui::GetContentRegionAvail();
  ImGui::InvisibleButton("##surface", ImVec2(std::max(csz.x, 1.f), std::max(csz.y, 1.f)),
                         ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
  const bool hovered = ImGui::IsItemHovered();
  const ImGuiIO& io = ImGui::GetIO();
  const float z = e.zoom * scale;
  const ImVec2 origin(c0.x + e.pan.x, c0.y + e.pan.y);
  auto to_screen = [&](float x, float y) { return ImVec2(origin.x + x * z, origin.y + y * z); };
  auto to_canvas = [&](ImVec2 p) { return ImVec2((p.x - origin.x) / z, (p.y - origin.y) / z); };
  dl->PushClipRect(c0, ImVec2(c0.x + csz.x, c0.y + csz.y), true);
  // grid
  const float step = 32.f * z;
  for (float x = std::fmod(e.pan.x, step); x < csz.x; x += step) dl->AddLine(ImVec2(c0.x + x, c0.y), ImVec2(c0.x + x, c0.y + csz.y), theme::col(1, 1, 1, 0.035f));
  for (float y = std::fmod(e.pan.y, step); y < csz.y; y += step) dl->AddLine(ImVec2(c0.x, c0.y + y), ImVec2(c0.x + csz.x, c0.y + y), theme::col(1, 1, 1, 0.035f));

  // errors per node
  std::map<uint32_t, std::string> node_err;
  for (const mg::Diagnostic& d : e.compiled.errors) { std::string& s = node_err[d.node]; s += (s.empty() ? "" : "\n") + d.message; }
  std::map<uint32_t, std::string> node_warn;
  for (const mg::Diagnostic& d : e.compiled.warnings) { std::string& s = node_warn[d.node]; s += (s.empty() ? "" : "\n") + d.message; }

  auto in_pin = [&](const mg::Node& n, size_t i) { return to_screen(n.x, n.y + kTitleH + kRowH * (float(i) + 0.5f)); };
  auto out_pin = [&](const mg::Node& n, size_t i) { return to_screen(n.x + kNodeW, n.y + kTitleH + kRowH * (float(i) + 0.5f)); };
  auto link_curve = [&](ImVec2 a, ImVec2 b, ImU32 col) {
    const float dx = std::max(std::fabs(b.x - a.x) * 0.5f, 30.f * z);
    dl->AddBezierCubic(a, ImVec2(a.x + dx, a.y), ImVec2(b.x - dx, b.y), b, col, 2.2f * std::max(z, 0.6f));
  };
  // hit tests
  const float pin_hit = std::max(kPinR * z * 1.8f, 6.f);
  struct PinHit { uint32_t node = 0; uint32_t pin = 0; bool output = false; };
  auto pin_at = [&](ImVec2 p) {
    PinHit h;
    float best = pin_hit * pin_hit;
    for (const mg::Node& n : e.g.nodes) {
      const mg::NodeDef* d = mg::find_def(n.type);
      if (!d) continue;
      for (size_t i = 0; i < d->inputs.size(); ++i) {
        const ImVec2 q = in_pin(n, i);
        const float dd = (q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y);
        if (dd < best) { best = dd; h = {n.id, uint32_t(i), false}; }
      }
      for (size_t i = 0; i < d->outputs.size(); ++i) {
        const ImVec2 q = out_pin(n, i);
        const float dd = (q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y);
        if (dd < best) { best = dd; h = {n.id, uint32_t(i), true}; }
      }
    }
    return h;
  };
  auto node_at = [&](ImVec2 p) -> uint32_t {
    for (size_t k = e.g.nodes.size(); k-- > 0;) {
      const mg::Node& n = e.g.nodes[k];
      const mg::NodeDef* d = mg::find_def(n.type);
      if (!d) continue;
      const ImVec2 a = to_screen(n.x, n.y), b = to_screen(n.x + kNodeW, n.y + node_h(*d));
      if (p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y) return n.id;
    }
    return 0;
  };

  // ---- mouse ----
  if (hovered && io.MouseWheel != 0.f) {   // zoom about the cursor
    const ImVec2 before = to_canvas(io.MousePos);
    e.zoom = std::clamp(e.zoom * std::pow(1.15f, io.MouseWheel), 0.3f, 2.5f);
    const float nz = e.zoom * scale;
    e.pan = ImVec2(io.MousePos.x - c0.x - before.x * nz, io.MousePos.y - c0.y - before.y * nz);
  }
  if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.f) || ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.f))) {
    e.pan.x += io.MouseDelta.x; e.pan.y += io.MouseDelta.y;
  }
  if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
    const PinHit ph = pin_at(io.MousePos);
    if (ph.node) {
      mg::Node* n = e.g.find(ph.node);
      if (!ph.output && n && n->inputs[ph.pin].linked()) {   // pick up an existing link by its input end
        e.linking = true; e.link_from_output = true;
        e.link_node = n->inputs[ph.pin].node; e.link_pin = n->inputs[ph.pin].pin;
        begin_change(e);
        e.g.disconnect(ph.node, ph.pin);
        changed(e);
      } else {
        e.linking = true; e.link_from_output = ph.output; e.link_node = ph.node; e.link_pin = ph.pin;
      }
    } else if (const uint32_t id = node_at(io.MousePos)) {
      if (io.KeyCtrl) {
        if (e.is_selected(id)) e.selection.erase(std::find(e.selection.begin(), e.selection.end(), id));
        else e.selection.push_back(id);
      } else if (!e.is_selected(id)) {
        e.selection = {id};
      }
      e.moving = true; e.moved = false;
      // bring to the front (drawn last)
      auto it = std::find_if(e.g.nodes.begin(), e.g.nodes.end(), [&](const mg::Node& n) { return n.id == id; });
      if (it != e.g.nodes.end()) std::rotate(it, it + 1, e.g.nodes.end());
    } else {
      e.selection.clear();
    }
  }
  if (e.moving) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f) {
        if (!e.moved) { begin_change(e); e.moved = true; }
        for (uint32_t id : e.selection)
          if (mg::Node* n = e.g.find(id)) { n->x += io.MouseDelta.x / z; n->y += io.MouseDelta.y / z; }
      }
    } else {
      e.moving = false;
      if (e.moved) { for (uint32_t id : e.selection) if (mg::Node* n = e.g.find(id)) { n->x = std::round(n->x / 8.f) * 8.f; n->y = std::round(n->y / 8.f) * 8.f; } changed(e); }
    }
  }
  if (e.linking) {
    const mg::Node* n = e.g.find(e.link_node);
    if (n) {
      const ImVec2 a = e.link_from_output ? out_pin(*n, e.link_pin) : io.MousePos, b = e.link_from_output ? io.MousePos : in_pin(*n, e.link_pin);
      link_curve(a, b, theme::accent(0.9f));
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      e.linking = false;
      const PinHit ph = pin_at(io.MousePos);
      if (ph.node && ph.output != e.link_from_output && ph.node != e.link_node) {
        const uint32_t from = e.link_from_output ? e.link_node : ph.node, fpin = e.link_from_output ? e.link_pin : ph.pin;
        const uint32_t to = e.link_from_output ? ph.node : e.link_node, tpin = e.link_from_output ? ph.pin : e.link_pin;
        mg::Graph before = e.g;
        if (e.g.connect(from, fpin, to, tpin)) { e.undo.push_back(std::move(before)); e.redo.clear(); changed(e); e.status.clear(); }
        else e.status = "That link would make a loop.";
      }
    }
  }
  // context menu: add a node (empty canvas) or act on one
  static uint32_t menu_node = 0;
  if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).x * ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).x +
                                                                         ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).y * ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).y < 16.f) {
    menu_node = node_at(io.MousePos);
    e.menu_at = to_canvas(io.MousePos);
    e.search[0] = 0;
    if (menu_node && !e.is_selected(menu_node)) e.selection = {menu_node};
    ImGui::OpenPopup(menu_node ? "##node_menu" : "##add_menu");
  }
  auto delete_selection = [&] {
    if (e.selection.empty()) return;
    begin_change(e);
    for (uint32_t id : e.selection) {
      const mg::Node* n = e.g.find(id);
      if (n && n->type == "Output" && e.g.output_node() == id) { e.status = "The Output node stays."; continue; }
      e.g.remove(id);
    }
    e.selection.clear();
    changed(e);
  };
  auto duplicate_selection = [&] {
    if (e.selection.empty()) return;
    begin_change(e);
    std::vector<uint32_t> fresh;
    for (uint32_t id : e.selection) {
      const mg::Node* n = e.g.find(id);
      if (!n || n->type == "Output") continue;
      mg::Node copy = *n;
      copy.id = e.g.next_id++;
      copy.x += 24.f; copy.y += 24.f;
      for (mg::Input& in : copy.inputs) in.node = 0;   // links stay with the original
      e.g.nodes.push_back(std::move(copy));
      fresh.push_back(e.g.nodes.back().id);
    }
    e.selection = fresh;
    changed(e);
  };
  if (ImGui::BeginPopup("##add_menu")) {
    ImGui::SetNextItemWidth(200.f * scale);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::InputTextWithHint("##search", "Search nodes", e.search, sizeof e.search);
    const std::string q = e.search;
    auto matches = [&](const mg::NodeDef& d) {
      if (q.empty()) return true;
      std::string a = d.type, b = q;
      for (char& c : a) c = char(std::tolower(static_cast<unsigned char>(c)));
      for (char& c : b) c = char(std::tolower(static_cast<unsigned char>(c)));
      return a.find(b) != std::string::npos;
    };
    auto add = [&](const mg::NodeDef& d) {
      begin_change(e);
      const uint32_t id = e.g.add(d.type, std::round(e.menu_at.x), std::round(e.menu_at.y));
      e.selection = {id};
      changed(e);
      ImGui::CloseCurrentPopup();
    };
    std::string cat;
    bool open = false;
    for (const mg::NodeDef& d : mg::node_library()) {
      if (!matches(d)) continue;
      if (!q.empty()) {   // a flat list while searching
        if (ImGui::Selectable(d.type)) add(d);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", d.help);
        continue;
      }
      if (d.category != cat) {
        if (open) ImGui::EndMenu();
        cat = d.category;
        open = ImGui::BeginMenu(d.category);
      }
      if (open) {
        if (ImGui::MenuItem(d.type)) add(d);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", d.help);
      }
    }
    if (open) ImGui::EndMenu();
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("##node_menu")) {
    if (ImGui::MenuItem("Duplicate")) duplicate_selection();
    if (ImGui::MenuItem("Disconnect inputs")) {
      begin_change(e);
      for (uint32_t id : e.selection) if (mg::Node* n = e.g.find(id)) for (mg::Input& in : n->inputs) in.node = 0;
      changed(e);
    }
    if (ImGui::MenuItem("Delete")) delete_selection();
    ImGui::EndPopup();
  }
  if (graph_focused_ && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) delete_selection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicate_selection();
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) e.frame_next = true;
  }
  if (e.frame_next && !e.g.nodes.empty() && csz.x > 50.f && csz.y > 50.f) {   // fit every node in view
    e.frame_next = false;
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (const mg::Node& n : e.g.nodes) {
      const mg::NodeDef* d = mg::find_def(n.type);
      x0 = std::min(x0, n.x); y0 = std::min(y0, n.y); x1 = std::max(x1, n.x + kNodeW); y1 = std::max(y1, n.y + (d ? node_h(*d) : 60.f));
    }
    e.zoom = std::clamp(std::min(csz.x / ((x1 - x0 + 60.f) * scale), csz.y / ((y1 - y0 + 90.f) * scale)), 0.6f, 1.2f);   // never so small the text goes
    const float nz = e.zoom * scale;
    e.pan = ImVec2(csz.x * 0.5f - (x0 + x1) * 0.5f * nz, csz.y * 0.5f - (y0 + y1) * 0.5f * nz);
  }

  // ---- draw: links, then nodes ----
  for (const mg::Node& n : e.g.nodes) {
    const mg::NodeDef* d = mg::find_def(n.type);
    if (!d) continue;
    for (size_t i = 0; i < n.inputs.size() && i < d->inputs.size(); ++i) {
      if (!n.inputs[i].linked()) continue;
      const mg::Node* src = e.g.find(n.inputs[i].node);
      const mg::NodeDef* sd = src ? mg::find_def(src->type) : nullptr;
      if (!src || !sd || n.inputs[i].pin >= sd->outputs.size()) continue;
      link_curve(out_pin(*src, n.inputs[i].pin), in_pin(n, i), type_color(sd->outputs[n.inputs[i].pin].type));
    }
  }
  const float fs = ImGui::GetFontSize() * e.zoom;
  const bool text = fs >= 6.f;
  uint32_t hover_node = 0;
  for (const mg::Node& n : e.g.nodes) {
    const mg::NodeDef* d = mg::find_def(n.type);
    if (!d) continue;
    const ImVec2 a = to_screen(n.x, n.y), b = to_screen(n.x + kNodeW, n.y + node_h(*d));
    const bool err = node_err.count(n.id) > 0, warn = node_warn.count(n.id) > 0, sel = e.is_selected(n.id);
    const float r = 6.f * z;
    dl->AddRectFilled(ImVec2(a.x + 3 * z, a.y + 4 * z), ImVec2(b.x + 3 * z, b.y + 4 * z), theme::col(0, 0, 0, 0.35f), r);
    dl->AddRectFilled(a, b, theme::col(0.13f, 0.135f, 0.15f, 0.97f), r);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + kTitleH * z), category_color(d->category), r, ImDrawFlags_RoundCornersTop);
    const ImU32 edge = err ? theme::col(0.95f, 0.30f, 0.25f) : sel ? theme::accent() : warn ? theme::col(0.95f, 0.75f, 0.25f) : theme::col(0.3f, 0.3f, 0.33f);
    dl->AddRect(a, b, edge, r, 0, err || sel ? 2.f : 1.f);
    if (text) {
      std::string title = n.type;
      if (n.type == "ScalarParameter" || n.type == "VectorParameter" || n.type == "TextureSample")
        if (const int pi = e.g.prop_index(n, "Name"); pi >= 0) title += ": " + n.props[size_t(pi)].s;
      if (err) title = std::string(ICON_TRIANGLE_ALERT " ") + title;
      dl->AddText(nullptr, fs, ImVec2(a.x + 8 * z, a.y + (kTitleH * z - fs) * 0.5f), theme::col(0.95f, 0.95f, 0.95f), title.c_str());
    }
    for (size_t i = 0; i < d->inputs.size(); ++i) {
      const ImVec2 p = in_pin(n, i);
      const bool linked = i < n.inputs.size() && n.inputs[i].linked();
      linked ? dl->AddCircleFilled(p, kPinR * z, type_color(d->inputs[i].type)) : dl->AddCircle(p, kPinR * z, type_color(d->inputs[i].type), 0, 1.5f);
      if (text) {
        std::string l = d->inputs[i].name;
        if (!linked && i < n.inputs.size() && n.type != "Output") l += "  " + value_text(n.inputs[i].value, width_of(d->inputs[i].type));
        dl->AddText(nullptr, fs * 0.9f, ImVec2(p.x + 10 * z, p.y - fs * 0.45f), linked ? theme::text() : theme::text_dim(), l.c_str());
      }
    }
    for (size_t i = 0; i < d->outputs.size(); ++i) {
      const ImVec2 p = out_pin(n, i);
      dl->AddCircleFilled(p, kPinR * z, type_color(d->outputs[i].type));
      if (text) {
        const ImVec2 ts = ImGui::CalcTextSize(d->outputs[i].name);
        const float w = ts.x * (fs * 0.9f) / ImGui::GetFontSize();
        dl->AddText(nullptr, fs * 0.9f, ImVec2(p.x - 10 * z - w, p.y - fs * 0.45f), theme::text(), d->outputs[i].name);
      }
    }
    if (hovered && io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y) hover_node = n.id;
  }
  dl->PopClipRect();
  if (hover_node && !e.linking && !e.moving) {
    const mg::Node* n = e.g.find(hover_node);
    const mg::NodeDef* d = n ? mg::find_def(n->type) : nullptr;
    if (d && ImGui::BeginTooltip()) {
      ImGui::TextUnformatted(d->type);
      ImGui::PushTextWrapPos(320.f * scale);
      ImGui::TextDisabled("%s", d->help);
      if (auto it = node_err.find(hover_node); it != node_err.end()) ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.35f, 1.f), "%s", it->second.c_str());
      if (auto it = node_warn.find(hover_node); it != node_warn.end()) ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.f), "%s", it->second.c_str());
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
  }
  // overlay: hints and the last message
  ImGui::SetCursorScreenPos(ImVec2(c0.x + 8.f, c0.y + csz.y - ImGui::GetTextLineHeightWithSpacing() - 4.f));
  if (!e.status.empty()) ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.f), "%s", e.status.c_str());
  else ImGui::TextDisabled("Right-click: add node   Drag pins: link   Middle/right drag: pan   Wheel: zoom   F: frame   Del: delete");
  ImGui::EndChild();
  ImGui::SameLine();

  // ---- details: the selected node, then the diagnostics ----
  ImGui::BeginChild("##details", ImVec2(0, 0), true);
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) graph_focused_ = true;
  mg::Node* sn = e.selection.size() == 1 ? e.g.find(e.selection[0]) : nullptr;
  const mg::NodeDef* sd = sn ? mg::find_def(sn->type) : nullptr;
  bool edited = false;
  // a widget's first change of a drag opens one history step
  auto track = [&](bool ch) {
    if (ImGui::IsItemActivated()) begin_change(e);
    if (ch) edited = true;
  };
  if (sn && sd) {
    ImGui::PushFont(theme::bold(), 0.f);
    ImGui::TextUnformatted(sd->type);
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("%s", sd->help);
    ImGui::PopTextWrapPos();
    ImGui::Separator();
    const std::string& t = sn->type;
    for (size_t i = 0; i < sd->props.size() && i < sn->props.size(); ++i) {
      const mg::PropDef& pd = sd->props[i];
      mg::Prop& p = sn->props[i];
      ImGui::PushID(int(i));
      if (pd.kind == mg::PropKind::String) {
        char buf[256];
        std::snprintf(buf, sizeof buf, "%s", p.s.c_str());
        const bool ch = ImGui::InputText(pd.name, buf, sizeof buf);
        track(ch);
        if (ch) p.s = buf;
      } else if (pd.kind == mg::PropKind::Bool) {
        bool v = p.b;
        if (ImGui::Checkbox(pd.name, &v)) { begin_change(e); p.b = v; edited = true; }
      } else if ((t == "Color" || t == "VectorParameter") && std::string(pd.name) == "Value") {
        track(ImGui::ColorEdit4(pd.name, p.v.data(), ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR));
      } else {
        const uint32_t n = sd->outputs.empty() ? 4u : std::clamp(width_of(sd->outputs[0].type), 1u, 4u);
        track(ImGui::DragScalarN(pd.name, ImGuiDataType_Float, p.v.data(), int(n), 0.01f));
      }
      ImGui::PopID();
    }
    if (t != "Output") {
      for (size_t i = 0; i < sd->inputs.size() && i < sn->inputs.size(); ++i) {
        ImGui::PushID(int(100 + i));
        if (sn->inputs[i].linked()) {
          const mg::Node* src = e.g.find(sn->inputs[i].node);
          ImGui::TextDisabled("%s  <-  %s", sd->inputs[i].name, src ? src->type.c_str() : "?");
        } else {
          const uint32_t n = width_of(sd->inputs[i].type);
          if (n == 3 && (std::string(sd->inputs[i].name).find("Color") != std::string::npos))
            track(ImGui::ColorEdit3(sd->inputs[i].name, sn->inputs[i].value.data(), ImGuiColorEditFlags_Float));
          else
            track(ImGui::DragScalarN(sd->inputs[i].name, ImGuiDataType_Float, sn->inputs[i].value.data(), int(n), 0.01f));
        }
        ImGui::PopID();
      }
    } else {
      ImGui::TextDisabled("Unconnected pins keep the material's own values.");
    }
  } else {
    ImGui::TextDisabled(e.selection.empty() ? "Select a node to edit it." : "%zu nodes selected.", e.selection.size());
  }
  if (edited) changed(e);
  ImGui::Separator();
  if (!e.compiled.errors.empty() || !e.compiled.warnings.empty()) {
    auto list = [&](const std::vector<mg::Diagnostic>& v, ImVec4 col, const char* icon) {
      for (size_t i = 0; i < v.size(); ++i) {
        const mg::Node* n = e.g.find(v[i].node);
        const std::string l = std::string(icon) + " " + (n ? n->type + ": " : "") + v[i].message + "##d" + std::to_string(size_t(&v[i] - v.data())) + icon;
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::PushTextWrapPos(0.f);
        if (ImGui::Selectable(l.c_str(), false) && n) {   // select and centre on it
          e.selection = {n->id};
          const float nz = e.zoom * scale;
          e.pan = ImVec2(csz.x * 0.5f - (n->x + kNodeW * 0.5f) * nz, csz.y * 0.5f - (n->y + 40.f) * nz);
        }
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
      }
    };
    list(e.compiled.errors, ImVec4(0.95f, 0.40f, 0.35f, 1.f), ICON_TRIANGLE_ALERT);
    list(e.compiled.warnings, ImVec4(0.95f, 0.75f, 0.25f, 1.f), ICON_INFO);
  } else {
    ImGui::TextDisabled("No errors.");
  }
  if (!e.compiled.params.empty()) {
    ImGui::Separator();
    ImGui::TextDisabled("Parameters (instances and scripts can change them):");
    for (const mg::Param& p : e.compiled.params)
      ImGui::BulletText("%s  (%s)", p.name.c_str(), p.kind == mg::ParamKind::Scalar ? "scalar" : p.kind == mg::ParamKind::Vector ? "vector" : "texture");
  }
  ImGui::EndChild();

  // hand the graph to the document once the edit settles (no widget held, a moment passed): the renderers recompile on its new hash
  if (e.pending && !ImGui::IsAnyItemActive() && !e.moving && !e.linking && ImGui::GetTime() - e.last_edit > 0.2) {
    doc_.set_material_graph(uint32_t(e.index), e.g);
    e.pending = false;
  }
  ImGui::End();
}

}  // namespace ignis::editor
