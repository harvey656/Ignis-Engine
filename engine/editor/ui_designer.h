// UI designer model (docs/UI.md, docs/EDITOR.md): edits a `.ui` document as JSON (the source of truth, so saving is lossless), keeps a live preview Context
// built from it, and offers selection, structural edits (add / remove / duplicate / move / reparent), property edits with undo / redo, and picking in the
// preview. The ImGui panel in editor/ui_designer_panel.cpp is a thin view over this class; everything here is testable without a window.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "scene/json.h"
#include "ui/draw.h"
#include "ui/ui_asset.h"

namespace ignis::editor {

using UiPath = std::vector<uint32_t>;   // child indices from the root node ({} = the root)

// How the property editor shows one key of a node.
enum class UiKeyKind { Text, Bool, Float, Int, Size, Color, Enum, Float2, Float4 };
struct UiKeyDef {
  const char* key;
  UiKeyKind kind;
  const char* group;                       // section in the inspector
  std::vector<const char*> options;        // Enum: the allowed strings
  float def[4];                            // what the engine assumes when the key is absent (shown, not written)
  const char* types;                       // node types the key applies to: "*" or a list like "label,button,toggle"
};
const std::vector<UiKeyDef>& ui_key_defs();
const std::vector<const char*>& ui_node_types();   // what "add child" offers

class UiDesigner {
public:
  UiDesigner();

  // ---- preview configuration ----
  ui::UiAssetEnv env;                       // fonts (regular / bold) for the preview; load_image optional
  ui::Theme theme;                          // base theme (a document's "theme" block modifies a copy)
  ui::GlyphAtlas atlas;

  // ---- document ----
  void new_document();                      // a column panel root with a label
  bool load(const std::string& path, std::string* err = nullptr);
  bool save(const std::string& path = {}, std::string* err = nullptr);   // empty path: where it was loaded from / last saved
  const std::string& path() const { return path_; }
  bool dirty() const { return dirty_; }
  const json::Value& doc() const { return doc_; }
  const std::string& last_error() const { return error_; }    // of the last preview build (the previous preview stays up)
  const std::vector<std::string>& warnings() const { return warnings_; }

  // ---- nodes ----
  json::Value* node(const UiPath& p);
  const json::Value* node(const UiPath& p) const;
  size_t child_count(const UiPath& p) const;
  std::string type_of(const UiPath& p) const;                  // "panel" when omitted
  std::string label_of(const UiPath& p) const;                 // "type name" for the outline

  // ---- selection ----
  const UiPath& selection() const { return sel_; }
  void select(const UiPath& p);                                 // ignored when no such node

  // ---- edits (each is one undo step; they refresh the preview and select what they create) ----
  bool add_child(const UiPath& parent, const std::string& type, int index = -1);
  bool remove(const UiPath& p);                                 // not the root
  bool duplicate(const UiPath& p);                              // not the root; the copy follows the original and is selected
  bool move(const UiPath& p, int delta);                        // among its siblings
  bool reparent(const UiPath& p, const UiPath& new_parent, int index = -1);   // not into itself
  bool wrap_in_panel(const UiPath& p);                          // a new column panel takes its place and holds it
  // Sets (or with null / clear_prop removes) a key. Consecutive edits of the same key of the same node merge into one undo step.
  bool set_prop(const UiPath& p, const std::string& key, json::Value v);
  bool clear_prop(const UiPath& p, const std::string& key);
  bool set_theme_prop(const std::string& key, json::Value v);   // the document's "theme" block
  bool undo();
  bool redo();
  bool can_undo() const { return !undo_.empty(); }
  bool can_redo() const { return !redo_.empty(); }
  size_t undo_depth() const { return undo_.size(); }

  // ---- preview ----
  // Lays the preview out for a viewport of w x h device pixels at `scale` and draws it into `frame`. Advances widget animations by dt.
  void build_frame(uint32_t w, uint32_t h, float scale, float dt, ui::UiFrame* frame);
  ui::Context& preview() { return *ctx_; }
  const ui::UiDocument& preview_doc() const { return pdoc_; }
  bool preview_rect(const UiPath& p, ui::Rect* out) const;      // logical pixels (valid after build_frame)
  UiPath pick(float lx, float ly, bool* found = nullptr) const; // the deepest described node under a logical point
  void rebuild();                                               // refreshes the preview from the document now (edits call it)

private:
  struct Snapshot { json::Value doc; UiPath sel; };
  void push_undo(const std::string& coalesce_key);
  void changed();
  bool same_path(const UiPath& a, const UiPath& b) const { return a == b; }
  json::Value* children_of(json::Value* n, bool create);

  json::Value doc_;
  std::string path_, error_;
  std::vector<std::string> warnings_;
  bool dirty_ = false;
  UiPath sel_;
  std::vector<Snapshot> undo_, redo_;
  std::string last_coalesce_;
  std::unique_ptr<ui::Context> ctx_;
  ui::UiDocument pdoc_;
  float scale_ = 1.f;
};

}  // namespace ignis::editor
