#include "theme.h"
#include "editor_icons.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include <imgui_internal.h>

extern const unsigned char ignis_font_inter[];
extern const size_t ignis_font_inter_size;
extern const unsigned char ignis_font_inter_bold[];
extern const size_t ignis_font_inter_bold_size;
extern const unsigned char ignis_font_lucide[];
extern const size_t ignis_font_lucide_size;

namespace ignis::editor::theme {
namespace {
bool g_srgb = true;
ImFont* g_regular = nullptr;
ImFont* g_bold = nullptr;
ImVec4 g_accent(0.949f, 0.549f, 0.157f, 1.f);   // sRGB
constexpr float kFontSize = 15.f;

float to_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// The palette (sRGB): darkest for the title, menu and status bars, then windows, then frames.
const ImVec4 kBar(0.086f, 0.094f, 0.110f, 1);        // #16181C
const ImVec4 kWindow(0.110f, 0.122f, 0.141f, 1);     // #1C1F24
const ImVec4 kChild(0.122f, 0.137f, 0.161f, 1);      // #1F2329
const ImVec4 kHeader(0.149f, 0.169f, 0.196f, 1);     // #262B32
const ImVec4 kFrame(0.165f, 0.184f, 0.216f, 1);      // #2A2F37
const ImVec4 kFrameHover(0.200f, 0.224f, 0.267f, 1); // #333944
const ImVec4 kFrameActive(0.231f, 0.259f, 0.314f, 1);// #3B4250
const ImVec4 kBorder(0.180f, 0.200f, 0.231f, 1);     // #2E333B
const ImVec4 kText(0.867f, 0.882f, 0.906f, 1);       // #DDE1E7
const ImVec4 kTextDim(0.545f, 0.580f, 0.631f, 1);    // #8B94A1

ImVec4 with_alpha(ImVec4 c, float a) { c.w = a; return c; }
ImVec4 mix(ImVec4 a, ImVec4 b, float t) { return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t); }

ImFont* add_font(const unsigned char* text_data, size_t text_size) {
  ImGuiIO& io = ImGui::GetIO();
  ImFontConfig cfg;
  cfg.FontDataOwnedByAtlas = false;   // the bytes live in the executable
  cfg.OversampleH = 2;
  static const ImWchar kNoPrivateUse[] = {0xE000, 0xF8FF, 0};   // Inter has glyphs of its own in the private use area, where Lucide's icons are: those must come from Lucide
  cfg.GlyphExcludeRanges = kNoPrivateUse;
  ImFont* f = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(text_data), int(text_size), kFontSize, &cfg);
  ImFontConfig icons;
  icons.FontDataOwnedByAtlas = false;
  icons.MergeMode = true;
  icons.GlyphMinAdvanceX = kFontSize;          // every icon as wide as the font is tall: columns of icons line up
  icons.GlyphOffset = ImVec2(0.f, 2.f);        // Lucide's em box sits a little high against Inter's baseline
  io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(ignis_font_lucide), int(ignis_font_lucide_size), kFontSize, &icons);
  return f;
}
}  // namespace

ImVec4 lin(ImVec4 c) {
  if (g_srgb) { c.x = to_linear(c.x); c.y = to_linear(c.y); c.z = to_linear(c.z); }
  return c;
}
ImU32 col(float r, float g, float b, float a) { return ImGui::ColorConvertFloat4ToU32(lin(ImVec4(r, g, b, a))); }
ImU32 accent(float alpha) { return ImGui::ColorConvertFloat4ToU32(lin(with_alpha(g_accent, alpha))); }
ImU32 text() { return ImGui::ColorConvertFloat4ToU32(lin(kText)); }
ImU32 text_dim() { return ImGui::ColorConvertFloat4ToU32(lin(kTextDim)); }
ImU32 panel_bg() { return ImGui::ColorConvertFloat4ToU32(lin(kWindow)); }
ImU32 frame_bg() { return ImGui::ColorConvertFloat4ToU32(lin(kFrame)); }
ImU32 border() { return ImGui::ColorConvertFloat4ToU32(lin(kBorder)); }
ImU32 axis(int i) {
  static const ImVec4 c[3] = {ImVec4(0.86f, 0.26f, 0.24f, 1), ImVec4(0.38f, 0.70f, 0.24f, 1), ImVec4(0.25f, 0.50f, 0.90f, 1)};
  return ImGui::ColorConvertFloat4ToU32(lin(c[i < 0 || i > 2 ? 0 : i]));
}
float base_font_size() { return kFontSize; }
ImFont* regular() { return g_regular; }
ImFont* bold() { return g_bold ? g_bold : g_regular; }

