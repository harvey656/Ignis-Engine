// Layers & Rendering Passes panel (docs/EDITOR.md#layers--rendering-passes): which passes the viewport ran last frame, with their
// switches, and a placeholder for named layers (one "Default" layer holds every entity until layers arrive in a later version).
#include "editor_ui.h"

#include <cstdio>

#include "editor_icons.h"
#include "theme.h"

namespace ignis::editor {

void EditorUi::layers_panel() {
  if (!ImGui::Begin(panel_id("Layers").c_str())) { ImGui::End(); return; }

  // ---- layers (stub) ----
  ImGui::PushFont(theme::bold(), 0.f);
  ImGui::TextUnformatted(ICON_LAYERS "  Layers");
  ImGui::PopFont();
  if (ImGui::BeginTable("##layers", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH)) {
    ImGui::TableSetupColumn("##eye", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
    ImGui::TableSetupColumn("Layer", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##n", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("0000 entities").x);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(hidden_.empty() ? ICON_EYE : ICON_EYE_OFF);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(hidden_.empty() ? "Everything is visible" : "Some entities are hidden in the outliner");
    ImGui::TableNextColumn();
    ImGui::TextUnformatted("Default");
    ImGui::TableNextColumn();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%zu entities", doc_.world.entity_count());
    ImGui::EndTable();
  }
  ImGui::PushStyleColor(ImGuiCol_Text, theme::text_dim());
  ImGui::TextWrapped("Named layers come in a later version. Hide and lock entities with the outliner's eye and lock toggles.");
  ImGui::PopStyleColor();
  if (!hidden_.empty() || !locked_.empty()) {
    if (ImGui::SmallButton(ICON_EYE "  Show all")) hidden_.clear();
    ImGui::SameLine();
    if (ImGui::SmallButton(ICON_LOCK_OPEN "  Unlock all")) locked_.clear();
  }

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();

  // ---- rendering passes ----
  ImGui::PushFont(theme::bold(), 0.f);
  ImGui::TextUnformatted(ICON_SHAPES "  Rendering passes");
  ImGui::PopFont();
  const bool prepass = stats_.ssao || stats_.taa || stats_.dof;
  char shadow[64], opaque[48], blend[32], parts[32], lights[32], post[32];
  std::snprintf(shadow, sizeof shadow, "%u tiles, %u draws", stats_.shadow_tiles, stats_.shadow_draws);
  std::snprintf(opaque, sizeof opaque, "%u draws, %u culled", stats_.opaque, stats_.culled);
  std::snprintf(blend, sizeof blend, "%u draws", stats_.blend);
  std::snprintf(parts, sizeof parts, "%u particles", stats_.particles);
  std::snprintf(lights, sizeof lights, "%u lights", stats_.lights);
  std::snprintf(post, sizeof post, "%u passes", stats_.post_passes);
  struct Pass {
    const char* icon;
    const char* name;
    bool* toggle;     // null: always on, or decided by the scene
    bool ran;
    const char* detail;
  };
  const Pass passes[] = {
      {ICON_SUN, "Shadows", &shadows_, stats_.shadow, shadow},
      {ICON_LAYERS, "Depth pre-pass", nullptr, prepass, prepass ? "SSAO, TAA, DoF" : "not needed"},
      {ICON_CLOUD_FOG, "Ambient occlusion", &render_.ssao, stats_.ssao, nullptr},
      {ICON_BOX, "Opaque", nullptr, stats_.opaque > 0, opaque},
      {ICON_LIGHTBULB, "Lighting", nullptr, true, lights},
      {ICON_GLOBE, "Image-based light", nullptr, stats_.ibl, stats_.ibl ? "HDR sky" : "no HDR sky"},
      {ICON_DROPLETS, "Transparent", nullptr, stats_.blend > 0, blend},
      {ICON_SPARKLES, "Particles", nullptr, stats_.particles > 0, parts},
      {ICON_SPARKLES, "Bloom", &render_.bloom, stats_.bloom, nullptr},
      {ICON_CAMERA, "Depth of field", &render_.dof, stats_.dof, nullptr},
      {ICON_FILM, "Temporal AA", &render_.taa, stats_.taa, nullptr},
      {ICON_PALETTE, "Tone mapping", nullptr, true, post},
      {ICON_GRID_3X3, "Grid", &show_grid_, show_grid_, nullptr},
      {ICON_SQUARE_DASHED_MOUSE_POINTER, "Overlays", &show_overlays_, show_overlays_, nullptr},
  };
  if (ImGui::BeginTable("##passes", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
    ImGui::TableSetupColumn("##on", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
    ImGui::TableSetupColumn("##icon", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 1.2f);
    ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("##state", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 1.2f);
    for (const Pass& p : passes) {
      ImGui::PushID(p.name);
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      if (p.toggle) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.f, 1.f));
        ImGui::Checkbox("##on", p.toggle);
        ImGui::PopStyleVar();
      }
      ImGui::TableNextColumn();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(p.ran ? theme::accent() : theme::text_dim()), "%s", p.icon);
      ImGui::TableNextColumn();
      if (p.ran) ImGui::TextUnformatted(p.name);
      else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%s", p.name);
      if (p.detail) {
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(theme::text_dim()), "%s", p.detail);
      }
      ImGui::TableNextColumn();
      ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(p.ran ? theme::col(0.35f, 0.8f, 0.45f) : theme::text_dim()), "%s",
                         p.ran ? ICON_CIRCLE_CHECK : ICON_MINUS);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip(p.ran ? "Ran last frame" : "Did not run last frame");
      ImGui::PopID();
    }
    ImGui::EndTable();
  }
  ImGui::PushStyleColor(ImGuiCol_Text, theme::text_dim());
  ImGui::TextWrapped("Pass settings live under View > Rendering.");
  ImGui::PopStyleColor();
  ImGui::End();
}

}  // namespace ignis::editor
