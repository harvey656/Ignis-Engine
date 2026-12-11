// Viewport drawing for navigation: the baked mesh, nav components of an entity, and test paths. Lines go through a sink (physics_gizmos.h) so this is testable without a UI.
#pragma once
#include <cstdint>

#include "editor/document.h"
#include "editor/physics_gizmos.h"
#include "nav/nav_scene.h"

namespace ignis::editor {

// Colour of an area id (1 = ground, others distinct hues).
void nav_area_colour(uint32_t area, float rgba[4]);
// Every polygon of the mesh as an outline in its area's colour, lifted a few centimetres so it sits above the floor. `max_polys` bounds the work per frame.
size_t draw_navmesh(const nav::NavMesh& mesh, LineSink& out, size_t max_polys = 20000);
// The NavMesh bake volume, NavObstacle, NavArea or NavLink of the entity (whichever it has).
void draw_nav_components(const Document& d, uint64_t uid, LineSink& out, bool selected);
// A path as thick polyline with corner markers (off-mesh jumps in another colour).
void draw_nav_path(const nav::Path& path, LineSink& out);
// Where the agent is going: its remaining corners (needs a running crowd).
void draw_nav_agent(const nav::NavSystem& sys, const Document& d, uint64_t uid, LineSink& out);

}  // namespace ignis::editor
