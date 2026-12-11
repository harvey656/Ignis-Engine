// Viewport drawing for game AI: the sight cone, near / hearing radii and what the agent sees or remembers (AIPerception), and the noise radius of an AITarget.
// Lines go through a sink (physics_gizmos.h) so this is testable without a UI.
#pragma once
#include <cstdint>
#include <string>

#include "ai/ai_scene.h"
#include "editor/document.h"
#include "editor/physics_gizmos.h"

namespace ignis::editor {

// The perception of the entity (if it has an AIPerception) and the noise radius of its AITarget. `selected` draws brighter and adds the hearing radius.
void draw_ai(const Document& d, uint64_t uid, LineSink& out, bool selected);

// One line of text for a tree node: its kind and the most telling field ("sequence", "action move_to", "if has_target", ...).
std::string ai_node_label(const ai::Tree& tree, uint32_t node);

}  // namespace ignis::editor
