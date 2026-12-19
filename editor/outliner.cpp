// Outliner helpers (docs/EDITOR.md#outliner): a type icon per entity, and the eye (hide in the viewport) and lock (not selectable in the
// viewport) toggles. Both are editor state, kept by uid for this session, never saved; a hidden or locked parent covers its children.
#include "editor_ui.h"

#include <imgui_internal.h>

#include "ai/ai_scene.h"
#include "gi/gi_component.h"
#include "physics/character.h"
#include "sky/sky.h"
#include "sky/weather.h"
#include "terrain/wind.h"
#include "audio/audio_scene.h"
#include "editor_icons.h"
#include "nav/nav_scene.h"
#include "physics/physics.h"
#include "terrain/scatter.h"
#include "terrain/terrain.h"
#include "terrain/voxel.h"
#include "terrain/water.h"
#include "theme.h"
#include "vfx/vfx_scene.h"

namespace ignis::editor {

const char* EditorUi::entity_icon(uint64_t uid) {
  World& w = doc_.world;
  const Entity e = doc_.find(uid);
  if (!e.valid()) return ICON_BOX;
  if (doc_.is_prefab_root(uid)) return ICON_PUZZLE;
  if (const Light* l = w.get<Light>(e)) return l->type == uint32_t(LightType::Directional) ? ICON_SUN : ICON_LIGHTBULB;
  if (w.has<Camera>(e)) return ICON_VIDEO;
  if (w.has<terrain::Terrain>(e) || w.has<terrain::VoxelTerrain>(e)) return ICON_MOUNTAIN_SNOW;
  if (w.has<terrain::Water>(e)) return ICON_WAVES;
  if (w.has<terrain::Scatter>(e)) return ICON_TREES;
  if (w.has<vfx::ParticleEmitter>(e)) return ICON_SPARKLES;
  if (w.has<audio::AudioSource>(e) || w.has<audio::ReverbZone>(e)) return ICON_VOLUME_2;
  if (w.has<ai::AIAgent>(e) || w.has<nav::NavAgent>(e)) return ICON_USER;
  if (w.has<CharacterController>(e)) return ICON_PERSON_STANDING;
  if (w.has<sky::Sky>(e) || w.has<sky::Weather>(e)) return ICON_CLOUD_SUN;
  if (w.has<terrain::Wind>(e)) return ICON_WIND;
  if (w.has<GiVolume>(e)) return ICON_SPARKLES;
  if (w.has<SkinRef>(e)) return ICON_BONE;
  if (w.has<MeshRenderer>(e)) return ICON_BOX;
  if (w.has<brush::Brush>(e)) return ICON_HAMMER;
  if (w.has<Collider>(e)) return ICON_SHIELD;
  return ICON_MOVE_3D;   // an empty: only a transform
}

bool EditorUi::hidden(uint64_t uid) const {
  for (uint64_t a = uid; a != 0; a = doc_.parent_of(a))
    if (hidden_.count(a)) return true;
  return false;
}

bool EditorUi::locked(uint64_t uid) const {
  for (uint64_t a = uid; a != 0; a = doc_.parent_of(a))
    if (locked_.count(a)) return true;
  return false;
}

// Puts the EditorHidden tag on exactly the entities hidden() covers (undo, paste and reloads make new entities, so this runs every frame).
void EditorUi::sync_hidden() {
  World& w = doc_.world;
  std::vector<Entity> drop;
  w.each<EditorHidden>([&](Entity e, EditorHidden&) {
    if (w.has<brush::BrushSurface>(e)) return;   // below
    const uint64_t u = doc_.uid_of(e);
    if (!u || !hidden(u)) drop.push_back(e);
  });
  for (Entity e : drop) w.remove<EditorHidden>(e);
  {   // a brush's generated surface hides with the brush
    std::vector<Entity> on, off;
    w.each<brush::BrushSurface>([&](Entity e, brush::BrushSurface& bs) {
      const uint64_t u = doc_.uid_of(bs.brush);
      const bool want = u && hidden(u);
      if (want && !w.has<EditorHidden>(e)) on.push_back(e);
      else if (!want && w.has<EditorHidden>(e)) off.push_back(e);
    });
    for (Entity e : on) w.add(e, EditorHidden{});
    for (Entity e : off) w.remove<EditorHidden>(e);
  }
  if (hidden_.empty()) return;
  for (uint64_t u : doc_.all_uids()) {
    const Entity e = doc_.find(u);
    if (e.valid() && hidden(u) && !w.has<EditorHidden>(e)) w.add(e, EditorHidden{});
  }
  for (auto it = hidden_.begin(); it != hidden_.end();) it = doc_.find(*it).valid() ? std::next(it) : hidden_.erase(it);
  for (auto it = locked_.begin(); it != locked_.end();) it = doc_.find(*it).valid() ? std::next(it) : locked_.erase(it);
}

void EditorUi::set_hidden(uint64_t uid, bool on) {
  if (on) hidden_.insert(uid); else hidden_.erase(uid);
}
void EditorUi::set_locked(uint64_t uid, bool on) {
  if (on) locked_.insert(uid); else locked_.erase(uid);
}

// The eye and lock at the right end of an outliner row (the row was drawn with AllowOverlap). Only the entity's own state toggles; an
// inherited state shows dimmed.
void EditorUi::outliner_toggles(uint64_t uid) {
  const float bw = ImGui::GetFrameHeight();
  const float right = ImGui::GetWindowContentRegionMax().x;
  ImGui::SameLine(right - bw * 2.f);
  const bool own_h = hidden_.count(uid) != 0, inh_h = !own_h && hidden(uid);
  const bool own_l = locked_.count(uid) != 0, inh_l = !own_l && locked(uid);
  const bool row_hovered = ImGui::IsMouseHoveringRect(ImVec2(ImGui::GetWindowPos().x, ImGui::GetCursorScreenPos().y),
                                                      ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowWidth(), ImGui::GetCursorScreenPos().y + bw));
  auto toggle = [&](const char* id, const char* icon, bool on_own, bool inherited, bool show_always, const char* tip) {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, on_own ? theme::accent() : inherited ? theme::text_dim() : (show_always || row_hovered) ? theme::text_dim() : IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, ImGui::GetStyle().FramePadding.y));
    const bool pressed = ImGui::Button((std::string(icon) + id).c_str(), ImVec2(bw, 0));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tip);
    return pressed;
  };
  if (toggle("##eye", own_h || inh_h ? ICON_EYE_OFF : ICON_EYE, own_h, inh_h, true, own_h ? "Show in the viewport" : inh_h ? "Hidden with its parent" : "Hide in the viewport"))
    set_hidden(uid, !own_h);
  ImGui::SameLine(0, 0);
  if (toggle("##lock", own_l || inh_l ? ICON_LOCK : ICON_LOCK_OPEN, own_l, inh_l, false,
             own_l ? "Unlock: selectable in the viewport again" : inh_l ? "Locked with its parent" : "Lock: not selectable in the viewport"))
    set_locked(uid, !own_l);
}

}  // namespace ignis::editor
