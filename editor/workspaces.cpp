#include "workspaces.h"

#include "editor_icons.h"

namespace ignis::editor {

namespace {
// clang-format off
const Workspace kWorkspaces[kWorkspaceCount] = {
  {"level_design", "Level Design", ICON_MAP, false, "Build the scene: place, transform and edit entities",
   {"Hierarchy"}, {"Inspector", "Layers"}, {"Assets", "Meshes", "Materials", "Console"}, {"Viewport"}, 0.19f, 0.25f, 0.27f},
  {"material_graph", "Material Graph", ICON_WORKFLOW, false,
   "Build materials from nodes (.igmat): links, parameters and errors per node; the viewport previews them live",
   {"Materials"}, {"Viewport"}, {"Console"}, {"Material Graph"}, 0.22f, 0.32f, 0.22f},
  {"particles", "IgnisFX Particle", ICON_SPARKLES, false, "Design particle effects (.vfx) and preview them in the scene",
   {"Hierarchy"}, {"Particles", "Inspector"}, {"Console", "Assets"}, {"Viewport"}, 0.17f, 0.36f, 0.22f},
  {"sequencer", "Sequencer", ICON_CLAPPERBOARD, true,
   "Timelines for cutscenes (tracks, keys, camera cuts) arrive in a later version. The Animation panel previews clips today.",
   {"Hierarchy"}, {"Inspector"}, {"*", "Animation"}, {"Viewport"}, 0.18f, 0.24f, 0.32f},
  {"ui_designer", "UI Designer", ICON_LAYOUT_TEMPLATE, false, "Lay out in-game interfaces (.ui)",
   {}, {"Viewport"}, {"Assets", "Console"}, {"UI Designer"}, 0.f, 0.34f, 0.22f},
  {"lighting", "Lighting", ICON_LIGHTBULB, false, "Time of day, sky, clouds and weather, global illumination (Lumina); lights are edited in the Inspector",
   {"Hierarchy"}, {"Sky & Weather", "Lumina GI", "Inspector", "Layers"}, {"Console"}, {"Viewport"}, 0.18f, 0.28f, 0.20f},
  {"scripting", "Scripting", ICON_CODE_XML, false,
   "Visual scripts (.igscript): events, flow and engine nodes, run by the ScriptGraph component; Play highlights the nodes as they run",
   {"Hierarchy"}, {"Inspector"}, {"Console", "Assets"}, {"Script Graph"}, 0.17f, 0.24f, 0.22f},
  {"terrain", "Terrain", ICON_MOUNTAIN, false, "Sculpt and paint terrain, scatter foliage, edit voxels and water",
   {"Hierarchy"}, {"Terrain", "Inspector"}, {"Assets", "Console"}, {"Viewport"}, 0.17f, 0.30f, 0.22f},
  {"nav_ai", "Nav & AI", ICON_ROUTE, false, "Bake navigation meshes, place agents, edit behaviour trees",
   {"Hierarchy"}, {"Navigation", "AI", "Inspector"}, {"Console"}, {"Viewport"}, 0.17f, 0.32f, 0.20f},
  {"networking", "Networking", ICON_NETWORK, false, "Test multiplayer (server + clients) and lockstep matches",
   {"Hierarchy"}, {"Network", "Lockstep", "Inspector"}, {"Console"}, {"Viewport"}, 0.17f, 0.34f, 0.20f},
  {"animation", "Animation", ICON_PERSON_STANDING, false, "Preview clips, blend trees and morph targets",
   {"Hierarchy"}, {"Inspector"}, {"Animation", "Console"}, {"Viewport"}, 0.18f, 0.25f, 0.32f},
  {"audio", "Audio", ICON_AUDIO_LINES, false, "Mix buses, sound sources and zones",
   {"Hierarchy"}, {"Inspector"}, {"Audio", "Assets", "Console"}, {"Viewport"}, 0.18f, 0.25f, 0.34f},
};
// clang-format on

bool in(const char* const* list, size_t n, std::string_view p) {
  for (size_t i = 0; i < n && list[i]; ++i)
    if (p == list[i]) return true;
  return false;
}
}  // namespace

const Workspace* workspaces() { return kWorkspaces; }

const Workspace* find_workspace(std::string_view id) {
  for (const Workspace& w : kWorkspaces)
    if (id == w.id) return &w;
  return nullptr;
}

bool workspace_has(const Workspace& w, std::string_view p) {
  if (w.stub && p == w.label) return true;
  return in(w.left, 3, p) || in(w.right, 4, p) || in(w.bottom, 5, p) || in(w.center, 2, p);
}

const Workspace* first_workspace_with(std::string_view p) {
  for (const Workspace& w : kWorkspaces)
    if (workspace_has(w, p)) return &w;
  return nullptr;
}

}  // namespace ignis::editor
