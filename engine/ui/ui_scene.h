// Runtime UI in the ECS (docs/UI.md): the UiCanvas component and the UiSystem that owns one ui::Context per canvas entity.
//
//   screen canvas   an overlay over the whole target: logical size = target size / scale, where scale = `scale` * (target height / ref_height when
//                   ref_height > 0). Canvases draw in `order` (higher = on top).
//   world canvas    a `width` x `height` logical-pixel panel centred on the entity, in its local XY plane facing +Z (x right, y up), `pixels_per_meter`
//                   logical pixels per metre. Drawn after the scene by perspective-projecting the UI draw list (no depth test: a panel is never hidden by
//                   geometry, and one that has any corner behind the camera is skipped). Clip rectangles (scroll views) become the bounding box of the
//                   projected rectangle. `quality` multiplies the texture density of the panel's text.
//
// Per frame: input calls -> update(dt) (loads / hot-reloads assets, advances the widgets) -> build(...) -> hand `frame` to the UI renderer
// (add_pass after tonemapping). Input goes to screen canvases first; a pointer that is not over one of them is ray-cast against the world panels.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/ecs.h"
#include "scene/scene.h"
#include "scene/transform.h"
#include "ui/draw.h"
#include "ui/ui_asset.h"

namespace ignis::ui {

struct UiCanvas {
  char asset[128] = {};            // path of a .ui file
  uint32_t world_space = 0;        // 1: a panel in the world instead of a screen overlay
  uint32_t enabled = 1;
  int32_t order = 0;               // screen canvases: higher draws on top
  float scale = 1.f;               // screen: UI scale
  float ref_height = 0.f;          // screen: when > 0, scale *= target height / ref_height (resolution independent layouts)
  float width = 640.f, height = 360.f;   // world: logical size
  float pixels_per_meter = 200.f;  // world: logical pixels per metre
  float quality = 1.f;             // world: texel density multiplier (text sharpness)
  uint32_t interactive = 1;        // receives pointer / keyboard input
};

struct UiComponents { ComponentId canvas; };
UiComponents register_ui_components(World& world, SceneSchema& schema);

struct UiSystemEvent {
  Entity entity;
  UiEvent event;
  std::string name;   // the node's "name" in the asset (empty when it has none)
};

class UiSystem {
public:
  explicit UiSystem(World& world) : world_(world) {}
  ~UiSystem();

  // ---- configuration (before the first update) ----
  Theme theme;                      // the base theme of every canvas; an asset's "theme" block modifies a copy
  UiAssetEnv env;                   // font / image loaders (env.regular / env.bold are filled from `theme` when empty)
  GlyphAtlas* atlas = nullptr;      // required by build()
  double reload_interval = 0.25;    // seconds between file-time polls (0 = never poll; reload() still works)
  std::function<void(const UiSystemEvent&)> on_event;   // called synchronously while input is handled / update runs

  // ---- per frame ----
  void update(float dt);
  // Draws every enabled canvas into `frame` for a target of w x h device pixels: world panels first, then screen canvases by order. `view` is the
  // camera's view matrix and `proj` its projection (null: no world panels this frame).
  void build(uint32_t target_w, uint32_t target_h, const Mat4* view, const Mat4* proj);
  UiFrame frame;

  // ---- input (device pixels; each returns true when the UI consumed it) ----
  bool pointer_move(float x, float y);
  bool pointer_button(float x, float y, int button, bool down);
  bool scroll(float x, float y, float dx, float dy);
  bool key(Key k, bool down, uint8_t mods = 0);
  bool text(std::string_view utf8);
  bool nav(Nav n);
  bool pointer_over_ui() const { return over_ui_; }   // the last pointer position is over a canvas widget: the game should ignore the click
  bool wants_text_input() const;
  std::vector<UiSystemEvent> take_events();

  // ---- access ----
  Context* context(Entity e);
  const UiDocument* document(Entity e) const;
  Entity first_canvas() const;                          // the loaded canvas with the lowest entity index (invalid Entity when none)
  Entity find_canvas(const std::string& asset) const;   // the first canvas entity showing this asset (Entity{kInvalid...} when none)
  void reload();                                        // re-read every asset now
  const std::string& last_error() const { return error_; }
  const std::vector<std::string>& warnings() const { return warnings_; }   // from the last (re)load of each asset
  uint32_t reload_count() const { return reloads_; }
  // Raycast helper (also used by input): the logical panel coordinates of the pointer on a world canvas, false when the ray misses it.
  bool world_hit(Entity e, float x, float y, float* px, float* py) const;

private:
  struct Canvas {
    Entity entity{};
    std::string path;
    std::unique_ptr<Context> ctx;
    UiDocument doc;
    long long mtime = 0;
    bool loaded = false, failed = false;
    bool world = false, interactive = true;
    int32_t order = 0;
    float scale = 1.f, width = 0.f, height = 0.f;   // logical layout size and device scale used by the last build
    float time_since_poll = 0.f;
    Mat4 world_matrix;
    float ppm = 200.f, quality = 1.f;
  };
  static uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }
  void sync_canvases();
  bool load(Canvas& c, bool keep_state);
  Canvas* find(Entity e);
  const Canvas* find(Entity e) const;
  bool route_pointer(float x, float y, int button, bool down, bool scroll_mode, float dx, float dy, bool* hit_any);
  std::vector<Canvas*> ordered(bool world_first);

  World& world_;
  std::unordered_map<uint64_t, std::unique_ptr<Canvas>> canvases_;
  std::vector<UiSystemEvent> events_;
  std::string error_;
  std::vector<std::string> warnings_;
  uint32_t reloads_ = 0;
  bool over_ui_ = false;
  Entity pointer_owner_{};          // the canvas that holds the pointer (a drag keeps going to it)
  bool has_owner_ = false;
  Mat4 view_{}, proj_{};
  bool have_view_ = false;
  uint32_t target_w_ = 0, target_h_ = 0;
  Entity key_owner_{};
  bool has_key_owner_ = false;
};

}  // namespace ignis::ui
