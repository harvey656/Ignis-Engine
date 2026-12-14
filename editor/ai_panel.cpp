// The AI panel: the behaviour tree of the selected AIAgent (with live node status while the simulation runs), its blackboard and perception, and a JSON editor for the tree.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "editor/ai_gizmos.h"
#include "editor_ui.h"

namespace ignis::editor {

namespace fs = std::filesystem;

namespace {
constexpr const char* kTemplate = R"({
  "format": "ignis-ai", "version": 1,
  "trees": {
    "guard": {
      "root": {
        "type": "state_machine", "state_key": "state", "initial": "patrol",
        "states": [
          {"name": "patrol",
           "node": {"type": "sequence", "children": [
             {"type": "action", "name": "pick_point", "key": "goal", "radius": 12},
             {"type": "action", "name": "move_to", "key": "goal", "range": 1},
             {"type": "wait", "seconds": 1, "random": 2}]},
           "transitions": [{"to": "chase", "checks": ["visible"]}]},
          {"name": "chase",
           "node": {"type": "action", "name": "move_to", "key": "target", "range": 2},
           "transitions": [{"to": "search", "checks": ["!has_target"]}]},
          {"name": "search",
           "node": {"type": "sequence", "children": [
             {"type": "action", "name": "move_to", "key": "target_pos"},
             {"type": "wait", "seconds": 1}]},
           "transitions": [{"to": "chase", "checks": ["visible"]}, {"to": "patrol", "after": 4}]}
        ]
      }
    }
  }
}
)";
ImVec4 status_colour(ai::Status s) { return s == ai::Status::Running ? ImVec4(0.35f, 0.9f, 0.45f, 1) : s == ai::Status::Success ? ImVec4(0.45f, 0.7f, 1.f, 1) : ImVec4(1.f, 0.45f, 0.4f, 1); }
}  // namespace

std::string EditorUi::ai_document_path(const std::string& file) const {
  if (file.empty()) return {};
  const fs::path p(file);
  if (p.is_absolute()) return file;
  fs::path base = doc_.project_path().empty() ? fs::current_path() : fs::path(doc_.project_path()).parent_path();
  return (base / p).string();
}

void EditorUi::ai_node_ui(const ai::Tree& tree, uint32_t id, const ai::Runner* runner) {
  const ai::Node& n = tree.nodes[id];
  std::string label = ai_node_label(tree, id);
  ai::Runner::NodeInfo info;
  const bool live = runner && runner->tree() == &tree;
  if (live) info = runner->info(id);
  const bool fresh = live && info.stamp + 1 >= runner->ticks() && info.stamp > 0;   // ran on the last tick
  if (n.kind == ai::Kind::StateMachine && live) label += "  [" + runner->state_name(id) + "]";
  ImGui::PushID(int(id));
  const bool leaf = n.children.empty();
  ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
  if (leaf) fl |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
  if (fresh) ImGui::PushStyleColor(ImGuiCol_Text, status_colour(info.last));
  else if (live) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.6f, 0.62f, 1));
  const bool open = ImGui::TreeNodeEx("##n", fl, "%s", label.c_str());
  if (fresh || live) ImGui::PopStyleColor();
  if (ImGui::IsItemHovered() && n.kind == ai::Kind::Action) {
    ImGui::SetTooltip("%s", n.args.dump(0).c_str());
  }
  if (open && !leaf) {
    if (n.kind == ai::Kind::StateMachine) {
      for (size_t i = 0; i < n.states.size(); ++i) {
        const bool current = live && runner->info(id).state == i;
        ImGui::PushID(int(i) + 1000);
        ImGui::TextColored(current ? ImVec4(1, 0.8f, 0.2f, 1) : ImVec4(0.7f, 0.7f, 0.75f, 1), "%s state \"%s\"", current ? ">" : " ", n.states[i].name.c_str());
        ImGui::Indent();
        ai_node_ui(tree, n.states[i].node, runner);
        ImGui::Unindent();
        ImGui::PopID();
      }
    } else {
      for (uint32_t c : n.children) ai_node_ui(tree, c, runner);
    }
    ImGui::TreePop();
  }
  ImGui::PopID();
}

