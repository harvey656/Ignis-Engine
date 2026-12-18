// Project settings: the engine's core values for one project, like Unreal's Project Settings (docs/PROJECTS.md, "Project settings").
// One JSON file in the project, `config/settings.json`, read by ignis_run and the editor:
//
//   { "format": "ignis-project-settings", "version": 1,
//     "rendering": { "present": "vsync", "max_fps": 0, "shadows": true, "ssao": true, "bloom": true, "taa": true, "dof": true, "auto_exposure": true,
//                    "clusters": false, "cluster_pixels": 1, "occlusion": false, "gpu_hiz": false, "hiz_two_phase": false, "pvs": true,
//                    "scene_defaults": { ...the keys of a scene's "render" block (scene/render_settings.h)... } },
//     "engine":    { "physics_hz": 120, "max_physics_steps": 8, "time_scale": 1, "max_frame_time": 0.1, "job_threads": 0,
//                    "streaming": false, "stream_budget_mb": 256, "stream_radius": 400 },
//     "window":    { "width": 1280, "height": 720, "mode": "windowed", "resizable": true, "maximized": false, "title": "" },
//     "audio":     { "enabled": true, "channels": 2, "binaural": false, "master_db": 0, "sfx_db": 0, "music_db": 0, "voice_db": 0, "ambient_db": 0 },
//     "input":     { "mouse_sensitivity": 1, "invert_y": false, "actions": { "jump": ["Space"], "fire": ["MouseLeft", "Ctrl"] } } }
//
// Every key is optional: a missing one keeps its default. Loading never fails hard: a damaged or partly wrong file keeps what is valid and reports the
// rest as warnings (a value out of range is clamped). Saving writes every value, so the file documents itself.
//
// Layers: the rendering "features" (shadows ... auto_exposure) are switches: off turns an effect off whatever a scene asks for. A scene's own
// "render" block overrides "scene_defaults" key by key. Explicit command-line options of ignis_run override the file.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "scene/render_settings.h"

namespace ignis {

struct InputAction {
  std::string name;               // "jump": letters, digits, '_', '.', '-'; unique
  std::vector<std::string> keys;  // key names ("Space", "W", "MouseLeft"; see docs/PROJECTS.md); at most kMaxKeys
  static constexpr size_t kMaxKeys = 8;
};

enum class WindowMode : uint32_t { Windowed = 0, Borderless = 1, Fullscreen = 2 };

struct ProjectSettings {
  static constexpr int kFormatVersion = 1;
  static constexpr size_t kMaxActions = 256;

  struct Rendering {
    uint32_t present = 0;          // render/backend.h PresentMode: 0 vsync, 1 fast, 2 off
    float max_fps = 0.f;           // frame-rate cap on top of the present mode; 0 = none
    bool shadows = true, ssao = true, bloom = true, taa = true, dof = true, auto_exposure = true;   // feature switches
    bool clusters = false;         // GPU-driven cluster rendering for meshes of 2048+ triangles (docs/CLUSTERS.md)
    float cluster_pixels = 1.f;
    bool occlusion = false, gpu_hiz = false, hiz_two_phase = false;   // docs/OCCLUSION.md
    bool pvs = true;               // BSP visibility culling for scenes with brushes (docs/BRUSHES.md)
    bool gi = true;                // Lumina GI for scenes with a GiVolume (docs/GLOBAL_ILLUMINATION.md)
    uint32_t gi_quality = 2;       // gi/gi_system.h GiQuality: 0 low, 1 medium, 2 high, 3 epic
    RenderSettings scene_defaults; // what a scene without its own "render" keys gets
  } rendering;

  struct Engine {
    float physics_hz = 120.f;      // fixed physics steps per second
    int max_physics_steps = 8;     // per frame; time beyond that is dropped (a slow frame slows the game instead of spiralling)
    float time_scale = 1.f;        // game time per real second
    float max_frame_time = 0.1f;   // seconds; a longer frame (a hitch, a breakpoint) counts as this long
    uint32_t job_threads = 0;      // worker threads; 0 = one per core
    bool streaming = false;        // resource streaming (docs/STREAMING.md)
    uint32_t stream_budget_mb = 256;
    float stream_radius = 400.f;
  } engine;

  struct Window {
    uint32_t width = 1280, height = 720;
    uint32_t mode = 0;             // WindowMode
    bool resizable = true, maximized = false;
    std::string title;             // "" = the project's name
  } window;

  struct Audio {
    bool enabled = true;
    uint32_t channels = 2;         // 1, 2, 4, 6 (5.1) or 8 (7.1)
    bool binaural = false;
    float master_db = 0.f, sfx_db = 0.f, music_db = 0.f, voice_db = 0.f, ambient_db = 0.f;
  } audio;

  struct Input {
    float mouse_sensitivity = 1.f;
    bool invert_y = false;
    std::vector<InputAction> actions;
  } input;

  void clamp();   // brings every value into its range
  const InputAction* find_action(const std::string& name) const;
};

// The editable values, for generic readers / writers and the editor's Project Settings window (stage of the window: categories, search).
struct SettingField {
  enum class Type : uint8_t { Bool, Float, Int, UInt, Enum, String };
  const char* section;   // "rendering"
  const char* key;       // "max_fps" (the JSON key inside the section)
  const char* category;  // shown grouping: "Rendering", "Effects", "Performance", ...
  const char* label;     // "Frame-rate cap"
  const char* help;      // one sentence
  Type type;
  double min = 0, max = 0;            // Float / Int / UInt
  const char* const* options = nullptr;   // Enum: option names (stored as their index); null-terminated
  void* (*ptr)(ProjectSettings&) = nullptr;
};
const std::vector<SettingField>& project_setting_fields();
// The value as JSON text and back (Enum by name); used by tests and the editor's "reset" / "copy".
std::string setting_value_text(const SettingField& f, const ProjectSettings& s);
// "engine.time_scale" -> its field; null when unknown.
const SettingField* find_setting_field(const std::string& section_dot_key);
// Sets a value from text: "true" / "false", a number (clamped to the range), an option name, or (String) the text itself. False when it does not fit the type.
bool set_setting_value_text(const SettingField& f, ProjectSettings& s, const std::string& text);
bool setting_is_default(const SettingField& f, const ProjectSettings& s);
void reset_setting(const SettingField& f, ProjectSettings& s);   // back to the default
// Search: every word of `query` (case ignored) appears in the label, help, key, section or category. An empty query matches everything.
bool setting_matches(const SettingField& f, const std::string& query);
bool setting_text_matches(const std::string& haystack, const std::string& query);   // the same test on any text (the editor's own extra rows)
// The categories of the field table, in order of first appearance ("Rendering", "Effects", ...).
std::vector<std::string> project_setting_categories();

// "config/settings.json" inside the project folder.
std::string project_settings_path(const std::string& project_dir);
std::string project_settings_to_json(const ProjectSettings& s);
ProjectSettings project_settings_from_json(const std::string& text, std::vector<std::string>* warnings = nullptr);   // throws json::ParseError on bad JSON
// A missing file gives the defaults (true). False when it exists but cannot be read or is not JSON (the defaults are used then, with a warning).
bool load_project_settings(const std::string& path, ProjectSettings* out, std::vector<std::string>* warnings = nullptr);
bool save_project_settings(const std::string& path, const ProjectSettings& s, std::string* error = nullptr);   // atomically (temporary + rename)

// A valid action name (see InputAction).
bool input_action_name_ok(const std::string& name);

}  // namespace ignis
