// The editor's look (docs/EDITOR.md): Inter for text, Lucide icons merged into it (ICON_* in editor_icons.h), a dark slate palette with one accent
// colour, and sizes scaled by the display and the user's UI scale. Colours are authored in sRGB and converted when the swapchain encodes sRGB.
#pragma once
#include <imgui.h>

namespace ignis::editor::theme {

// Once, after the ImGui context exists: Inter regular and semibold, each with Lucide merged in. Both are embedded in the executable.
void load_fonts();
ImFont* regular();
ImFont* bold();        // section headers, panel titles

// Rebuilds the whole style; safe to call again whenever the accent or the scale changes, but only between frames (before ImGui::NewFrame).
void apply(const float accent_srgb[3], float ui_scale, float dpi_scale, bool srgb_target);

// Palette, for panels that draw their own widgets. All return colours ready for the current target (linear when the swapchain encodes sRGB).
ImVec4 lin(ImVec4 srgb);                // sRGB -> what ImGui needs on this target
ImU32 col(float r, float g, float b, float a = 1.f);
ImU32 accent(float alpha = 1.f);
ImU32 text();
ImU32 text_dim();
ImU32 panel_bg();
ImU32 frame_bg();
ImU32 border();
ImU32 axis(int i);                      // X red, Y green, Z blue (inspector fields, gizmo labels)
float base_font_size();                 // unscaled, for PushFont(font, size)

// A small icon button with a tooltip; `active` draws it in the accent colour (a tool that is on).
bool icon_button(const char* icon, const char* tooltip, bool active = false, ImVec2 size = ImVec2(0, 0));

// Three drags for X / Y / Z, each marked with its axis colour, then the label; one group (IsItemActivated / Deactivated / Edited cover all three).
bool vec3_field(const char* label, float v[3], float speed, const char* format = "%.3f");

}  // namespace ignis::editor::theme