void load_fonts() {
  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->Clear();
  g_regular = add_font(ignis_font_inter, ignis_font_inter_size);
  g_bold = add_font(ignis_font_inter_bold, ignis_font_inter_bold_size);
  io.FontDefault = g_regular;
}

void apply(const float accent_srgb[3], float ui_scale, float dpi_scale, bool srgb_target) {
  g_srgb = srgb_target;
  g_accent = ImVec4(accent_srgb[0], accent_srgb[1], accent_srgb[2], 1.f);
  const ImVec4 a = g_accent;
  ImGuiStyle s;
  ImGui::StyleColorsDark(&s);
  s.WindowRounding = 4;
  s.ChildRounding = 4;
  s.FrameRounding = 4;
  s.PopupRounding = 6;
  s.GrabRounding = 4;
  s.TabRounding = 4;
  s.ScrollbarRounding = 6;
  s.WindowBorderSize = 1;
  s.ChildBorderSize = 1;
  s.PopupBorderSize = 1;
  s.FrameBorderSize = 0;
  s.TabBorderSize = 0;
  s.TabBarBorderSize = 1;
  s.TabBarOverlineSize = 2;                    // the accent line over the selected tab
  s.WindowPadding = ImVec2(8, 8);
  s.FramePadding = ImVec2(7, 4);
  s.ItemSpacing = ImVec2(6, 5);
  s.ItemInnerSpacing = ImVec2(5, 4);
  s.CellPadding = ImVec2(6, 3);
  s.IndentSpacing = 14;
  s.ScrollbarSize = 12;
  s.GrabMinSize = 10;
  s.WindowTitleAlign = ImVec2(0.f, 0.5f);
  s.WindowMenuButtonPosition = ImGuiDir_None;
  s.SeparatorTextBorderSize = 1;
  s.TreeLinesFlags = ImGuiTreeNodeFlags_DrawLinesToNodes;   // the outliner's guide lines
  s.TreeLinesSize = 1;
  s.DockingSeparatorSize = 2;

  ImVec4* c = s.Colors;
  c[ImGuiCol_Text] = kText;
  c[ImGuiCol_TextDisabled] = kTextDim;
  c[ImGuiCol_WindowBg] = kWindow;
  c[ImGuiCol_ChildBg] = with_alpha(kChild, 0.f);
  c[ImGuiCol_PopupBg] = with_alpha(kHeader, 0.98f);
  c[ImGuiCol_Border] = kBorder;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_FrameBg] = kFrame;
  c[ImGuiCol_FrameBgHovered] = kFrameHover;
  c[ImGuiCol_FrameBgActive] = kFrameActive;
  c[ImGuiCol_TitleBg] = kBar;
  c[ImGuiCol_TitleBgActive] = kBar;
  c[ImGuiCol_TitleBgCollapsed] = kBar;
  c[ImGuiCol_MenuBarBg] = kBar;
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = kFrameActive;
  c[ImGuiCol_ScrollbarGrabHovered] = mix(kFrameActive, kText, 0.2f);
  c[ImGuiCol_ScrollbarGrabActive] = with_alpha(a, 0.8f);
  c[ImGuiCol_CheckMark] = a;
  c[ImGuiCol_SliderGrab] = a;
  c[ImGuiCol_SliderGrabActive] = mix(a, ImVec4(1, 1, 1, 1), 0.25f);
  c[ImGuiCol_Button] = kFrame;
  c[ImGuiCol_ButtonHovered] = kFrameHover;
  c[ImGuiCol_ButtonActive] = with_alpha(a, 0.75f);
  c[ImGuiCol_Header] = with_alpha(a, 0.28f);            // selected rows: an ember tint
  c[ImGuiCol_HeaderHovered] = with_alpha(a, 0.18f);
  c[ImGuiCol_HeaderActive] = with_alpha(a, 0.40f);
  c[ImGuiCol_Separator] = kBorder;
  c[ImGuiCol_SeparatorHovered] = with_alpha(a, 0.6f);
  c[ImGuiCol_SeparatorActive] = a;
  c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ResizeGripHovered] = with_alpha(a, 0.5f);
  c[ImGuiCol_ResizeGripActive] = a;
  c[ImGuiCol_InputTextCursor] = kText;
  c[ImGuiCol_Tab] = kBar;
  c[ImGuiCol_TabHovered] = kFrameHover;
  c[ImGuiCol_TabSelected] = kWindow;
  c[ImGuiCol_TabSelectedOverline] = a;
  c[ImGuiCol_TabDimmed] = kBar;
  c[ImGuiCol_TabDimmedSelected] = kWindow;
  c[ImGuiCol_TabDimmedSelectedOverline] = with_alpha(a, 0.f);
  c[ImGuiCol_DockingPreview] = with_alpha(a, 0.45f);
  c[ImGuiCol_DockingEmptyBg] = kBar;
  c[ImGuiCol_PlotLines] = kTextDim;
  c[ImGuiCol_PlotLinesHovered] = a;
  c[ImGuiCol_PlotHistogram] = a;
  c[ImGuiCol_PlotHistogramHovered] = mix(a, ImVec4(1, 1, 1, 1), 0.25f);
  c[ImGuiCol_TableHeaderBg] = kHeader;
  c[ImGuiCol_TableBorderStrong] = kBorder;
  c[ImGuiCol_TableBorderLight] = with_alpha(kBorder, 0.6f);
  c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
  c[ImGuiCol_TextLink] = a;
  c[ImGuiCol_TextSelectedBg] = with_alpha(a, 0.35f);
  c[ImGuiCol_TreeLines] = kBorder;
  c[ImGuiCol_DragDropTarget] = a;
  c[ImGuiCol_NavCursor] = a;
  c[ImGuiCol_NavWindowingHighlight] = with_alpha(a, 0.7f);
  c[ImGuiCol_NavWindowingDimBg] = ImVec4(0, 0, 0, 0.4f);
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.5f);
  for (int i = 0; i < ImGuiCol_COUNT; ++i) c[i] = lin(c[i]);

  const float scale = ui_scale * dpi_scale;
  s.ScaleAllSizes(scale);
  s.FontSizeBase = kFontSize;
  s.FontScaleMain = ui_scale;
  s.FontScaleDpi = dpi_scale;
  ImGui::GetStyle() = s;
}

