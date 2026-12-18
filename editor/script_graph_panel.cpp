// The editor's "Script Graph" panel (Scripting workspace, docs/VISUAL_SCRIPTING.md#the-editor): a node canvas for .igscript files. Exec
// links (white) say what runs in which order, data links (coloured by type) carry values. Every edit recompiles at once (errors appear on
// their nodes); files are saved by Save, Save Project and Play. While the simulation runs, the nodes an entity's graph runs light up and
// its variables show their live values.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>

#include "editor_icons.h"
#include "editor_ui.h"
#include "imgui.h"
#include "script/graph_system.h"
#include "script_graph/graph_component.h"
#include "theme.h"

namespace ignis::editor {

namespace fs = std::filesystem;

struct EditorUi::ScriptEditor {
  struct File {
    std::string path;                          // absolute
    sg::Graph g;
    std::shared_ptr<const sg::Program> prog;   // of `g`, for the diagnostics
    bool modified = false;
    std::vector<sg::Graph> undo, redo;
  };
  std::vector<File> files;
  int index = -1;
  std::vector<uint32_t> selection;
  ImVec2 pan{40.f, 40.f};
  float zoom = 1.f;
  bool frame_next = true;
  bool moving = false, moved = false;
  bool linking = false;
  uint32_t link_node = 0, link_pin = 0;
  bool link_from_output = true;
  ImVec2 menu_at{};
  char search[64] = {};
  std::string status;
  uint64_t debug_key = 0;    // GraphSystem::pack of the entity being debugged (0: the selection's, else the first)
  int var_sel = -1;
  int fn_sel = -1;   // the function open in the Functions list
  File* cur() { return index >= 0 && index < int(files.size()) ? &files[size_t(index)] : nullptr; }
  bool is_selected(uint32_t id) const { return std::find(selection.begin(), selection.end(), id) != selection.end(); }
};

EditorUi::ScriptEditor& EditorUi::script_editor() {
  if (!script_ed_) {
    register_engine_nodes();
    script_ed_ = std::make_shared<ScriptEditor>();
  }
  return *script_ed_;
}

namespace {
using SE = EditorUi::ScriptEditor;

void recompile(SE::File& f) { f.prog = sg::compile(f.g); }
void begin_change(SE::File& f) {
  f.undo.push_back(f.g);
  if (f.undo.size() > 200) f.undo.erase(f.undo.begin());
  f.redo.clear();
}
void changed(SE::File& f) {
  recompile(f);
  f.modified = true;
}

ImU32 type_color(sg::Type t) {
  switch (t) {
    case sg::Type::Exec: return theme::col(0.92f, 0.92f, 0.92f);
    case sg::Type::Bool: return theme::col(0.80f, 0.25f, 0.25f);
    case sg::Type::Int: return theme::col(0.30f, 0.85f, 0.70f);
    case sg::Type::Float: return theme::col(0.55f, 0.85f, 0.35f);
    case sg::Type::Vec3: return theme::col(0.95f, 0.80f, 0.25f);
    case sg::Type::Entity: return theme::col(0.35f, 0.60f, 0.98f);
    case sg::Type::String: return theme::col(0.95f, 0.45f, 0.80f);
    default: return theme::col(0.65f, 0.65f, 0.65f);
  }
}
ImU32 category_color(const std::string& c) {
  if (c == "Events") return theme::col(0.55f, 0.18f, 0.18f);
  if (c == "Flow") return theme::col(0.32f, 0.32f, 0.36f);
  if (c == "Variables") return theme::col(0.22f, 0.42f, 0.30f);
  if (c == "Math" || c == "Logic") return theme::col(0.22f, 0.36f, 0.30f);
  if (c == "Vector") return theme::col(0.50f, 0.40f, 0.16f);
  if (c == "Transform" || c == "Entity") return theme::col(0.18f, 0.32f, 0.55f);
  if (c == "Input" || c == "Physics") return theme::col(0.40f, 0.26f, 0.52f);
  return theme::col(0.20f, 0.40f, 0.44f);
}

constexpr float kNodeW = 190.f, kTitleH = 24.f, kRowH = 20.f, kPinR = 5.f;
float node_h(const sg::NodeDef& d) { return kTitleH + kRowH * float(std::max<size_t>(std::max(d.inputs.size(), d.outputs.size()), 1)) + 8.f; }

std::string short_value(const sg::Value& v) {
  char b[64];
  switch (v.type) {
    case sg::Type::Bool: return v.b ? "true" : "false";
    case sg::Type::Int: return std::to_string(v.i);
    case sg::Type::Float: std::snprintf(b, sizeof b, "%.2f", double(v.f)); return b;
    case sg::Type::Vec3: std::snprintf(b, sizeof b, "%.1f, %.1f, %.1f", double(v.v[0]), double(v.v[1]), double(v.v[2])); return b;
    case sg::Type::String: return v.s.size() > 14 ? "\"" + v.s.substr(0, 12) + "..\"" : "\"" + v.s + "\"";
    case sg::Type::Entity: return v.e ? "entity" : "self";
    default: return "";
  }
}

// A literal value editor. `t`: the pin's type (Any lets the user pick the literal's type). Calls on_begin before the first change.
template <class F>
bool edit_value(const char* label, sg::Value& v, sg::Type t, F on_begin) {
  bool ch = false;
  auto track = [&](bool c) { if (ImGui::IsItemActivated()) on_begin(); ch |= c; };
  if (t == sg::Type::Any) {
    static const sg::Type kinds[] = {sg::Type::Float, sg::Type::Int, sg::Type::Vec3, sg::Type::Bool, sg::Type::String};
    ImGui::SetNextItemWidth(70.f);
    if (ImGui::BeginCombo((std::string("##k") + label).c_str(), sg::type_name(v.type))) {
      for (sg::Type k : kinds)
        if (ImGui::Selectable(sg::type_name(k), k == v.type) && k != v.type) { on_begin(); v = v.as(k); ch = true; }
      ImGui::EndCombo();
    }
    ImGui::SameLine();
    t = v.type;
  }
  switch (t) {
    case sg::Type::Bool: { bool b = v.b; if (ImGui::Checkbox(label, &b)) { on_begin(); v.b = b; ch = true; } break; }
    case sg::Type::Int: track(ImGui::DragScalar(label, ImGuiDataType_S64, &v.i, 0.2f)); break;
    case sg::Type::Float: track(ImGui::DragFloat(label, &v.f, 0.05f)); break;
    case sg::Type::Vec3: track(ImGui::DragFloat3(label, v.v.data(), 0.05f)); break;
    case sg::Type::String: {
      char buf[256];
      std::snprintf(buf, sizeof buf, "%s", v.s.c_str());
      const bool c = ImGui::InputText(label, buf, sizeof buf);
      track(c);
      if (c) v.s = buf;
      break;
    }
    case sg::Type::Entity: ImGui::TextDisabled("%s: self (connect an entity)", label); break;
    default: break;
  }
  return ch;
}

// What a node's title says: its type, and for named nodes the name.
std::string title_of(const sg::Node& n, const sg::NodeDef& d) {
  std::string t = n.type;
  if (n.type == "GetVariable" || n.type == "SetVariable") t = (n.type == "GetVariable" ? "Get " : "Set ") + (n.props.empty() || n.props[0].s.empty() ? "?" : n.props[0].s);
  else if ((n.type == "CustomEvent" || n.type == "CallEvent") && !n.props.empty()) t += ": " + n.props[0].s;
  else if (d.category == "Constants" && !n.props.empty()) t += " " + short_value(n.props[0]);
  return t;
}
}  // namespace

void EditorUi::script_undo() {
  SE::File* f = script_editor().cur();
  if (!f || f->undo.empty()) return;
  f->redo.push_back(f->g);
  f->g = f->undo.back();
  f->undo.pop_back();
  changed(*f);
}
void EditorUi::script_redo() {
  SE::File* f = script_editor().cur();
  if (!f || f->redo.empty()) return;
  f->undo.push_back(f->g);
  f->g = f->redo.back();
  f->redo.pop_back();
  changed(*f);
}

bool EditorUi::save_script_graphs() {
  if (!script_ed_) return true;
  bool ok = true;
  for (SE::File& f : script_ed_->files) {
    if (!f.modified) continue;
    std::error_code ec;
    fs::create_directories(fs::path(f.path).parent_path(), ec);
    std::string err;
    if (sg::save(f.path, f.g, &err)) f.modified = false;
    else { error("Cannot save " + f.path + ": " + err); ok = false; }
  }
  return ok;
}

namespace {
// A new graph: Start and Update, ready to be wired.
sg::Graph starter_graph() {
  sg::Graph g;
  g.add("Start", 0, 0);
  g.add("Update", 0, 160);
  return g;
}
}  // namespace

std::string EditorUi::script_graph_demo(bool broken) {
  ScriptEditor& e = script_editor();
  const fs::path base = doc_.project_path().empty() ? fs::current_path() : fs::path(doc_.project_path()).parent_path();
  ScriptEditor::File f;
  f.path = (base / "scripts" / "demo.igscript").generic_string();
  f.g = starter_graph();
  // what the canvas does: variables from the Variables list, nodes from the menu, links dragged between pins, values in the details
  begin_change(f);
  f.g.variables.push_back({"Speed", sg::Type::Float, sg::Value::number(90.f)});
  const uint32_t start = f.g.nodes[0].id, update = f.g.nodes[1].id;
  const uint32_t print = f.g.add("Print", 260, 0), rot = f.g.add("Rotate", 520, 160), mk = f.g.add("MakeVec3", 300, 300);
  const uint32_t mul = f.g.add("Multiply", 80, 340), speed = f.g.add("GetVariable", -160, 340);
  f.g.set_prop(speed, "Name", sg::Value::string("Speed"));
  f.g.set_input(print, "Text", sg::Value::string("demo started"));
  bool ok = f.g.connect(start, "Out", print, "In");
  ok &= f.g.connect(update, "Out", rot, "In");
  ok &= f.g.connect(speed, "Value", mul, "A");
  ok &= f.g.connect(update, "DeltaTime", mul, "B");
  ok &= f.g.connect(mul, "Result", mk, "Y");
  ok &= f.g.connect(mk, "Vector", rot, "Degrees");
  const bool refused = !f.g.connect(mk, "Vector", print, "In");   // data into an exec pin
  if (broken) {
    const uint32_t bad = f.g.add("GetVariable", -160, 460);
    f.g.set_prop(bad, "Name", sg::Value::string("Missing"));
  }
  changed(f);
  e.files.push_back(std::move(f));
  e.index = int(e.files.size() - 1);
  e.selection.clear();
  e.frame_next = true;
  ScriptEditor::File& cf = *e.cur();
  const bool saved = save_script_graphs() && !cf.modified;
  // the selection runs it (what "Use on selection" does)
  std::error_code ec;
  const std::string rel = fs::relative(cf.path, base, ec).generic_string();
  uint32_t assigned = 0;
  const ComponentId cid = doc_.world.component<ScriptGraph>();
  doc_.begin_edit("Use script graph");
  for (uint64_t uid : doc_.selection()) {
    const Entity ent = doc_.find(uid);
    if (!ent.valid()) continue;
    if (!doc_.world.get<ScriptGraph>(ent)) doc_.add_component(uid, cid);
    ScriptGraph c;
    std::snprintf(c.file, sizeof c.file, "%s", ec || rel.empty() ? cf.path.c_str() : rel.c_str());
    assigned += doc_.set_component(uid, cid, &c) ? 1u : 0u;
  }
  doc_.end_edit();
  std::string r = "script-graph: nodes=" + std::to_string(cf.g.nodes.size()) + " links=" + std::to_string(cf.g.links.size()) + (ok ? " wired" : " wiring-failed") +
                  " refused=" + (refused ? "1" : "0") + " compiled=" + (cf.prog->ok ? "ok" : "errors") + " errors=" + std::to_string(cf.prog->errors.size()) +
                  " saved=" + (saved ? "1" : "0") + " assigned=" + std::to_string(assigned);
  for (const sg::Diagnostic& d : cf.prog->errors) {
    const sg::Node* n = cf.g.find(d.node);
    r += "\n  error on " + (n ? n->type + " " + std::to_string(n->id) : std::string("graph")) + ": " + d.message;
  }
  return r;
}

std::string EditorUi::script_graph_report() {
  ScriptEditor& e = script_editor();
  ScriptEditor::File* f = e.cur();
  GraphSystem* gs = sim_ && doc_.simulating() ? sim_->graphs() : nullptr;
  if (!f) return "script-graph: no graph open";
  if (!gs) return "script-graph: not simulating";
  const std::vector<IgnisEntity> run = gs->running(f->path);
  sg::Instance* inst = run.empty() ? nullptr : gs->instance(run[0]);
  size_t ran = 0;
  if (inst) for (uint32_t k = 0; k < inst->program().nodes.size(); ++k) ran += inst->last_run(k) >= 0.f;
  std::string r = "script-graph: running=" + std::to_string(run.size()) + " nodes_ran=" + std::to_string(ran) + "/" + std::to_string(f->g.nodes.size());
  if (inst) r += " steps=" + std::to_string(inst->steps()) + " errors=" + std::to_string(inst->runtime_errors().size());
  for (const std::string& l : gs->log()) r += "\n  log: " + l;
  return r;
}

void EditorUi::script_graph_panel() {
  script_focused_ = false;
  if (!ImGui::Begin(panel_id("Script Graph").c_str())) { ImGui::End(); return; }
  ScriptEditor& e = script_editor();
  const fs::path base = doc_.project_path().empty() ? fs::current_path() : fs::path(doc_.project_path()).parent_path();
  const float scale = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi;

  // ---- toolbar ----
  auto label_of = [&](size_t i) { return fs::path(e.files[i].path).stem().string() + (e.files[i].modified ? " *" : "") + "##s" + std::to_string(i); };
  auto open_file = [this](const std::string& p) {
    ScriptEditor& ed = script_editor();
    for (size_t i = 0; i < ed.files.size(); ++i)
      if (ed.files[i].path == p) { ed.index = int(i); ed.selection.clear(); ed.frame_next = true; return; }
    ScriptEditor::File f;
    f.path = fs::absolute(p).generic_string();
    std::string err, warn;
    if (!sg::load(f.path, &f.g, &err, &warn)) { error("Cannot open " + p + ": " + err); return; }
    if (!warn.empty()) log("script graph " + p + ": " + warn);
    recompile(f);
    ed.files.push_back(std::move(f));
    ed.index = int(ed.files.size() - 1);
    ed.selection.clear();
    ed.frame_next = true;
  };
  ImGui::SetNextItemWidth(180.f * scale);
  if (ImGui::BeginCombo("##script", e.cur() ? label_of(size_t(e.index)).c_str() : "(no script graph)")) {
    for (size_t i = 0; i < e.files.size(); ++i)
      if (ImGui::Selectable(label_of(i).c_str(), int(i) == e.index)) { e.index = int(i); e.selection.clear(); e.frame_next = true; }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  if (theme::icon_button(ICON_FILE_PLUS, "New script graph (saved in scripts/ next to the project)")) {
    int n = 1;
    std::string p;
    do { p = (base / "scripts" / ("script" + std::to_string(n++) + ".igscript")).generic_string(); }
    while (fs::exists(p) || std::any_of(e.files.begin(), e.files.end(), [&](const ScriptEditor::File& f) { return f.path == p; }));
    ScriptEditor::File f;
    f.path = p;
    f.g = starter_graph();
    f.modified = true;
    recompile(f);
    e.files.push_back(std::move(f));
    e.index = int(e.files.size() - 1);
    e.selection.clear();
    e.frame_next = true;
  }
  ImGui::SameLine();
  if (theme::icon_button(ICON_FOLDER_OPEN, "Open a .igscript file"))
    dialog_.open(FileDialog::Mode::Open, "Open Script Graph", base, {".igscript"}, "", open_file);
  ScriptEditor::File* f = e.cur();
  ImGui::SameLine();
  ImGui::BeginDisabled(!f);
  if (theme::icon_button(ICON_SAVE, "Save this graph (Save Project and Play also save edited graphs; a running game reloads it)") && f) {
    std::string err;
    std::error_code ec;
    fs::create_directories(fs::path(f->path).parent_path(), ec);
    if (sg::save(f->path, f->g, &err)) { f->modified = false; e.status = "Saved " + f->path; }
    else error("Cannot save " + f->path + ": " + err);
  }
  ImGui::SameLine();
  if (ImGui::Button("Save As") && f)
    dialog_.open(FileDialog::Mode::Save, "Save Script Graph As", base / "scripts", {".igscript"}, fs::path(f->path).filename().string(), [this](const std::string& p) {
      ScriptEditor::File* cf = script_editor().cur();
      if (!cf) return;
      std::string err;
      if (!sg::save(p, cf->g, &err)) { error("Cannot save " + p + ": " + err); return; }
      cf->path = fs::absolute(p).generic_string();
      cf->modified = false;
    });
  ImGui::SameLine();
  if (ImGui::Button("Use on selection") && f) {   // the selected entities run this graph (one undo step)
    std::error_code ec;
    const std::string rel = fs::relative(f->path, base, ec).generic_string();
    const std::string file = ec || rel.empty() || rel.rfind("..", 0) == 0 ? f->path : rel;
    if (file.size() >= sizeof(ScriptGraph::file)) error("The path is too long for a ScriptGraph: " + file);
    else {
      const ComponentId cid = doc_.world.component<ScriptGraph>();
      doc_.begin_edit("Use script graph");
      size_t n = 0;
      for (uint64_t uid : doc_.selection()) {
        if (!doc_.find(uid).valid()) continue;
        if (!doc_.world.get<ScriptGraph>(doc_.find(uid))) doc_.add_component(uid, cid);
        ScriptGraph c;
        std::snprintf(c.file, sizeof c.file, "%s", file.c_str());
        doc_.set_component(uid, cid, &c);
        ++n;
      }
      doc_.end_edit();
      e.status = n ? "ScriptGraph set on " + std::to_string(n) + " entit" + (n == 1 ? "y" : "ies") : "Select entities first.";
    }
  }
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Adds a ScriptGraph component running this file to the selected entities (undoable)");
  ImGui::EndDisabled();
  if (f) {
    ImGui::SameLine();
    if (f->prog->ok) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.45f, 1.f), "%s Compiled", ICON_CIRCLE_CHECK);
    else ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.35f, 1.f), "%s %zu error%s", ICON_TRIANGLE_ALERT, f->prog->errors.size(), f->prog->errors.size() == 1 ? "" : "s");
  }
  if (!f) {
    ImGui::Separator();
    ImGui::TextDisabled("No script graph open. Create one with the + button or open a .igscript file,");
    ImGui::TextDisabled("then give entities a ScriptGraph component with \"Use on selection\".");
    ImGui::End();
    return;
  }

  // ---- live debugging: an entity running this file ----
  sg::Instance* inst = nullptr;
  std::vector<IgnisEntity> running;
  if (sim_ && doc_.simulating())
    if (GraphSystem* gs = sim_->graphs()) {
      running = gs->running(f->path);
      uint64_t want = e.debug_key;
      if (!want || std::none_of(running.begin(), running.end(), [&](IgnisEntity x) { return GraphSystem::pack(x) == want; })) {
        want = running.empty() ? 0 : GraphSystem::pack(running[0]);
        for (IgnisEntity x : running) {
          const Entity pe = doc_.find(doc_.primary());
          if (pe.valid() && pe.index == x.index && pe.generation == x.generation) want = GraphSystem::pack(x);
        }
        e.debug_key = want;
      }
      if (want) inst = gs->instance(GraphSystem::unpack(want));
    }
  std::map<uint32_t, uint32_t> prog_index;   // graph node id -> program node (of the running version)
  if (inst) for (uint32_t k = 0; k < inst->program().nodes.size(); ++k) prog_index[inst->program().nodes[k].id] = k;
  auto active = [&](uint32_t id) {
    if (!inst) return false;
    auto it = prog_index.find(id);
    if (it == prog_index.end()) return false;
    const float t = inst->last_run(it->second);
    return t >= 0.f && inst->time() - t <= 0.25f;
  };
  auto entity_label = [&](IgnisEntity x) {
    const Entity en{x.index, x.generation};
    const Name* nm = doc_.world.get<Name>(en);
    return (nm && nm->text[0] ? std::string(nm->text) : "entity " + std::to_string(x.index)) + "##d" + std::to_string(GraphSystem::pack(x));
  };

  // ---- body: canvas | details ----
  const float details_w = 290.f * scale;
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  ImGui::BeginChild("##canvas", ImVec2(std::max(100.f, avail.x - details_w - ImGui::GetStyle().ItemSpacing.x), avail.y), true,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
  script_focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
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
  const float step = 32.f * z;
  for (float x = std::fmod(e.pan.x, step); x < csz.x; x += step) dl->AddLine(ImVec2(c0.x + x, c0.y), ImVec2(c0.x + x, c0.y + csz.y), theme::col(1, 1, 1, 0.035f));
  for (float y = std::fmod(e.pan.y, step); y < csz.y; y += step) dl->AddLine(ImVec2(c0.x, c0.y + y), ImVec2(c0.x + csz.x, c0.y + y), theme::col(1, 1, 1, 0.035f));

  std::map<uint32_t, std::string> node_err, node_warn;
  for (const sg::Diagnostic& d : f->prog->errors) { std::string& s = node_err[d.node]; s += (s.empty() ? "" : "\n") + d.message; }
  for (const sg::Diagnostic& d : f->prog->warnings) { std::string& s = node_warn[d.node]; s += (s.empty() ? "" : "\n") + d.message; }

  auto in_pin = [&](const sg::Node& n, size_t i) { return to_screen(n.x, n.y + kTitleH + kRowH * (float(i) + 0.5f)); };
  auto out_pin = [&](const sg::Node& n, size_t i) { return to_screen(n.x + kNodeW, n.y + kTitleH + kRowH * (float(i) + 0.5f)); };
  auto link_curve = [&](ImVec2 a, ImVec2 b, ImU32 col, float w) {
    const float dx = std::max(std::fabs(b.x - a.x) * 0.5f, 30.f * z);
    dl->AddBezierCubic(a, ImVec2(a.x + dx, a.y), ImVec2(b.x - dx, b.y), b, col, w * std::max(z, 0.6f));
  };
  auto pin_shape = [&](ImVec2 p, sg::Type t, bool filled) {
    const ImU32 c = type_color(t);
    if (t == sg::Type::Exec) {
      const float r = kPinR * z * 1.2f;
      const ImVec2 a(p.x - r * 0.8f, p.y - r), b(p.x + r, p.y), cc(p.x - r * 0.8f, p.y + r);
      filled ? dl->AddTriangleFilled(a, b, cc, c) : dl->AddTriangle(a, b, cc, c, 1.5f);
    } else {
      filled ? dl->AddCircleFilled(p, kPinR * z, c) : dl->AddCircle(p, kPinR * z, c, 0, 1.5f);
    }
  };
  const float pin_hit = std::max(kPinR * z * 1.8f, 6.f);
  struct PinHit { uint32_t node = 0; uint32_t pin = 0; bool output = false; };
  auto pin_at = [&](ImVec2 p) {
    PinHit h;
    float best = pin_hit * pin_hit;
    for (const sg::Node& n : f->g.nodes) {
      const sg::NodeDef* d = f->g.def(n);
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
    for (size_t k = f->g.nodes.size(); k-- > 0;) {
      const sg::Node& n = f->g.nodes[k];
      const sg::NodeDef* d = f->g.def(n);
      if (!d) continue;
      const ImVec2 a = to_screen(n.x, n.y), b = to_screen(n.x + kNodeW, n.y + node_h(*d));
      if (p.x >= a.x && p.x <= b.x && p.y >= a.y && p.y <= b.y) return n.id;
    }
    return 0;
  };
  auto pin_linked = [&](uint32_t node, uint32_t pin, bool output) {
    return std::any_of(f->g.links.begin(), f->g.links.end(), [&](const sg::Link& l) { return output ? (l.from == node && l.from_pin == pin) : (l.to == node && l.to_pin == pin); });
  };

  // ---- mouse ----
  if (hovered && io.MouseWheel != 0.f) {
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
    const sg::Node* pn = ph.node ? f->g.find(ph.node) : nullptr;
    const sg::NodeDef* pd = pn ? f->g.def(*pn) : nullptr;
    if (ph.node && io.KeyAlt) {   // Alt+click: break the pin's links
      begin_change(*f);
      ph.output ? f->g.disconnect_output(ph.node, ph.pin) : f->g.disconnect(ph.node, ph.pin);
      changed(*f);
    } else if (ph.node && pd) {
      const sg::Link* l = ph.output ? nullptr : f->g.link_into(ph.node, ph.pin);
      if (l && pd->inputs[ph.pin].type != sg::Type::Exec) {   // pick up a data link by its input end
        e.linking = true; e.link_from_output = true; e.link_node = l->from; e.link_pin = l->from_pin;
        begin_change(*f);
        f->g.disconnect(ph.node, ph.pin);
        changed(*f);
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
      auto it = std::find_if(f->g.nodes.begin(), f->g.nodes.end(), [&](const sg::Node& n) { return n.id == id; });
      if (it != f->g.nodes.end()) std::rotate(it, it + 1, f->g.nodes.end());
    } else {
      e.selection.clear();
    }
  }
  if (e.moving) {
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      if (io.MouseDelta.x != 0.f || io.MouseDelta.y != 0.f) {
        if (!e.moved) { begin_change(*f); e.moved = true; }
        for (uint32_t id : e.selection)
          if (sg::Node* n = f->g.find(id)) { n->x += io.MouseDelta.x / z; n->y += io.MouseDelta.y / z; }
      }
    } else {
      e.moving = false;
      if (e.moved) {
        for (uint32_t id : e.selection) if (sg::Node* n = f->g.find(id)) { n->x = std::round(n->x / 8.f) * 8.f; n->y = std::round(n->y / 8.f) * 8.f; }
        f->modified = true;   // positions only: no recompile needed
      }
    }
  }
  if (e.linking) {
    if (const sg::Node* n = f->g.find(e.link_node)) {
      const sg::NodeDef* d = f->g.def(*n);
      const sg::Type t = d ? (e.link_from_output ? d->outputs[e.link_pin].type : d->inputs[e.link_pin].type) : sg::Type::Any;
      const ImVec2 a = e.link_from_output ? out_pin(*n, e.link_pin) : io.MousePos, b = e.link_from_output ? io.MousePos : in_pin(*n, e.link_pin);
      link_curve(a, b, type_color(t), 2.4f);
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      e.linking = false;
      const PinHit ph = pin_at(io.MousePos);
      if (ph.node && ph.output != e.link_from_output && ph.node != e.link_node) {
        const uint32_t from = e.link_from_output ? e.link_node : ph.node, fpin = e.link_from_output ? e.link_pin : ph.pin;
        const uint32_t to = e.link_from_output ? ph.node : e.link_node, tpin = e.link_from_output ? ph.pin : e.link_pin;
        sg::Graph before = f->g;
        if (f->g.connect(from, fpin, to, tpin)) { f->undo.push_back(std::move(before)); f->redo.clear(); changed(*f); e.status.clear(); }
        else e.status = "Those pins do not fit: exec goes to exec, and the value types must convert (and no loops through pure nodes).";
      }
    }
  }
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
    begin_change(*f);
    for (uint32_t id : e.selection) f->g.remove(id);
    e.selection.clear();
    changed(*f);
  };
  auto duplicate_selection = [&] {
    if (e.selection.empty()) return;
    begin_change(*f);
    std::vector<uint32_t> fresh;
    for (uint32_t id : e.selection) {
      const sg::Node* n = f->g.find(id);
      if (!n) continue;
      sg::Node copy = *n;
      copy.id = f->g.next_id++;
      copy.x += 24.f; copy.y += 24.f;
      f->g.nodes.push_back(std::move(copy));
      fresh.push_back(f->g.nodes.back().id);
    }
    e.selection = fresh;
    changed(*f);
  };
  auto add_node = [&](const std::string& type, ImVec2 at, const char* var = nullptr) {
    begin_change(*f);
    const uint32_t id = f->g.add(type, std::round(at.x), std::round(at.y));
    if (var) f->g.set_prop(id, "Name", sg::Value::string(var));
    e.selection = {id};
    changed(*f);
  };
  if (ImGui::BeginPopup("##add_menu")) {
    ImGui::SetNextItemWidth(200.f * scale);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::InputTextWithHint("##search", "Search nodes", e.search, sizeof e.search);
    std::string q = e.search;
    for (char& c : q) c = char(std::tolower(static_cast<unsigned char>(c)));
    auto matches = [&](const sg::NodeDef& d) {
      if (q.empty()) return true;
      std::string a = d.type;
      for (char& c : a) c = char(std::tolower(static_cast<unsigned char>(c)));
      return a.find(q) != std::string::npos;
    };
    if (!f->g.variables.empty() && q.empty() && ImGui::BeginMenu("Variables")) {   // a getter / setter per variable
      for (const sg::Variable& v : f->g.variables) {
        if (ImGui::MenuItem(("Get " + v.name).c_str())) { add_node("GetVariable", e.menu_at, v.name.c_str()); ImGui::CloseCurrentPopup(); }
        if (ImGui::MenuItem(("Set " + v.name).c_str())) { add_node("SetVariable", e.menu_at, v.name.c_str()); ImGui::CloseCurrentPopup(); }
      }
      ImGui::EndMenu();
    }
    if (!f->g.functions.empty() && q.empty() && ImGui::BeginMenu("Call")) {   // a call per function
      for (const sg::Function& fn : f->g.functions)
        if (ImGui::MenuItem(fn.name.c_str())) { add_node("CallFunction", e.menu_at, fn.name.c_str()); ImGui::CloseCurrentPopup(); }
      ImGui::EndMenu();
    }
    // categories in library order (engine nodes come after the core ones)
    std::vector<std::string> cats;
    for (const sg::NodeDef& d : sg::node_library()) if (std::find(cats.begin(), cats.end(), d.category) == cats.end()) cats.push_back(d.category);
    for (const std::string& cat : cats) {
      if (!q.empty()) {
        for (const sg::NodeDef& d : sg::node_library()) {
          if (d.category != cat || !matches(d)) continue;
          if (ImGui::Selectable((d.type + "##" + cat).c_str())) { add_node(d.type, e.menu_at); ImGui::CloseCurrentPopup(); }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s: %s", cat.c_str(), d.help.c_str());
        }
        continue;
      }
      if (!ImGui::BeginMenu(cat.c_str())) continue;
      for (const sg::NodeDef& d : sg::node_library()) {
        if (d.category != cat) continue;
        if (ImGui::MenuItem(d.type.c_str())) add_node(d.type, e.menu_at);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", d.help.c_str());
      }
      ImGui::EndMenu();
    }
    ImGui::EndPopup();
  }
  if (ImGui::BeginPopup("##node_menu")) {
    if (ImGui::MenuItem("Duplicate", "Ctrl+D")) duplicate_selection();
    if (ImGui::MenuItem("Break links")) {
      begin_change(*f);
      for (uint32_t id : e.selection)
        f->g.links.erase(std::remove_if(f->g.links.begin(), f->g.links.end(), [&](const sg::Link& l) { return l.from == id || l.to == id; }), f->g.links.end());
      changed(*f);
    }
    if (ImGui::MenuItem("Delete", "Del")) delete_selection();
    ImGui::EndPopup();
  }
  if (script_focused_ && !io.WantTextInput) {
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) delete_selection();
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicate_selection();
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) e.frame_next = true;
  }
  if (e.frame_next && !f->g.nodes.empty() && csz.x > 50.f && csz.y > 50.f) {
    e.frame_next = false;
    float x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (const sg::Node& n : f->g.nodes) {
      const sg::NodeDef* d = f->g.def(n);
      x0 = std::min(x0, n.x); y0 = std::min(y0, n.y); x1 = std::max(x1, n.x + kNodeW); y1 = std::max(y1, n.y + (d ? node_h(*d) : 60.f));
    }
    e.zoom = std::clamp(std::min(csz.x / ((x1 - x0 + 60.f) * scale), csz.y / ((y1 - y0 + 90.f) * scale)), 0.6f, 1.2f);
    const float nz = e.zoom * scale;
    e.pan = ImVec2(csz.x * 0.5f - (x0 + x1) * 0.5f * nz, csz.y * 0.5f - (y0 + y1) * 0.5f * nz);
  }

  // ---- draw: links, then nodes ----
  for (const sg::Link& l : f->g.links) {
    const sg::Node* a = f->g.find(l.from);
    const sg::Node* b = f->g.find(l.to);
    const sg::NodeDef* ad = a ? f->g.def(*a) : nullptr;
    if (!a || !b || !ad || l.from_pin >= ad->outputs.size()) continue;
    const sg::Type t = ad->outputs[l.from_pin].type;
    const bool hot = t == sg::Type::Exec && active(l.from) && active(l.to);
    link_curve(out_pin(*a, l.from_pin), in_pin(*b, l.to_pin), hot ? theme::accent() : type_color(t), hot ? 3.6f : t == sg::Type::Exec ? 2.6f : 2.0f);
  }
  const float fs = ImGui::GetFontSize() * e.zoom;
  const bool text = fs >= 6.f;
  uint32_t hover_node = 0;
  for (const sg::Node& n : f->g.nodes) {
    const sg::NodeDef* d = f->g.def(n);
    if (!d) continue;
    const ImVec2 a = to_screen(n.x, n.y), b = to_screen(n.x + kNodeW, n.y + node_h(*d));
    const bool err = node_err.count(n.id) > 0, warn = node_warn.count(n.id) > 0, sel = e.is_selected(n.id), hot = active(n.id);
    const float r = 6.f * z;
    if (hot) dl->AddRect(ImVec2(a.x - 3 * z, a.y - 3 * z), ImVec2(b.x + 3 * z, b.y + 3 * z), theme::accent(0.85f), r + 3 * z, 0, 3.f);
    dl->AddRectFilled(ImVec2(a.x + 3 * z, a.y + 4 * z), ImVec2(b.x + 3 * z, b.y + 4 * z), theme::col(0, 0, 0, 0.35f), r);
    dl->AddRectFilled(a, b, theme::col(0.13f, 0.135f, 0.15f, 0.97f), r);
    dl->AddRectFilled(a, ImVec2(b.x, a.y + kTitleH * z), category_color(d->category), r, ImDrawFlags_RoundCornersTop);
    const ImU32 edge = err ? theme::col(0.95f, 0.30f, 0.25f) : sel ? theme::accent() : warn ? theme::col(0.95f, 0.75f, 0.25f) : theme::col(0.3f, 0.3f, 0.33f);
    dl->AddRect(a, b, edge, r, 0, err || sel ? 2.f : 1.f);
    if (text) {
      std::string title = title_of(n, *d);
      if (err) title = std::string(ICON_TRIANGLE_ALERT " ") + title;
      dl->AddText(nullptr, fs, ImVec2(a.x + 8 * z, a.y + (kTitleH * z - fs) * 0.5f), theme::col(0.95f, 0.95f, 0.95f), title.c_str());
    }
    for (size_t i = 0; i < d->inputs.size(); ++i) {
      const ImVec2 p = in_pin(n, i);
      const bool linked = pin_linked(n.id, uint32_t(i), false);
      pin_shape(p, d->inputs[i].type, linked);
      if (text) {
        std::string l = d->inputs[i].name;
        if (!linked && d->inputs[i].type != sg::Type::Exec && i < n.inputs.size()) l += "  " + short_value(n.inputs[i]);
        dl->AddText(nullptr, fs * 0.9f, ImVec2(p.x + 10 * z, p.y - fs * 0.45f), linked ? theme::text() : theme::text_dim(), l.c_str());
      }
    }
    for (size_t i = 0; i < d->outputs.size(); ++i) {
      const ImVec2 p = out_pin(n, i);
      pin_shape(p, d->outputs[i].type, pin_linked(n.id, uint32_t(i), true) || d->outputs[i].type != sg::Type::Exec);
      if (text) {
        const char* nm = d->outputs[i].name.c_str();
        const float w = ImGui::CalcTextSize(nm).x * (fs * 0.9f) / ImGui::GetFontSize();
        dl->AddText(nullptr, fs * 0.9f, ImVec2(p.x - 10 * z - w, p.y - fs * 0.45f), theme::text(), nm);
      }
    }
    if (hovered && io.MousePos.x >= a.x && io.MousePos.x <= b.x && io.MousePos.y >= a.y && io.MousePos.y <= b.y) hover_node = n.id;
  }
  dl->PopClipRect();
  if (hover_node && !e.linking && !e.moving) {
    const sg::Node* n = f->g.find(hover_node);
    const sg::NodeDef* d = n ? f->g.def(*n) : nullptr;
    if (d && ImGui::BeginTooltip()) {
      ImGui::TextUnformatted(d->type.c_str());
      ImGui::PushTextWrapPos(320.f * scale);
      ImGui::TextDisabled("%s", d->help.c_str());
      if (auto it = node_err.find(hover_node); it != node_err.end()) ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.35f, 1.f), "%s", it->second.c_str());
      if (auto it = node_warn.find(hover_node); it != node_warn.end()) ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.f), "%s", it->second.c_str());
      if (inst && prog_index.count(hover_node)) {
        const float t = inst->last_run(prog_index[hover_node]);
        if (t >= 0.f) ImGui::TextDisabled("last ran %.2f s ago", double(inst->time() - t));
        else ImGui::TextDisabled("has not run yet");
      }
      ImGui::PopTextWrapPos();
      ImGui::EndTooltip();
    }
  }
  ImGui::SetCursorScreenPos(ImVec2(c0.x + 8.f, c0.y + csz.y - ImGui::GetTextLineHeightWithSpacing() - 4.f));
  if (!e.status.empty()) ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.f), "%s", e.status.c_str());
  else ImGui::TextDisabled("Right-click: add node   Drag pins: link   Alt+click pin: break   Middle/right drag: pan   Wheel: zoom   F: frame   Del: delete");
  ImGui::EndChild();
  ImGui::SameLine();

  // ---- details: debugging, variables, the selected node, problems ----
  ImGui::BeginChild("##details", ImVec2(0, 0), true);
  if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows)) script_focused_ = true;
  bool edited = false;
  bool began = false;
  auto on_begin = [&] { if (!began) { begin_change(*f); began = true; } };
  if (doc_.simulating()) {
    ImGui::PushFont(theme::bold(), 0.f);
    ImGui::TextUnformatted("Debug");
    ImGui::PopFont();
    if (running.empty()) ImGui::TextDisabled("No entity runs this file. Give one a ScriptGraph (Use on selection).");
    else {
      if (ImGui::BeginCombo("Entity", inst ? entity_label(GraphSystem::unpack(e.debug_key)).c_str() : "?")) {
        for (IgnisEntity x : running)
          if (ImGui::Selectable(entity_label(x).c_str(), GraphSystem::pack(x) == e.debug_key)) e.debug_key = GraphSystem::pack(x);
        ImGui::EndCombo();
      }
      if (inst) {
        ImGui::TextDisabled("%zu running  -  t = %.1f s  -  %llu nodes run", running.size(), double(inst->time()), (unsigned long long)inst->steps());
        if (f->modified) ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.25f, 1.f), "Edited: save to run the new version.");
        for (const std::string& er : inst->runtime_errors()) ImGui::TextColored(ImVec4(0.95f, 0.40f, 0.35f, 1.f), "%s", er.c_str());
      }
    }
    ImGui::Separator();
  }
  // variables
  ImGui::PushFont(theme::bold(), 0.f);
  ImGui::TextUnformatted("Variables");
  ImGui::PopFont();
  ImGui::SameLine();
  if (ImGui::SmallButton(ICON_PLUS "##addvar")) {
    begin_change(*f);
    int k = 1;
    std::string nm;
    do { nm = "Var" + std::to_string(k++); } while (f->g.variable(nm));
    f->g.variables.push_back({nm, sg::Type::Float, sg::Value::number(0)});
    e.var_sel = int(f->g.variables.size() - 1);
    changed(*f);
  }
  for (size_t i = 0; i < f->g.variables.size(); ++i) {
    sg::Variable& v = f->g.variables[i];
    ImGui::PushID(int(1000 + i));
    std::string label = v.name + "  (" + sg::type_name(v.type) + ")";
    if (inst) {   // the live value of the running version
      const auto& pv = inst->program().variables;
      for (size_t k = 0; k < pv.size(); ++k)
        if (pv[k].name == v.name && k < inst->variable_values().size()) label += "  = " + short_value(inst->variable_values()[k]);
    }
    if (ImGui::Selectable(label.c_str(), e.var_sel == int(i))) e.var_sel = e.var_sel == int(i) ? -1 : int(i);
    if (e.var_sel == int(i)) {
      ImGui::Indent();
      char buf[64];
      std::snprintf(buf, sizeof buf, "%s", v.name.c_str());
      if (ImGui::InputText("Name", buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue) && buf[0] && !f->g.variable(buf)) {
        begin_change(*f);
        const std::string old = v.name;
        for (sg::Node& n : f->g.nodes)   // the getters and setters follow the rename
          if ((n.type == "GetVariable" || n.type == "SetVariable") && !n.props.empty() && n.props[0].s == old) n.props[0].s = buf;
        v.name = buf;
        edited = true;
      }
      static const sg::Type kTypes[] = {sg::Type::Bool, sg::Type::Int, sg::Type::Float, sg::Type::Vec3, sg::Type::Entity, sg::Type::String};
      if (ImGui::BeginCombo("Type", sg::type_name(v.type))) {
        for (sg::Type t : kTypes)
          if (ImGui::Selectable(sg::type_name(t), t == v.type) && t != v.type) { begin_change(*f); v.type = t; v.value = v.value.as(t); if (v.value.type != t) v.value = sg::Value::zero(t); edited = true; }
        ImGui::EndCombo();
      }
      if (v.type != sg::Type::Entity) edited |= edit_value("Default", v.value, v.type, on_begin);
      if (ImGui::SmallButton("Get")) add_node("GetVariable", to_canvas(ImVec2(c0.x + csz.x * 0.4f, c0.y + csz.y * 0.4f)), v.name.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Set")) add_node("SetVariable", to_canvas(ImVec2(c0.x + csz.x * 0.4f, c0.y + csz.y * 0.4f)), v.name.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton(ICON_X " Delete")) {
        begin_change(*f);
        f->g.variables.erase(f->g.variables.begin() + std::ptrdiff_t(i));
        e.var_sel = -1;
        changed(*f);
        ImGui::Unindent();
        ImGui::PopID();
        break;
      }
      ImGui::Unindent();
    }
    ImGui::PopID();
  }
  if (f->g.variables.empty()) ImGui::TextDisabled("None. Each entity running the graph has its own copy.");
  ImGui::Separator();

  // functions
  ImGui::PushFont(theme::bold(), 0.f);
  ImGui::TextUnformatted("Functions");
  ImGui::PopFont();
  ImGui::SameLine();
  const ImVec2 mid = to_canvas(ImVec2(c0.x + csz.x * 0.4f, c0.y + csz.y * 0.4f));
  if (ImGui::SmallButton(ICON_PLUS "##addfn")) {
    begin_change(*f);
    int k = 1;
    std::string nm;
    do { nm = "Function" + std::to_string(k++); } while (f->g.function(nm));
    f->g.functions.push_back({nm, {}, {}});
    const uint32_t en = f->g.add("FunctionEntry", std::round(mid.x), std::round(mid.y));
    f->g.set_prop(en, "Name", sg::Value::string(nm));
    const uint32_t re = f->g.add("FunctionReturn", std::round(mid.x) + 360.f, std::round(mid.y));
    f->g.set_prop(re, "Name", sg::Value::string(nm));
    f->g.connect(en, "Out", re, "In");
    e.fn_sel = int(f->g.functions.size() - 1);
    changed(*f);
  }
  for (size_t i = 0; i < f->g.functions.size(); ++i) {
    sg::Function& fn = f->g.functions[i];
    ImGui::PushID(int(2000 + i));
    std::string label = fn.name + "(";
    for (size_t k = 0; k < fn.inputs.size(); ++k) label += (k ? ", " : "") + fn.inputs[k].name;
    label += ")";
    if (!fn.outputs.empty()) label += " -> " + std::to_string(fn.outputs.size());
    if (ImGui::Selectable(label.c_str(), e.fn_sel == int(i))) e.fn_sel = e.fn_sel == int(i) ? -1 : int(i);
    if (e.fn_sel == int(i)) {
      ImGui::Indent();
      bool sig = false;
      char buf[64];
      std::snprintf(buf, sizeof buf, "%s", fn.name.c_str());
      if (ImGui::InputText("Name", buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue) && buf[0] && !f->g.function(buf)) {
        begin_change(*f);
        const std::string old = fn.name;
        for (sg::Node& n : f->g.nodes)   // its nodes follow the rename
          if ((n.type == "FunctionEntry" || n.type == "FunctionReturn" || n.type == "CallFunction") && !n.props.empty() && n.props[0].s == old) n.props[0].s = buf;
        fn.name = buf;
        sig = true;
      }
      static const sg::Type kTypes[] = {sg::Type::Bool, sg::Type::Int, sg::Type::Float, sg::Type::Vec3, sg::Type::Entity, sg::Type::String};
      auto pins = [&](std::vector<sg::PinDef>& list, const char* what, int base) {
        ImGui::TextDisabled("%s", what);
        ImGui::SameLine();
        ImGui::PushID(base);
        if (ImGui::SmallButton(ICON_PLUS)) {
          begin_change(*f);
          list.push_back({(base == 0 ? "In" : "Out") + std::to_string(list.size() + 1), sg::Type::Float, sg::Value::number(0)});
          sig = true;
        }
        for (size_t k = 0; k < list.size(); ++k) {
          ImGui::PushID(int(k));
          char pb[48];
          std::snprintf(pb, sizeof pb, "%s", list[k].name.c_str());
          ImGui::SetNextItemWidth(110.f * scale);
          if (ImGui::InputText("##n", pb, sizeof pb, ImGuiInputTextFlags_EnterReturnsTrue) && pb[0]) { begin_change(*f); list[k].name = pb; sig = true; }
          ImGui::SameLine();
          ImGui::SetNextItemWidth(80.f * scale);
          if (ImGui::BeginCombo("##t", sg::type_name(list[k].type))) {
            for (sg::Type t : kTypes)
              if (ImGui::Selectable(sg::type_name(t), t == list[k].type) && t != list[k].type) { begin_change(*f); list[k].type = t; list[k].def = sg::Value::zero(t); sig = true; }
            ImGui::EndCombo();
          }
          ImGui::SameLine();
          if (ImGui::SmallButton(ICON_X)) { begin_change(*f); list.erase(list.begin() + std::ptrdiff_t(k)); sig = true; ImGui::PopID(); break; }
          ImGui::PopID();
        }
        ImGui::PopID();
      };
      pins(fn.inputs, "Parameters", 0);
      pins(fn.outputs, "Results", 1);
      if (ImGui::SmallButton("Entry")) add_node("FunctionEntry", mid, fn.name.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Return")) add_node("FunctionReturn", mid, fn.name.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton("Call")) add_node("CallFunction", mid, fn.name.c_str());
      ImGui::SameLine();
      if (ImGui::SmallButton(ICON_X " Delete")) {
        begin_change(*f);
        f->g.functions.erase(f->g.functions.begin() + std::ptrdiff_t(i));
        f->g.fit_pins();
        e.fn_sel = -1;
        changed(*f);
        ImGui::Unindent();
        ImGui::PopID();
        break;
      }
      if (sig) { f->g.fit_pins(); changed(*f); }
      ImGui::Unindent();
    }
    ImGui::PopID();
  }
  if (f->g.functions.empty()) ImGui::TextDisabled("None. A function is a chain you can call from many places.");
  ImGui::Separator();

  // the selected node
  sg::Node* sn = e.selection.size() == 1 ? f->g.find(e.selection[0]) : nullptr;
  const sg::NodeDef* sd = sn ? f->g.def(*sn) : nullptr;
  if (sn && sd) {
    ImGui::PushFont(theme::bold(), 0.f);
    ImGui::TextUnformatted(title_of(*sn, *sd).c_str());
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0.f);
    ImGui::TextDisabled("%s", sd->help.c_str());
    ImGui::PopTextWrapPos();
    for (size_t i = 0; i < sd->props.size() && i < sn->props.size(); ++i) {
      ImGui::PushID(int(i));
      const bool var_name = (sn->type == "GetVariable" || sn->type == "SetVariable") && sd->props[i].name == "Name";
      const bool fn_name = (sn->type == "FunctionEntry" || sn->type == "FunctionReturn" || sn->type == "CallFunction") && sd->props[i].name == "Name";
      if (fn_name) {   // pick from the graph's functions
        if (ImGui::BeginCombo("Function", sn->props[i].s.c_str())) {
          for (const sg::Function& fn : f->g.functions)
            if (ImGui::Selectable(fn.name.c_str(), fn.name == sn->props[i].s)) {
              begin_change(*f);
              f->g.set_prop(sn->id, "Name", sg::Value::string(fn.name));
              f->g.fit_pins();
              sd = f->g.def(*sn);   // its pins changed
              edited = true;
            }
          ImGui::EndCombo();
        }
      } else if (var_name) {   // pick from the graph's variables
        if (ImGui::BeginCombo("Variable", sn->props[i].s.empty() ? "(choose)" : sn->props[i].s.c_str())) {
          for (const sg::Variable& v : f->g.variables)
            if (ImGui::Selectable(v.name.c_str(), v.name == sn->props[i].s)) { begin_change(*f); sn->props[i].s = v.name; edited = true; }
          ImGui::EndCombo();
        }
      } else {
        edited |= edit_value(sd->props[i].name.c_str(), sn->props[i], sd->props[i].type, on_begin);
      }
      ImGui::PopID();
    }
    for (size_t i = 0; i < sd->inputs.size() && i < sn->inputs.size(); ++i) {
      if (sd->inputs[i].type == sg::Type::Exec) continue;
      ImGui::PushID(int(100 + i));
      if (const sg::Link* l = f->g.link_into(sn->id, uint32_t(i))) {
        const sg::Node* src = f->g.find(l->from);
        ImGui::TextDisabled("%s  <-  %s", sd->inputs[i].name.c_str(), src ? src->type.c_str() : "?");
      } else {
        edited |= edit_value(sd->inputs[i].name.c_str(), sn->inputs[i], sd->inputs[i].type, on_begin);
      }
      ImGui::PopID();
    }
  } else {
    ImGui::TextDisabled(e.selection.empty() ? "Select a node to edit it." : "%zu nodes selected.", e.selection.size());
  }
  if (edited) changed(*f);
  ImGui::Separator();
  if (!f->prog->errors.empty() || !f->prog->warnings.empty()) {
    auto list = [&](const std::vector<sg::Diagnostic>& v, ImVec4 col, const char* icon) {
      for (size_t i = 0; i < v.size(); ++i) {
        const sg::Node* n = f->g.find(v[i].node);
        const std::string l = std::string(icon) + " " + (n ? n->type + ": " : "") + v[i].message + "##d" + std::to_string(i) + icon;
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::PushTextWrapPos(0.f);
        if (ImGui::Selectable(l.c_str(), false) && n) {
          e.selection = {n->id};
          const float nz = e.zoom * scale;
          e.pan = ImVec2(csz.x * 0.5f - (n->x + kNodeW * 0.5f) * nz, csz.y * 0.5f - (n->y + 40.f) * nz);
        }
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
      }
    };
    list(f->prog->errors, ImVec4(0.95f, 0.40f, 0.35f, 1.f), ICON_TRIANGLE_ALERT);
    list(f->prog->warnings, ImVec4(0.95f, 0.75f, 0.25f, 1.f), ICON_INFO);
  } else {
    ImGui::TextDisabled("No errors.");
  }
  ImGui::EndChild();
  ImGui::End();
}

}  // namespace ignis::editor
