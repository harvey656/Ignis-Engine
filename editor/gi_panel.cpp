// The Lumina GI panel (Lighting workspace, docs/GLOBAL_ILLUMINATION.md): the scene's GiVolume at a glance (probes, levels, time), the project's GI quality,
// a rebuild button and the probe view in the viewport. The volume's own settings are edited in the Inspector.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "editor_icons.h"
#include "editor_ui.h"
#include "gi/gi_component.h"
#include "theme.h"

namespace ignis::editor {

namespace {
// a dim line that wraps at the panel's edge instead of running past it
void gi_text_dim(const char* fmt, ...) IM_FMTARGS(1);
void gi_text_dim(const char* fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextWrapped("%s", buf);
  ImGui::PopStyleColor();
}
}  // namespace

Entity EditorUi::scene_gi_volume() const {
  Entity found;
  const_cast<World&>(doc_.world).each<GiVolume>([&](Entity e, GiVolume&) {
    if (!found.valid()) found = e;
  });
  return found;
}

uint64_t EditorUi::add_gi_volume() {
  // around the scene's meshes (their world bounds), probes about a sixth of the largest side apart
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  doc_.world.each<MeshRenderer, WorldMatrix>([&](Entity e, MeshRenderer& mr, WorldMatrix& wm) {
    if (mr.mesh >= doc_.assets.meshes.size() || doc_.world.has<EditorHidden>(e)) return;
    for (const Vertex& v : doc_.assets.meshes[mr.mesh].vertices) {
      float w[3];
      for (int r = 0; r < 3; ++r) w[r] = wm.m.m[r] * v.pos[0] + wm.m.m[4 + r] * v.pos[1] + wm.m.m[8 + r] * v.pos[2] + wm.m.m[12 + r];
      for (int a = 0; a < 3; ++a) {
        lo[a] = std::min(lo[a], w[a]);
        hi[a] = std::max(hi[a], w[a]);
      }
    }
  });
  GiVolume g;
  Transform t;
  if (lo[0] <= hi[0]) {
    float big = 0.f;
    for (int a = 0; a < 3; ++a) {
      g.size[a] = std::clamp(hi[a] - lo[a], 1.f, 512.f);
      t.position[a] = (lo[a] + hi[a]) * 0.5f;
      big = std::max(big, g.size[a]);
    }
    g.spacing = std::clamp(big / 6.f, 0.5f, 8.f);
  }
  const uint64_t u = doc_.create_entity("Lumina GI", 0, &t);
  const ComponentId id = doc_.world.component<GiVolume>();
  doc_.add_component(u, id);
  doc_.set_component(u, id, &g);
  doc_.select_only({u});
  char msg[128];
  std::snprintf(msg, sizeof msg, "added a GI volume: %.1f x %.1f x %.1f m, probes %.2f m apart", double(g.size[0]), double(g.size[1]), double(g.size[2]), double(g.spacing));
  log(msg);
  return u;
}

void EditorUi::gi_panel() {
  if (!ImGui::Begin(panel_id("Lumina GI").c_str())) { ImGui::End(); return; }
  const bool locked = doc_.locked();
  const Entity e = scene_gi_volume();
  if (!e.valid()) {
    ImGui::TextWrapped("No GI volume in the scene. A GiVolume fills a box with light probes that trace the scene, so surfaces get light bounced off "
                       "their surroundings (and rough surfaces reflect it) instead of a flat ambient.");
    ImGui::BeginDisabled(locked);
    if (ImGui::Button(ICON_SPARKLES "  Add GI volume")) add_gi_volume();
    ImGui::EndDisabled();
    ImGui::End();
    return;
  }
  ProjectSettings::Rendering& ps = project_.rendering;
  const GiSystem::Stats& st = gi_.stats();
  const GiVolume* vol = doc_.world.get<GiVolume>(e);
  if (ImGui::Button(ICON_BOX "  Select volume")) doc_.select_only({doc_.uid_of(e)});
  ImGui::SameLine();
  if (ImGui::Button(ICON_REFRESH_CW "  Rebuild probes")) {   // after big changes: forget the light and trace again
    gi_.reset();
    log("GI probes rebuilt");
  }
  if (!ps.gi) {
    ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1.f), "GI is off in Project Settings (Effects > Lumina GI).");
  } else if (vol && !vol->enabled) {
    ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.3f, 1.f), "The volume is disabled (enabled = 0).");
  } else if (gi_.frame()) {
    ImGui::Text("%u probes in %u level%s, %u in use", st.probes, st.levels, st.levels == 1 ? "" : "s", st.active_probes);
    gi_text_dim("%zu triangles traced, %u scene builds; %u probes last frame in %.1f ms", st.triangles, st.scene_builds, st.last_probes, double(st.last_ms));
    gi_text_dim("%llu probe updates, %u relocated, %u scrolled in; reflections %s", (unsigned long long)st.probe_updates, st.relocated, st.scrolled,
                        st.reflections ? "on" : "off");
  }
  ImGui::SeparatorText("Project");
  bool on = ps.gi;
  if (ImGui::Checkbox("Lumina GI", &on)) {
    ps.gi = on;
    project_settings_changed();
  }
  static const char* const kQuality[] = {"Low", "Medium", "High", "Epic"};
  int q = int(std::min(ps.gi_quality, 3u));
  if (ImGui::Combo("Quality", &q, kQuality, 4)) {
    ps.gi_quality = uint32_t(q);
    project_settings_changed();
  }
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Low: half the rays and probe updates, two levels at most, no rough reflections.\nMedium: three quarters. High: as the volume asks.\n"
                      "Epic: 1.5 x the rays, twice the probe updates.");
  ImGui::SeparatorText("Probe view");
  ImGui::Checkbox("Show probes", &show_gi_probes_);
  const int levels = std::max(1, int(st.levels));
  if (levels > 1) ImGui::SliderInt("Level", &gi_probe_level_, 0, levels - 1);
  ImGui::SliderFloat("Dot size", &gi_probe_size_, 2.f, 12.f, "%.0f px");
  if (show_gi_probes_) gi_text_dim("%zu probes in view: colour = light held, red ring = inside geometry, grey = not traced yet", gi_probes_drawn_);
  ImGui::End();
}

}  // namespace ignis::editor