void EditorUi::ai_panel() {
  if (!ImGui::Begin(panel_id("AI").c_str())) { ImGui::End(); return; }
  const bool locked = doc_.locked();
  const uint64_t uid = doc_.primary();
  const Entity e = uid ? doc_.find(uid) : Entity{};
  if (!e.valid()) { ImGui::TextWrapped("Select an entity. An AIAgent runs a behaviour tree / state machine from an AI document (.ignisai); AIPerception gives it sight and hearing; AITarget marks what it can perceive."); ImGui::End(); return; }
  ai_.set_base_dir(doc_.project_path().empty() ? fs::current_path().string() : fs::path(doc_.project_path()).parent_path().string());

  ImGui::BeginDisabled(locked && !doc_.simulating());
  if (!doc_.world.has<ai::AIAgent>(e)) {
    ImGui::TextWrapped("This entity has no AIAgent.");
    if (ImGui::Button("Add AIAgent")) {
      doc_.add_component(uid, doc_.ai.agent);
      ai::AIAgent a;
      std::strcpy(a.file, "ai/guard.ignisai"); std::strcpy(a.tree, "guard");
      doc_.set_component(uid, doc_.ai.agent, &a);
    }
  }
  ImGui::SameLine();
  if (!doc_.world.has<ai::AIPerception>(e) && ImGui::Button("Add AIPerception")) doc_.add_component(uid, doc_.ai.perception);
  ImGui::SameLine();
  if (!doc_.world.has<ai::AITarget>(e) && ImGui::Button("Add AITarget")) doc_.add_component(uid, doc_.ai.target);
  ImGui::EndDisabled();

  ai::AIAgent* agent = doc_.world.get<ai::AIAgent>(e);
  if (!agent) { ImGui::End(); return; }
  ImGui::Separator();
  const std::string file = agent->file;
  const std::string path = ai_document_path(file);
  ai::Document* docp = ai_.document(file);
  if (file != ai_loaded_file_) {   // a new document name: use the one already in memory, else read the file
    ai_loaded_file_ = file;
    ai_doc_error_.clear();
    if (!docp && !file.empty()) { ai_.load_document(file, &ai_doc_error_); docp = ai_.document(file); }
    ai_edit_key_.clear();
  }
  ImGui::Text("Document: %s", file.empty() ? "(none)" : file.c_str());
  ImGui::SameLine();
  if (ImGui::SmallButton("Reload")) { ai_doc_error_.clear(); ai_.load_document(file, &ai_doc_error_); docp = ai_.document(file); ai_edit_key_.clear(); }
  ImGui::SameLine();
  if (ImGui::SmallButton("New from template")) {
    const std::string target = file.empty() ? ai_document_path("ai/guard.ignisai") : path;
    std::error_code ec;
    fs::create_directories(fs::path(target).parent_path(), ec);
    if (fs::exists(target)) error("ai: " + target + " already exists");
    else {
      std::ofstream(target) << kTemplate;
      if (file.empty()) { std::strcpy(agent->file, "ai/guard.ignisai"); std::strcpy(agent->tree, "guard"); }
      ai_loaded_file_ = "\x01";   // load it next frame
      log("ai: wrote " + target);
    }
  }
  if (!ai_doc_error_.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", ai_doc_error_.c_str());
  if (!docp) { ImGui::TextDisabled("Load a document to see its trees."); ImGui::End(); return; }

  // tree choice
  const std::vector<std::string> names = docp->names();
  if (ImGui::BeginCombo("Tree", agent->tree[0] ? agent->tree : "(choose)")) {
    for (const std::string& nm : names) if (ImGui::Selectable(nm.c_str(), nm == agent->tree)) { std::snprintf(agent->tree, sizeof agent->tree, "%s", nm.c_str()); ai_edit_key_.clear(); }
    ImGui::EndCombo();
  }
  const ai::Tree* tree = docp->find(agent->tree);
  if (!tree) { ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "no tree '%s' in this document", agent->tree); ImGui::End(); return; }
  const ai::Runner* runner = doc_.simulating() ? ai_.runner(e) : nullptr;
  if (doc_.simulating()) ImGui::Text("Status: %s   ticks: %u", ai::status_name(ai::Status(agent->status)), agent->ticks);

  if (ImGui::CollapsingHeader("Behaviour tree", ImGuiTreeNodeFlags_DefaultOpen)) ai_node_ui(*tree, tree->root, runner);

  if (ImGui::CollapsingHeader("Blackboard", ImGuiTreeNodeFlags_DefaultOpen)) {
    const ai::Blackboard* bb = doc_.simulating() ? ai_.blackboard(e) : nullptr;
    const ai::Blackboard& shown = bb ? *bb : tree->defaults;
    if (!bb) ImGui::TextDisabled("(initial values: play the simulation to see the live blackboard)");
    if (ImGui::BeginTable("##bb", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
      for (const auto& kv : shown.all()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn(); ImGui::TextUnformatted(kv.first.c_str());
        ImGui::TableNextColumn(); ImGui::TextUnformatted(kv.second.describe().c_str());
      }
      ImGui::EndTable();
    }
  }
  if (const ai::AIPerception* p = doc_.world.get<ai::AIPerception>(e)) {
    if (ImGui::CollapsingHeader("Perception")) {
      ImGui::Text("sees target: %s   remembered: %s", p->visible ? "yes" : "no", p->target.valid() ? "yes" : "no");
      if (p->target.valid()) ImGui::Text("last seen (%.1f, %.1f, %.1f), %.1f m away, %.1f s ago", p->last_seen[0], p->last_seen[1], p->last_seen[2], p->distance, p->since_seen);
      ImGui::Text("heard: %s", p->since_heard >= 0 ? "yes" : "no");
    }
  }

  if (ImGui::CollapsingHeader("Edit tree (JSON)")) {
    const std::string key = file + "|" + agent->tree;
    if (ai_edit_key_ != key) { ai_edit_key_ = key; const std::string text = tree->source.dump(2); ai_edit_buf_.assign(text.begin(), text.end()); ai_edit_buf_.resize(std::max<size_t>(text.size() * 2 + 4096, 8192), 0); ai_edit_error_.clear(); }
    ImGui::InputTextMultiline("##src", ai_edit_buf_.data(), ai_edit_buf_.size(), ImVec2(-1, ImGui::GetTextLineHeight() * 18));
    if (ImGui::Button("Apply")) { std::string err; if (!ai_apply_tree(file, agent->tree, ai_edit_buf_.data(), &err)) ai_edit_error_ = err; else { ai_edit_error_.clear(); log(std::string("ai: applied tree '") + agent->tree + "'"); } }
    ImGui::SameLine();
    if (ImGui::Button("Revert")) ai_edit_key_.clear();
    ImGui::SameLine();
    if (ImGui::Button("Save document")) {
      std::string err;
      if (ai_save_document(file, &err)) log("ai: saved " + path); else error("ai: " + err);
    }
    if (!ai_edit_error_.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "%s", ai_edit_error_.c_str());
  }
  ImGui::End();
}

bool EditorUi::ai_apply_tree(const std::string& file, const std::string& tree, const std::string& json_text, std::string* error) {
  ai::Document* cur = ai_.document(file);
  if (!cur) { if (error) *error = "no document loaded"; return false; }
  json::Value v;
  try { v = json::Value::parse(json_text); }
  catch (const json::ParseError& e) { if (error) *error = std::string("JSON: ") + e.what(); return false; }
  ai::Document next = *cur;
  if (!next.set_tree(tree, v, error)) return false;
  ai_.set_document(file, std::move(next));   // bumps the generation: running agents rebind to the new tree
  ai_edit_key_.clear();
  return true;
}

bool EditorUi::ai_save_document(const std::string& file, std::string* error) {
  const ai::Document* cur = ai_.document(file);
  if (!cur || file.empty()) { if (error) *error = "no document to save"; return false; }
  const std::string path = ai_document_path(file);
  std::error_code ec;
  fs::create_directories(fs::path(path).parent_path(), ec);
  std::ofstream f(path, std::ios::binary);
  if (!f) { if (error) *error = "cannot write " + path; return false; }
  f << cur->to_json().dump(2) << "\n";
  return bool(f);
}

}  // namespace ignis::editor