bool icon_button(const char* icon, const char* tooltip, bool active, ImVec2 size) {
  if (active) {
    ImGui::PushStyleColor(ImGuiCol_Button, accent(0.25f));
    ImGui::PushStyleColor(ImGuiCol_Text, accent());
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
  }
  const bool pressed = ImGui::Button(icon, size);
  ImGui::PopStyleColor(active ? 2 : 1);
  if (tooltip && *tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", tooltip);
  return pressed;
}

bool vec3_field(const char* label, float v[3], float speed, const char* format) {
  const ImGuiStyle& st = ImGui::GetStyle();
  const float spacing = st.ItemInnerSpacing.x;
  const float w = std::max(20.f, (ImGui::CalcItemWidth() - spacing * 2.f) / 3.f);
  static const char* const kAxis[3] = {"X", "Y", "Z"};
  bool changed = false;
  ImGui::BeginGroup();
  ImGui::PushID(label);
  for (int i = 0; i < 3; ++i) {
    ImGui::PushID(i);
    if (i) ImGui::SameLine(0, spacing);
    ImGui::SetNextItemWidth(w);
    changed |= ImGui::DragFloat("##v", &v[i], speed, 0.f, 0.f, format);
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + 3.f, b.y), axis(i), st.FrameRounding, ImDrawFlags_RoundCornersLeft);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", kAxis[i]);
    ImGui::PopID();
  }
  ImGui::PopID();
  ImGui::SameLine(0, spacing);
  ImGui::TextUnformatted(label, ImGui::FindRenderedTextEnd(label));
  ImGui::EndGroup();
  return changed;
}

}  // namespace ignis::editor::theme
