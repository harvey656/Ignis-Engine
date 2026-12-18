// The editor's "Materials" panel: every material of the project (the built-ins and the ones imported glTF files bring) with its factors and flags editable.
// Edits go through Document::set_material_look (undoable, saved in the project as overrides); textures are shown but not edited here.
#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "editor_ui.h"

namespace ignis::editor {

namespace fs = std::filesystem;

namespace {
// How many mesh renderers use material `index` directly (a MeshRenderer with no material uses its mesh's submesh materials, counted separately).
uint32_t users_of(Document& doc, uint32_t index) {
  uint32_t n = 0;
  doc.world.each<MeshRenderer>([&](Entity, MeshRenderer& mr) {
    if (mr.material == index) { ++n; return; }
    if (mr.material == kNoAsset && mr.mesh < doc.assets.meshes.size())
      for (const SubMesh& s : doc.assets.meshes[mr.mesh].submeshes) if (s.material == index) { ++n; return; }
  });
  return n;
}
}  // namespace

// The material the selected entity is drawn with (its MeshRenderer's, or its mesh's first submesh's), or ~0u.
uint32_t EditorUi::selected_material() const {
  for (uint64_t uid : doc_.selection()) {
    const Entity e = doc_.find(uid);
    const MeshRenderer* mr = e.valid() ? doc_.world.get<MeshRenderer>(e) : nullptr;
    if (!mr) continue;
    if (mr->material != kNoAsset && mr->material < doc_.assets.materials.size()) return mr->material;
    if (mr->mesh < doc_.assets.meshes.size())
      for (const SubMesh& s : doc_.assets.meshes[mr->mesh].submeshes) if (s.material < doc_.assets.materials.size()) return s.material;
  }
  return ~0u;
}

void EditorUi::material_panel() {
  if (!ImGui::Begin(panel_id("Materials").c_str())) { ImGui::End(); return; }
  const uint32_t count = uint32_t(doc_.assets.materials.size());
  if (count == 0) { ImGui::TextDisabled("No materials."); ImGui::End(); return; }
  if (material_sel_ >= count) material_sel_ = 0;
  if (ImGui::Button("Use selection's material")) { const uint32_t m = selected_material(); if (m != ~0u) material_sel_ = m; }
  ImGui::SameLine();
  ImGui::TextDisabled("%zu edited", doc_.material_overrides());
  ImGui::Separator();

  ImGui::BeginChild("##matlist", ImVec2(190.f, 0.f), true);
  for (uint32_t i = 0; i < count; ++i) {
    const MaterialData& m = doc_.assets.materials[i];
    ImGui::ColorButton(("##sw" + std::to_string(i)).c_str(), ImVec4(m.base_color[0], m.base_color[1], m.base_color[2], 1.f), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker, ImVec2(14, 14));
    ImGui::SameLine();
    char label[64];
    std::snprintf(label, sizeof label, "Material %u##m%u", i, i);
    if (ImGui::Selectable(label, material_sel_ == i)) material_sel_ = i;
  }
  ImGui::EndChild();
  ImGui::SameLine();

  ImGui::BeginChild("##matedit");
  const uint32_t idx = material_sel_;
  MaterialLook look = look_of(doc_.assets.materials[idx]);
  const MaterialData& md = doc_.assets.materials[idx];
  ImGui::Text("Material %u  (%u users)", idx, users_of(doc_, idx));
  bool changed = false, instant = false;
  // continuous widgets share one undo step per drag
  auto track = [&](bool edited) {
    if (ImGui::IsItemActivated()) doc_.begin_edit("Edit material " + std::to_string(idx));
    if (edited) { changed = true; if (!doc_.in_edit()) instant = true; }
    if (ImGui::IsItemDeactivated() && doc_.in_edit()) { doc_.set_material_look(idx, look); doc_.end_edit(); changed = false; }
  };
  track(ImGui::ColorEdit4("Base color", look.base_color, ImGuiColorEditFlags_Float));
  track(ImGui::SliderFloat("Metallic", &look.metallic, 0.f, 1.f));
  track(ImGui::SliderFloat("Roughness", &look.roughness, 0.f, 1.f));
  track(ImGui::ColorEdit3("Emissive", look.emissive, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR));
  if (md.normal_texture >= 0) track(ImGui::SliderFloat("Normal scale", &look.normal_scale, 0.f, 4.f));
  if (md.occlusion_texture >= 0) track(ImGui::SliderFloat("Occlusion strength", &look.occlusion_strength, 0.f, 1.f));
  int alpha = int(look.alpha);
  const char* alphas[] = {"Opaque", "Mask", "Blend"};
  if (ImGui::Combo("Alpha", &alpha, alphas, 3)) { look.alpha = uint32_t(alpha); changed = instant = true; }
  if (look.alpha == 1) track(ImGui::SliderFloat("Alpha cutoff", &look.alpha_cutoff, 0.f, 1.f));
  bool unlit = look.unlit != 0, two = look.double_sided != 0;
  if (ImGui::Checkbox("Unlit", &unlit)) { look.unlit = unlit; changed = instant = true; }
  if (ImGui::Checkbox("Double sided", &two)) { look.double_sided = two; changed = instant = true; }
  if (changed) {
    if (doc_.in_edit()) doc_.set_material_look(idx, look);   // mid-drag: lands in the open session
    else if (instant) doc_.set_material_look(idx, look);
  }
  if (md.graph >= 0 && size_t(md.graph) < doc_.assets.material_graphs.size()) instance_params(idx);
  ImGui::Separator();
  auto tex = [&](const char* what, int t) { if (t >= 0) ImGui::TextDisabled("%s: texture %d", what, t); };
  tex("Base color", md.texture); tex("Metallic / roughness", md.mr_texture); tex("Normal", md.normal_texture); tex("Occlusion", md.occlusion_texture); tex("Emissive", md.emissive_texture);
  if (md.texture < 0 && md.mr_texture < 0 && md.normal_texture < 0 && md.occlusion_texture < 0 && md.emissive_texture < 0) ImGui::TextDisabled("No textures.");
  ImGui::EndChild();
  ImGui::End();
}

// The parameters of the graph material `idx` uses, for this material only: it is one instance of the graph (docs/MATERIALS.md#instances).
void EditorUi::instance_params(uint32_t idx) {
  const MaterialData& md = doc_.assets.materials[idx];
  const MaterialGraphAsset& ga = doc_.assets.material_graphs[size_t(md.graph)];
  ImGui::Separator();
  ImGui::TextDisabled("Graph: %s", fs::path(ga.name).stem().string().c_str());
  if (!ga.compiled.ok) { ImGui::TextColored(ImVec4(0.95f, 0.4f, 0.35f, 1.f), "The graph has errors: drawn as the plain material."); return; }
  if (ga.compiled.params.empty()) { ImGui::TextDisabled("The graph has no parameters."); return; }
  const bool custom = !md.graph_params.empty() || !md.graph_textures.empty();
  ImGui::SameLine();
  ImGui::BeginDisabled(!custom);
  if (ImGui::SmallButton("Reset to graph")) doc_.reset_material_params(idx);
  ImGui::EndDisabled();
  for (const matgraph::Param& p : ga.compiled.params) {
    ImGui::PushID(p.name.c_str());
    if (p.kind == matgraph::ParamKind::Texture) {
      auto it = md.graph_textures.find(p.name);
      std::string cur = it != md.graph_textures.end() ? it->second : std::string();
      char buf[512];
      std::snprintf(buf, sizeof buf, "%s", cur.c_str());
      ImGui::SetNextItemWidth(-90.f * ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi);
      if (ImGui::InputTextWithHint("##path", p.texture.empty() ? "(white)" : p.texture.c_str(), buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue))
        doc_.set_material_texture(idx, p.name, buf);
      ImGui::SameLine();
      if (ImGui::SmallButton("...")) {
        const std::string name = p.name;
        dialog_.open(FileDialog::Mode::Open, "Texture for " + name, files_.dir(), {".png", ".jpg", ".jpeg", ".tga", ".dds", ".ktx2", ".psd", ".bmp"}, "",
                     [this, idx, name](const std::string& path) { doc_.set_material_texture(idx, name, path); });
      }
      ImGui::SameLine();
      ImGui::TextUnformatted(p.name.c_str());
      if (!cur.empty()) { ImGui::SameLine(); if (ImGui::SmallButton("x")) doc_.set_material_texture(idx, p.name, ""); }
    } else {
      float v[4];
      if (!get_graph_param(doc_.assets, idx, p.name, v)) { ImGui::PopID(); continue; }
      const bool edited = p.kind == matgraph::ParamKind::Vector ? ImGui::ColorEdit4(p.name.c_str(), v, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)
                                                                : ImGui::DragFloat(p.name.c_str(), v, 0.01f);
      if (ImGui::IsItemActivated()) doc_.begin_edit("Edit material " + std::to_string(idx));
      if (edited) doc_.set_material_param(idx, p.name, v);
      if (ImGui::IsItemDeactivated() && doc_.in_edit()) doc_.end_edit();
    }
    ImGui::PopID();
  }
}

}  // namespace ignis::editor
