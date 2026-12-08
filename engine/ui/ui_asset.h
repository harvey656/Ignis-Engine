// `.ui` assets (docs/UI.md): a JSON description of a widget tree that builds into a ui::Context, and the hot-reloadable UiDocument that remembers which
// node came from which name. Omitted fields keep the same defaults as the C++ builders (Context::button, ...); unknown keys are reported as warnings
// rather than errors so a typo does not hide the whole screen.
//
//   { "theme": { "preset": "dark", "accent": "#3a7bf5", "font_size": 16 },
//     "root":  { "type": "panel", "layout": "column", "padding": 16, "children": [
//                { "type": "label", "text": "Hello", "bold": true, "text_size": 24 },
//                { "type": "button", "name": "play", "text": "Play" } ] } }
//
// Node types: panel (default), label, button, toggle, slider, text_field, scroll_view, list, image. Every node accepts the layout / look keys of ui::Node
// (see ui_asset.cpp's table in docs/UI.md): width / height ("fill", "fit", pixels or "50%"), anchor_min / anchor_max / pivot / offset / margin / padding /
// min_size / max_size, grow, align_self, layout (free|row|column|grid), spacing, justify, align, wrap, reverse, columns, cell_height, color, border_color,
// border, radius, opacity, clip, pointer, visible, enabled, image, tint, image_mode, slice, uv_rect, text, text_size, text_color, text_align, text_valign,
// bold, line_spacing, letter_spacing, text_wrap, max_lines. Colours are "#rrggbb[aa]" or [r, g, b, a] (0..1, sRGB). Widget keys: checked, value, min, max,
// step, placeholder, max_chars, items (list), selected (list). "children" nest.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "scene/json.h"
#include "ui/widgets.h"

namespace ignis::ui {

// Resolves the files an asset names. All optional: without them fonts fall back to the theme's and images stay untextured (a warning is recorded).
struct UiAssetEnv {
  std::function<std::shared_ptr<Font>(const std::string& path)> load_font;
  // Returns false when the image cannot be loaded; otherwise the texture id (VkUiRenderer::add_texture ...) and its size in pixels.
  std::function<bool(const std::string& path, uint32_t* texture, float* width, float* height)> load_image;
  std::shared_ptr<Font> regular, bold;   // the default fonts of the theme (the host's, used when the asset names no "fonts")
};

struct UiDocument {
  NodeId root = kNoNode;                              // the node the asset's "root" built (a child of the load parent)
  std::unordered_map<std::string, NodeId> names;      // "name" -> node (the first of each name)
  std::vector<std::string> warnings;                  // unknown keys, unresolved images, ...
  // Where each node came from in the JSON: the child indices from "root" ({} = root itself, {2, 0} = children[2].children[0]). Only nodes the asset
  // describes appear (not the parts a widget creates for itself, e.g. a button's label): the editor's designer maps picks and selections with it.
  std::unordered_map<NodeId, std::vector<uint32_t>> source;
  NodeId find(const std::string& name) const { auto it = names.find(name); return it == names.end() ? kNoNode : it->second; }
};

// Applies the "theme" block (preset, palette colours, sizes, "fonts") to ctx.theme and restyles. Returns false + *err on a malformed block.
bool apply_ui_theme(Context& ctx, const json::Value& doc, const UiAssetEnv& env, std::string* err);
// Builds the "root" of `doc` under `parent`. Returns false + *err on malformed input (nothing is guaranteed about a partially built tree: remove `out->root`).
bool build_ui(Context& ctx, NodeId parent, const json::Value& doc, const UiAssetEnv& env, UiDocument* out, std::string* err);
// Both steps from text / a file (the theme only when `with_theme`).
bool load_ui_text(Context& ctx, NodeId parent, const std::string& json_text, const UiAssetEnv& env, UiDocument* out, std::string* err, bool with_theme = true);
bool load_ui_file(Context& ctx, NodeId parent, const std::string& path, const UiAssetEnv& env, UiDocument* out, std::string* err, bool with_theme = true);

// Widget state that survives a hot reload, keyed by node name.
struct UiState {
  struct Item { float value = 0.f; bool checked = false; std::string text; int selected = -1; float scroll = 0.f; };
  std::unordered_map<std::string, Item> by_name;
};
UiState capture_ui_state(const Context& ctx, const UiDocument& doc);
void restore_ui_state(Context& ctx, const UiDocument& doc, const UiState& st);

}  // namespace ignis::ui
