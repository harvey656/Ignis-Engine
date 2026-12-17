// The editor's own settings, kept apart from any project (docs/EDITOR.md, "Preferences"): look (accent colour, UI scale), gizmo snap steps, camera
// speed, keyboard shortcuts, recent projects and each workspace's panel layout. One JSON file per user:
//   Windows  %APPDATA%\Ignis\editor.json
//   Linux    $XDG_CONFIG_HOME/ignis/editor.json, else ~/.config/ignis/editor.json
// IGNIS_EDITOR_SETTINGS overrides the path. Loading never fails hard: a missing file gives the defaults, a damaged or partly wrong one keeps
// what is valid and reports the rest. Saving writes a temporary file and renames it, so a crash cannot leave half a file.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ignis::editor {

// A key chord as text: modifiers and a key name, "Ctrl+Shift+S", "F5", "Delete", "Keypad7". Key names are Dear ImGui's (ImGui::GetKeyName), so
// the editor maps them to keys without this library knowing ImGui.
struct Shortcut {
  enum : uint8_t { kCtrl = 1, kShift = 2, kAlt = 4, kSuper = 8 };
  uint8_t mods = 0;
  std::string key;  // empty: not bound
  bool bound() const { return !key.empty(); }
  bool operator==(const Shortcut& o) const { return mods == o.mods && key == o.key; }
};
bool parse_shortcut(const std::string& text, Shortcut* out);   // "" parses to an unbound shortcut; false on a bad modifier or a missing key
std::string format_shortcut(const Shortcut& s);                // "" for unbound

// The editor commands that have shortcuts, with their default chords (in menu order).
struct EditorAction {
  const char* id;        // stable, stored in the settings file: "file.save"
  const char* label;     // "Save"
  const char* category;  // "File"
  const char* default_chord;
};
const std::vector<EditorAction>& editor_actions();
const EditorAction* find_action(const std::string& id);

struct EditorSettings {
  static constexpr int kFormatVersion = 1;
  static constexpr size_t kMaxRecent = 10;
  static constexpr float kMinScale = 0.75f, kMaxScale = 2.f;

  float accent[3] = {0.949f, 0.549f, 0.157f};  // sRGB, #F28C28
  float ui_scale = 1.f;                         // on top of the display's own scale
  bool snap = false;                            // gizmo snapping on by default (Ctrl inverts it while dragging)
  float snap_move = 0.1f, snap_rotate = 5.f, snap_scale = 0.1f;   // metres, degrees, factor
  float camera_speed = 4.f;                     // metres per second
  bool custom_title_bar = true;                 // the editor draws its own title bar (off: the system's)
  bool auto_reimport = true;                    // imported models are reimported when they (or their import settings) change on disk
  uint32_t asset_cache_gib = 4;                 // the project's model cache (<project>/.cache/cooked) is kept under this many GiB; 0 = no limit
  uint32_t present_mode = 0;                    // how the editor's frames reach the screen: 0 vsync, 1 fast, 2 off (render/backend.h PresentMode); "present" in the file
  std::vector<std::string> recent_projects;     // most recent first
  std::map<std::string, Shortcut> shortcuts;    // action id -> chord, only the ones changed from the default
  std::string workspace = "level_design";       // the one open last
  std::map<std::string, std::string> layouts;   // name -> Dear ImGui's .ini text of panel layouts (the editor keeps every workspace's in "dock")

  // The chord in effect for an action: the user's, else the default (unbound for an unknown id).
  Shortcut shortcut(const std::string& action) const;
  void set_shortcut(const std::string& action, const Shortcut& s);   // storing the default chord removes the override
  // Actions sharing one chord with another, as "a|b" pairs of ids; the Preferences window warns about them.
  std::vector<std::pair<std::string, std::string>> conflicts() const;
  void add_recent(const std::string& path);    // moves it to the front, keeps kMaxRecent
  void remove_recent(const std::string& path);
  void clamp();                                 // brings every value into its range (used after loading and editing)
};

std::string default_settings_path();          // as described above; "" when no home folder is known
// warnings: what was ignored while loading (bad JSON, wrong types, unknown actions), one line each. Returns false only when the file exists but
// could not be read or parsed at all (the defaults are used then).
bool load_settings(const std::string& path, EditorSettings* out, std::vector<std::string>* warnings = nullptr);
bool save_settings(const std::string& path, const EditorSettings& s, std::string* error = nullptr);
std::string settings_to_json(const EditorSettings& s);
EditorSettings settings_from_json(const std::string& text, std::vector<std::string>* warnings = nullptr);   // throws json::ParseError on bad JSON

}  // namespace ignis::editor
