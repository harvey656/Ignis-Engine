// Editor workspaces (docs/EDITOR.md#workspaces): each one is a set of panels with its own dock layout. The workspace dropdown in the menu row
// switches between them; a panel that several workspaces show (Viewport, Hierarchy, Inspector...) is a separate window in each, so every
// workspace keeps its own arrangement. Workspaces marked `stub` are placeholders for tools that arrive in later versions.
#pragma once
#include <cstddef>
#include <string_view>

namespace ignis::editor {

struct Workspace {
  const char* id;      // stored in the settings file; never rename
  const char* label;
  const char* icon;    // ICON_* (UTF-8)
  bool stub;           // shows a placeholder panel named `label`
  const char* hint;    // what the placeholder says (stubs) / the tab's tooltip
  // Default layout: panels per dock area, the first of each list on top. "*" stands for the stub's placeholder panel.
  const char* left[3];
  const char* right[4];
  const char* bottom[5];
  const char* center[2];
  float left_w, right_w, bottom_h;   // fractions of the dock space; 0 = no such area
};

const Workspace* workspaces();     // kWorkspaceCount entries, in menu order
inline constexpr size_t kWorkspaceCount = 12;
const Workspace* find_workspace(std::string_view id);   // nullptr when unknown
bool workspace_has(const Workspace& w, std::string_view panel);
const Workspace* first_workspace_with(std::string_view panel);   // the first in menu order showing that panel (nullptr: none)

}  // namespace ignis::editor
