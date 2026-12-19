// The editor's user interface (Dear ImGui): menus, hierarchy, inspector, viewport (camera, gizmos, picking, overlays),
// assets and console. Graphics-API neutral: the host renders the scene into a texture, hands it over as an ImTextureID, and
// draws ImGui; everything else lives here.
#pragma once
#include <array>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <imgui.h>

#include "asset/import_settings.h"
#include "editor/document.h"
#include "editor/editor_settings.h"
#include "editor/package.h"
#include "workspaces.h"
#include "editor/nav_gizmos.h"
#include "editor/ai_gizmos.h"
#include "editor/lockstep_play.h"
#include "editor/net_play.h"
#include "editor/physics_gizmos.h"
#include "editor/animation_preview.h"
#include "editor/audio_preview.h"
#include "editor/ui_designer.h"
#include "editor/simulation.h"
#include "scene/input_map.h"
#include "scene/project_settings.h"
#include "plugin/plugin_manager.h"
#include "editor/vfx_preview.h"
#include "physics/physics.h"
#include "gi/gi_system.h"
#include "editor/picking.h"
#include "file_browser.h"
#include "render/scene_view.h"
#include "scene/fly_camera.h"

namespace ignis::editor {

namespace brushview { struct Proj; }

struct FrameInput {
  float dt = 1.f / 60.f;
  float look_dx = 0, look_dy = 0;  // mouse motion since the last frame (consumed from the window; only used while looking)
  bool key_w = false, key_a = false, key_s = false, key_d = false, key_q = false, key_e = false, key_shift = false, key_ctrl = false;
};

class EditorUi {
public:
  explicit EditorUi(Document& doc);

  // Style, fonts. Call once after the ImGui context exists. `srgb_target`: the framebuffer applies sRGB encoding, so
  // colours are converted to linear. `dpi_scale` scales sizes. The accent colour and UI scale come from settings().
  void setup_style(bool srgb_target, float dpi_scale);
  // Call before every ImGui::NewFrame(): applies a changed accent or UI scale (the style cannot change inside a frame).
  void before_frame();

  // ---- editor settings (engine/editor/editor_settings.h): one file per user, not per project ------------------------------------------
  // `path` empty: settings stay in memory (headless runs). Loading applies them: look, snap steps, camera speed, the workspace layout.
  void load_settings(const std::string& path);
  bool save_settings();                         // writes now (if a path is set); also happens on its own a moment after any change, and at exit
  EditorSettings& settings() { return settings_; }
  void settings_changed() { settings_dirty_ = true; }   // after editing settings() from outside (scripted runs)
  void open_preferences() { prefs_open_ = true; }

  // ---- packaging (engine/editor/package.h, docs/PACKAGING.md): File > Package Project, and the project's model cache --------------------------
  // The editor caches the models it cooks in <project folder>/.cache/cooked (asset/asset_cache.h), up to the limit in Preferences.
  bool start_package(const PackageOptions& o);   // packages in the background; false (and logged) while another one runs
  bool package_running() const;
  void wait_package();                           // until the running one ends (scripted runs, quitting)
  const std::string& package_result() const { return pkg_result_; }   // the last one's summary or error
  void open_package_window();

  // ---- project settings (engine/scene/project_settings.h): <project folder>/config/settings.json, edited in Edit > Project Settings -------------
  // The folder is the .ignisproject's when main.cpp names it (set_project_root), else the folder of the opened / saved .ignis file; a new, unsaved
  // project keeps its settings in memory. Changes apply at once (Simulate's physics rate, time scale and longest frame; the effect switches in the
  // viewport) and are written a moment later.
  void set_project_root(const std::string& dir);   // loads that folder's settings; later opens and saves keep this folder
  const std::string& project_root() const { return ps_root_; }
  std::string project_settings_file() const;        // "" while there is no project folder
  ProjectSettings& project_settings() { return project_; }
  const ProjectSettings& project_settings() const { return project_; }
  void project_settings_changed() { project_.clamp(); ps_dirty_ = true; ps_save_timer_ = 0.75f; }   // after editing project_settings() from outside
  bool save_project_settings();                     // now; false without a project folder or when the file cannot be written
  bool project_settings_unsaved() const { return ps_dirty_; }
  void open_project_settings(const std::string& category = "");   // category: as in project_setting_categories(), or "Scene defaults" / "Input actions"
  void set_project_settings_search(const std::string& q) { std::snprintf(ps_search_, sizeof ps_search_, "%s", q.c_str()); }
  size_t project_settings_rows() const { return ps_rows_; }   // rows the window drew last frame (scripted runs)

  // ---- native plugins (engine/plugin/plugin_manager.h, docs/PLUGINS.md), edited in Edit > Plugins ---------------------------------------------
  // The engine's plugins come from `dir` (main.cpp: <editor folder>/plugins), the project's from <project folder>/plugins; both are looked for
  // again whenever the project folder changes. Loaded plugins get a frame call every frame and may draw a panel.
  void set_engine_plugin_dir(const std::string& dir);
  void scan_plugins();                                     // now (otherwise on the next frame)
  bool set_plugin_enabled(const std::string& id, bool on); // loads / unloads now and remembers it in the project's config/plugins.json
  PluginManager* plugins() { return plugins_.get(); }
  void open_plugins() { plugins_open_ = true; }
  size_t plugin_panels_drawn() const { return plugin_panels_drawn_; }   // last frame (scripted runs)
  void shutdown_plugins();                                 // unloads them all (their unload hooks run); before ImGui goes away
  Simulation::Timing simulation_timing() const;     // what Simulate runs with (from the project settings)
  // The project's input actions, fed from the keyboard and mouse while the viewport has focus (Simulate's scripts read them).
  const InputActionMap& input_actions() const { return input_map_; }
  void set_scripted_keys(std::function<bool(InputKey)> f) { scripted_keys_ = std::move(f); }   // headless runs: key states instead of ImGui's

  void set_viewport_texture(ImTextureID id) { vp_tex_ = id; }
  void frame(const FrameInput& in);  // between ImGui::NewFrame() and ImGui::Render()

  // ---- results of frame() -----------------------------------------------------------------------------------------------
  bool viewport_visible() const { return vp_visible_; }
  uint32_t viewport_width() const { return vp_px_w_; }
  uint32_t viewport_height() const { return vp_px_h_; }
  ViewSpec view() const;
  bool wants_look() const { return looking_; }
  bool wants_quit() const { return quit_; }
  void request_quit();  // asks about unsaved changes first
  // Window frame (docs/EDITOR.md#window): main.cpp reports the window's state, carries out what the title bar's buttons ask for and asks
  // title_bar_drag_at() where the window may be dragged (window coordinates, from the last frame drawn).
  enum class WindowCommand { None, Minimize, ToggleMaximize };
  struct WindowState { bool real = false, custom_frame = false, maximized = false; };   // real = false: headless (the title bar is drawn anyway)
  void set_window_state(const WindowState& s) { win_state_ = s; }
  WindowCommand take_window_command() { const WindowCommand c = win_cmd_; win_cmd_ = WindowCommand::None; return c; }
  // Edit > Reload Shaders: main.cpp recompiles changed shader sources (docs/SHADERS.md) and reports with shader_report().
  // Material Graph editor, scripted (headless tests): makes a graph, wires it through the same edits the canvas makes, assigns it to
  // `material` (~0u: the selection's) and returns a report. `broken`: also wires an error the panel must show on its node.
  std::string material_graph_demo(uint32_t material, bool broken);
  struct GraphEditor;   // the Material Graph panel's state (editor/material_graph_panel.cpp)
  // Script Graph editor, scripted (headless tests): builds a graph through the canvas's edits, saves it to scripts/<name>.igscript next to
  // the project, gives the selection a ScriptGraph that runs it, and returns a report. `broken`: also wires an error shown on its node.
  std::string script_graph_demo(bool broken);
  std::string script_graph_report();   // after a simulation: how many entities run the open graph and which of its nodes ran
  struct ScriptEditor;  // the Script Graph panel's state (editor/script_graph_panel.cpp)
  // Saves every script graph edited since it was last saved (Play and Save Project do it first). False if one could not be written.
  bool save_script_graphs();
  bool take_shader_reload() { const bool r = shader_reload_; shader_reload_ = false; return r; }
  void request_shader_reload() { shader_reload_ = true; }
  void shader_report(const std::string& summary, const std::string& errors, bool popup);   // popup: errors in a dialog, else in the console
  bool title_bar_drag_at(float x, float y) const;
  // Workspaces (editor/workspaces.h): switching keeps each one's layout. Unknown ids are ignored.
  void set_workspace(const std::string& id);
  void set_assets_dir(const std::string& dir) { files_.set_dir(dir); cb_root_ = std::filesystem::absolute(dir); }   // also the folder tree's root (without a project)
  const Workspace& current_workspace() const;
  std::string check_workspace() const;
  // Outliner eye / lock (editor state, not saved): hidden entities are not drawn, locked ones cannot be picked in the viewport; both cover children.
  bool hidden(uint64_t uid) const;
  bool locked(uint64_t uid) const;
  void set_hidden(uint64_t uid, bool on);
  void set_locked(uint64_t uid, bool on);   // scripted runs: "" when every panel of the current workspace exists and is docked, else what is wrong
  // Viewport tools (editor/tools.cpp, the strip on the left): Select (no gizmo), Move / Rotate / Scale, box select, measure, the terrain sculpt /
  // paint and foliage brushes, place, and the material eyedropper. tool_report() holds the last result of box select / measure / place /
  // eyedropper for scripted runs.
  enum class Tool : uint8_t { Select, Move, Rotate, Scale, BoxSelect, Measure, Sculpt, Paint, Foliage, Place, Eyedropper, Brush, Count };
  void set_tool(Tool t);
  bool set_tool(const std::string& name);   // by its id ("select", "move", ..., "eyedropper"); false if unknown
  Tool tool() const { return tool_; }
  static const char* tool_id(Tool t);
  const std::string& tool_report() const { return tool_report_; }
  // Brush tool (editor/brush_tools.cpp, docs/BRUSHES.md#in-the-editor): drag on a surface to draw a brush of the chosen shape; click a brush to select it and the face
  // under the mouse; drag the face handles of the selected brush to move its faces. The selected face's material and texture alignment are in the inspector.
  void set_brush_shape(int shape, bool subtract) { brush_shape_ = shape; brush_subtract_ = subtract; }
  void set_brush_height(float h) { brush_height_ = h; }
  int brush_face() const { return face_uid_ == doc_.primary() ? face_sel_ : -1; }
  void select_brush_face(uint64_t uid, int face) { doc_.select(uid); face_uid_ = uid; face_sel_ = face; }
  // New brush entities filling the world box mn..mx (stairs: one per step); selected; returns the first uid (0 if the box is too small).
  uint64_t create_brush(int shape, bool subtract, const float mn[3], const float mx[3]);
  const ::ignis::brush::BrushSystem& brush_system() const { return brushes_; }
  // BSP visibility (editor/bsp_view.cpp): cull the viewport with the brushes' PVS and / or draw the portals. The tree is rebuilt when brushes change.
  void set_pvs(bool cull, bool show);
  OcclusionCuller* occlusion_culler();          // SceneRenderOptions::occlusion of the viewport (null: none)
  const ::ignis::brush::PvsCulling& pvs() const { return pvs_; }
  uint32_t pvs_builds() const { return pvs_builds_; }
  // Brush editing modes of the Brush tool: 0 faces (draw, pick, face handles; Shift+drag a handle extrudes), 1 vertices, 2 edges, 3 clip.
  enum class BrushMode : int { Faces = 0, Vertices = 1, Edges = 2, Clip = 3, Count = 4 };
  void set_brush_mode(BrushMode m);
  BrushMode brush_mode() const { return brush_mode_; }
  // The edits behind those modes, each one undo step (scripted runs call them directly). Corners are indices into brush::brush_vertices of the brush;
  // `world_delta` is in world space. False when the result would not be a valid convex brush.
  bool brush_move_vertices(uint64_t uid, const std::vector<uint32_t>& corners, const float world_delta[3]);
  // A new brush pulled out of a face (same parent, transform, operation and order); its uid, 0 when it cannot be made.
  uint64_t brush_extrude(uint64_t uid, int face, float distance);
  // Cuts a brush by the world plane dot(n, p) == d. keep: 0 both (the front part becomes a new brush), 1 the back (dot < d), 2 the front. Returns the
  // number of brushes left from it (0: the plane does not cut it, nothing changed).
  int brush_clip(uint64_t uid, const float n_world[3], float d_world, int keep);
  // Bakes the visible faces of these brushes into one static mesh: written as a glTF next to the project (meshes/NAME.gltf; the project must have
  // been saved) and imported, placed where the brushes were; the brushes are deleted. One undo step. Returns the new entity, 0 on failure (*error).
  uint64_t convert_brushes_to_mesh(const std::vector<uint64_t>& uids, std::string* error = nullptr);
  void set_place_kind(int k) { place_kind_ = k; }   // Place tool: the primitive kind of create_primitive (0 empty .. 7 spot light), -1 the selected prefab
  // Content browser thumbnails (editor/thumbnails.cpp, docs/EDITOR.md#content-browser): models, prefabs and scenes are rendered by the host with
  // a second scene renderer, one per frame: thumbnail_job() hands out the next one (its own document, view and environment), and the host
  // returns the sRGB RGBA8 pixels with thumbnail_rendered() (or thumbnail_failed()). Images are scaled on the CPU. Results are cached as PNG
  // files keyed by path, size and modification time.
  struct ThumbJob {
    uint64_t id = 0;
    std::string path;
    std::unique_ptr<Document> doc;
    ViewSpec view;
    Environment env;
  };
  static constexpr uint32_t kThumbSize = 128;
  ThumbJob* thumbnail_job() { return thumb_job_.get(); }
  void thumbnail_rendered(const uint8_t* rgba_srgb, uint32_t w, uint32_t h, size_t row_pitch);
  void thumbnail_failed();
  void set_thumbnail_dir(const std::string& dir) { thumb_dir_ = dir; thumb_dir_set_ = true; }   // "" disables the disk cache
  std::string thumbnail_report() const;
  void release_thumbnails();   // after the ImGui renderer backend shut down (it frees the GPU textures), before the ImGui context goes
  void set_render_stats(const SceneRenderStats& s, float fps) { stats_ = s; fps_ = fps; }
  void set_backend_name(const std::string& n) { backend_ = n; }
  std::string window_title() const;
  void set_project_name(const std::string& name) { project_name_ = name; }   // the .ignisproject's name, for the title bar
  const std::string& project_name() const { return project_name_; }

  // ---- actions (also used by scripted runs) ---------------------------------------------------------------------------
  void log(const std::string& msg);
  void new_project();
  bool open_project(const std::string& path);
  bool save_project(const std::string& path = "");
  void import_gltf(const std::string& path, const float* at = nullptr);   // at: where the root goes (else in front of the camera, framed)
  bool reimport(size_t index);                                            // Document::reimport, with the generated assets out of the way
  uint32_t reimports() const { return reimports_; }
  // A file dropped on the window (window pixels, as ImGui sees them): handled at the next frame, by type: models are imported where they land,
  // prefabs placed there, .hdr becomes the environment, .ignis opens; anything else does what double-clicking it in the content browser does.
  void drop_file(const std::string& path, float x, float y, bool has_point = true);
  uint32_t drops_done() const { return drops_done_; }
  void open_import_settings(const std::string& model_path);
  ImportSettings& import_settings_edit() { return import_settings_edit_; }
  bool apply_import_settings_edit();   // writes the sidecar (removes it for the defaults) and reimports the model when it is in the scene
  void frame_selection();
  void frame_all();
  void set_filter(const std::string& f) { std::snprintf(filter_, sizeof filter_, "%s", f.c_str()); }
  void copy_paste();  // copies the selection and pastes it next to the originals (what Ctrl+C, Ctrl+V does)
  // Camera bookmarks (Document::bookmarks): Alt+1..9 recall, Alt+Shift+1..9 store; View > Bookmarks lists, adds and removes them.
  void save_bookmark(size_t slot = ~size_t(0));      // ~0: a new one
  bool recall_bookmark(size_t index);
  // Align: the primary selected entity takes the viewport camera's pose (keeping its scale), or the camera flies to the entity's pose.
  bool align_selection_to_view();
  bool align_view_to_selection();
  void view_preset(int axis);  // 0 top, 1 front, 2 right: looks at the selection (or the origin) from the current distance
  void reset_layout() { reset_layout_ = true; }
  void show_physics(bool colliders, bool joints) { show_colliders_ = colliders; show_joints_ = joints; }
  // Navigation (docs/NAVIGATION.md): the editor's NavSystem bakes from the document (and runs the agents while the simulation plays).
  nav::NavSystem& navigation() { return nav_; }
  bool bake_navmesh();                                    // the Navigation panel's Bake button; false (and a console error) when nothing walkable was found
  void show_navmesh(bool on) { show_navmesh_ = on; }
  void set_nav_test(uint64_t from, uint64_t to);          // draw the path between two entities (the panel's path test)
  // Game AI (docs/AI.md): the editor's AISystem runs AIAgent trees while the simulation plays; the AI panel shows and edits them.
  ai::AISystem& ai() { return ai_; }
  bool ai_apply_tree(const std::string& file, const std::string& tree, const std::string& json_text, std::string* error);   // replaces one tree of a loaded document (running agents rebind)
  bool ai_save_document(const std::string& file, std::string* error);
  void show_ai_gizmos(bool on) { show_ai_gizmos_ = on; }
  // Multiplayer testing (docs/NETWORKING.md): with it on, Play makes the scene a server and adds virtual clients over a simulated network; the Network panel shows their traffic.
  void set_multiplayer(bool on, int clients = 2) { net_enabled_ = on; net_cfg_.clients = clients; }
  NetPlay* netplay() { return netplay_.get(); }
  // Lockstep (peer-to-peer) testing (docs/NETWORKING.md): with it on, Play makes the scene peer 0 of a match with hidden peers over a simulated network; the project script simulates.
  void set_lockstep(bool on, int peers = 3) { ls_enabled_ = on; ls_cfg_.peers = peers; }
  LockstepPlay* lockstep() { return lockstep_.get(); }
  // Prefabs (see docs/EDITOR.md): the selection's primary entity becomes / is replaced by prefab files.
  bool make_prefab(const std::string& path);         // the primary selection becomes an instance of a new prefab file
  uint64_t instantiate_prefab(const std::string& path);  // places an instance in front of the camera and selects it
  void reload_prefabs();
  // Simulate in editor: physics runs on the live scene; Stop restores it exactly (the document is locked meanwhile).
  void play_simulation();   // starts, or resumes when paused
  void pause_simulation();
  void step_simulation();   // one fixed physics step (starts paused when stopped)
  void stop_simulation();
  void simulate_steps(int n) { play_simulation(); pause_simulation(); for (int i = 0; i < n; ++i) step_simulation(); }  // scripted runs: n fixed steps, left paused
  bool simulating() const { return doc_.simulating(); }
  // Animation preview (docs/EDITOR.md): clips and morph weights on the live scene, restored by stop. Never touches the undo history.
  AnimationPreview& animation() { return *anim_; }
  void stop_preview() { anim_->stop(); }
  void choose_script(const std::string& path) { doc_.set_script_path(path); }
  bool sim_paused() const { return sim_paused_; }
  uint64_t sim_steps() const { return sim_steps_; }
  Simulation* simulation() { return sim_.get(); }   // while simulating
  FlyCamera& camera() { return fly_; }
  // Audio (docs/AUDIO.md): the engine behind auditioning, previews and Simulate. The app opens the audio device on audio().engine().
  AudioPreview& audio() { return *audio_; }
  // Particles (docs/VFX.md): preview of the scene's ParticleEmitter components, and the effect editor (curves, gradient, emitter settings of the .vfx file).
  VfxPreview& vfx_preview() { return *vfxp_; }
  bool start_vfx_preview() { anim_->stop(); return vfxp_->start(); }
  void stop_vfx_preview() { vfxp_->stop(); }
  // Particle data for the viewport this frame: from Simulate, or from the preview (nullptr: none). Call once per frame before rendering.
  const ParticleFrame* particle_frame();
  void open_all_effect_sections(bool on) { fx_open_all_ = on; }   // scripted runs: draws every section (exercises the whole editor)
  void select_effect_emitter(int i) { fx_.emitter = i; }
  void scroll_effect_editor(float y) { fx_scroll_ = y; }   // scripted runs: scrolls the emitter settings (the curves are below the fold)
  bool load_effect_file(const std::string& path);   // opens a .vfx in the effect editor
  void focus_panel(const std::string& name) { focus_panel_ = name; }  // brings a docked window to the front (scripted runs)
  void show_audio_ranges(bool on) { show_audio_ = on; }
  // UI designer (docs/UI.md): edits a .ui file (outline, properties, undo) and previews it in the viewport with the real UI renderer.
  UiDesigner& ui_designer() { return *uid_; }
  bool open_ui_file(const std::string& path);          // loads it into the designer and shows it in the viewport
  void select_ui_node(const std::string& name);        // by the node's "name" (scripted runs)
  void set_designer_zoom(float z) { designer_zoom_ = z; }
  // What the viewport shows instead of the scene while the designer previews (null otherwise); device pixels of the viewport, drawn with designer_atlas().
  const ui::UiFrame* designer_frame() const { return designer_on_ && vp_visible_ ? &dframe_ : nullptr; }
  ui::GlyphAtlas* designer_atlas() { return &uid_->atlas; }
  // Terrain (docs/TERRAIN.md, docs/EDITOR.md): sculpt / paint the selected Terrain entity in the viewport. update_terrain() runs once per frame after frame():
  // it (skipped while the renderer has not yet synced the document's latest assets_revision) drives the TerrainSystem (chunks, LOD, partial refresh after brush strokes) and returns true when assets changed in a way the renderer can pick up with a
  // light sync() (appended / re-uploaded meshes and textures).
  bool update_terrain(uint64_t renderer_assets_revision, float dt = 1.f / 60.f);
  terrain::TerrainSystem& terrain() { return terrain_; }
  const WindFrame* wind_frame() const { return wind_.frame(); }   // SceneRenderOptions::wind
  terrain::WindSystem& wind() { return wind_; }
  sky::SkySystem& sky() { return sky_; }
  GiSystem& gi() { return gi_; }   // Lumina GI (GiVolume probes); the viewport traces a share of them every frame
  uint64_t create_terrain(uint32_t samples = 257);                       // a new terrain entity at the origin (selected); returns its uid
  Entity scene_sky() const;   // the first Sky (invalid: none)
  uint64_t add_sky();   // a Sky with Clouds and Weather (and a directional light if the scene has none), selected; returns its uid
  Entity scene_gi_volume() const;   // the first GiVolume (invalid: none)
  uint64_t add_gi_volume();          // a GiVolume around the scene's meshes (else 16 x 8 x 16 m at the origin), selected; returns its uid
  void show_gi_probes(bool on, int level = 0) { show_gi_probes_ = on; gi_probe_level_ = level; }
  size_t gi_probes_drawn() const { return gi_probes_drawn_; }   // probes the overlay drew last frame (scripted runs)
  void set_sky_preview(bool on, float hours_per_second) { sky_preview_ = on; sky_preview_speed_ = hours_per_second; }
  void set_sculpt(bool on) { sculpt_ = on; }
  bool sculpting() const { return sculpt_ && !doc_.locked(); }
  terrain::Brush& brush() { return brush_; }
  bool terrain_undo();                             // Ctrl+Z while sculpting
  bool terrain_redo();
  size_t terrain_undo_depth() const { return thist_.depth(); }
  // Writes the heightmap / splat map files of every terrain with unsaved edits next to the project (relative paths) and points the components at them. Returns false
  // (and logs) on failure. `project_path` decides the directory; empty = the current project.
  bool save_terrains(const std::string& project_path = "");   // also writes the .vox files of edited voxel volumes
  // Voxel volumes (VoxelTerrain entities): the same sculpt mode digs (left) / places (Shift) a sphere of cells at the cursor. Strokes have their own undo history.
  Entity selected_voxel() const;
  bool voxel_dab(Entity volume, const float world_center[3], bool place);   // one dig / place at a world point (also for scripted runs); records undo
  bool voxel_undo();
  bool voxel_redo();
  size_t voxel_undo_depth() const { return vundo_.size(); }
  float& voxel_radius() { return voxel_radius_; }
  int& voxel_material() { return voxel_material_; }
  terrain::VoxelSystem& voxels() { return voxel_; }
  // Scatter brush: with a Scatter entity selected, the sculpt-mode brush paints (left) / erases (Shift) its density mask (terrain/scatter.h, ScatterMask), so instances
  // grow only where you painted. Radius / strength / hardness are the terrain brush's. Mask strokes have their own undo; the mask is saved next to the project.
  Entity selected_scatter() const;
  bool scatter_dab(Entity scatter, const float world_point[3], bool erase, float dt);   // one dab at a world point (also for scripted runs); records undo, creates an empty mask if there is none
  bool scatter_undo();
  bool scatter_redo();
  size_t scatter_undo_depth() const { return sundo_.size(); }
  terrain::ScatterSystem& scatters() { return scatter_; }
  // Scripted runs: one brush stroke along a world-space polyline (frames each segment with the real dt-based dab loop). Returns false without an editable terrain.
  bool sculpt_stroke(const std::vector<std::array<float, 3>>& world_points, float seconds);

private:
  struct Projector;
  void build_default_scene();
  void main_menu();
  void shortcuts();
  bool action(const char* id) const;            // the action's shortcut was pressed this frame (editor_actions(); exact modifiers)
  std::string chord(const char* id) const;      // its shortcut as menu text ("" when unbound)
  void preferences_window();
  void title_bar();     // editor/chrome.cpp: the bars around the dock space
  void toolbar();
  void status_bar();
  void workspace_menu();                          // the workspace dropdown in the menu row, after the menus
  void stub_panel(const Workspace& ws);           // placeholder of a workspace whose tool comes later
  void build_layout(const Workspace& ws, ImGuiID dock);
  void draw_workspace_panels(const Workspace& ws);
  const char* entity_icon(uint64_t uid);          // editor/outliner.cpp
  void outliner_toggles(uint64_t uid);
  void sync_hidden();
  void show_flag_items();
  void bookmark_items();
  void viewport_header(ImVec2 origin, ImVec2 avail);   // editor/viewport_header.cpp: the chips along the top of the viewport
  std::string panel_id(const char* name) const;   // "Name###workspace/Name": a panel shown by several workspaces is one window per workspace
  bool shows(const char* panel) const { return workspace_has(current_workspace(), panel); }
  void recent_menu();
  void sync_settings(float dt);                 // layout and camera speed into settings_, debounced save
  void hierarchy_panel();
  void hierarchy_node(const Hierarchy& h, uint64_t uid);
  void hierarchy_filtered();
  bool frame_entities(const std::vector<uint64_t>& roots);
  void inspector_panel();
  void component_ui(uint64_t uid, ComponentId comp);
  void prefab_inspector(uint64_t uid);
  void joint_handles_ui(const Projector& pj, ImDrawList* dl, const ViewSpec& v);
  void physics_presets_menu();
  void tick_simulation(float dt);
  void animation_panel();
  void audio_panel();
  void vfx_panel();
  void vfx_emitter_ui(vfx::EmitterDef& e);
  void set_effect_path(int emitter, int kind, const std::string& path);
  void audio_meter(const char* label, float peak_lin, float hold_db);
  void ui_designer_panel();
  void designer_outline(const UiPath& p);
  void designer_properties();
  void designer_prop_row(const UiPath& p, const UiKeyDef& k);
  void designer_viewport(const ImVec2& origin, const ImVec2& size);
  void designer_ensure_fonts();
  IgnisInput script_input() const;
  IgnisPointer script_pointer() const;
  void prefab_items(uint64_t uid);  // menu entries shared by the Prefab menu and the hierarchy context menu
  void viewport_panel();
  void draw_overlays(const Projector& pj, ImDrawList* dl);
  void draw_gizmo(const ImVec2& origin, const ImVec2& size);
  void assets_panel();
  void terrain_panel();
  void nav_panel();
  void nav_overlays(const Projector& pj, ImDrawList* dl);
  void ai_panel();
  void net_panel();
  void lockstep_panel();
  void layers_panel();
  void sky_panel();          // sky_panel.cpp: the Sky & Weather panel
  void gi_panel();           // gi_panel.cpp: the Lumina GI panel
  void gi_overlays(const Projector& pj, ImDrawList* dl);   // the probes in the viewport (editor_ui.cpp)
  // tools.cpp
  void tool_strip();
  void tool_sync();
  void tool_viewport(ImDrawList* dl, const ViewSpec& v);   // the active tool's viewport input and drawing (after the gizmo)
  void brush_bar(ImVec2 origin, ImVec2 avail);
  bool surface_hit(const ViewSpec& v, ImVec2 mouse, float out[3], uint64_t* uid, bool skip_locked);
  bool gizmo_tool() const { return tool_ == Tool::Move || tool_ == Tool::Rotate || tool_ == Tool::Scale; }
  bool brush_tool() const { return tool_ == Tool::Sculpt || tool_ == Tool::Paint || tool_ == Tool::Foliage; }
  bool click_tool() const { return tool_ == Tool::Measure || tool_ == Tool::Place || tool_ == Tool::Eyedropper || tool_ == Tool::Brush; }   // a click does not select
  // brush_tools.cpp
  void brush_tool_viewport(ImDrawList* dl, const ViewSpec& v);
  void brush_tool_bar();
  void brush_inspector(uint64_t uid, void* brush_bytes, bool* changed, bool* begin, bool* end);
  bool brush_pick(const ViewSpec& v, ImVec2 mouse, uint64_t* uid, int* face, float* t);
  int brush_shape_ = 0;
  bool brush_subtract_ = false;
  float brush_height_ = 3.f, brush_grid_ = 0.5f;
  int brush_sides_ = 12, brush_steps_ = 8;
  bool brush_press_ = false, brush_drawing_ = false;
  ImVec2 brush_press_pos_{};
  float brush_a_[3] = {}, brush_b_[3] = {};
  void brush_edit_viewport(ImDrawList* dl, const ViewSpec& v);   // vertex / edge modes
  void brush_clip_viewport(ImDrawList* dl, const ViewSpec& v);   // clip mode
  void brush_clip_apply();
  BrushMode brush_mode_ = BrushMode::Faces;
  std::vector<uint32_t> vert_sel_;          // selected corners (vertex mode) or edges (edge mode) of the primary brush
  uint64_t vert_uid_ = 0;                   // the brush vert_sel_ belongs to
  int vert_hover_ = -1, vert_drag_ = -1;    // handle under the mouse / being dragged (-1: none)
  int vert_axis_ = 1;                       // world axis normal to the drag plane
  float vert_drag_origin_[3] = {}, vert_drag_done_[3] = {};
  std::vector<std::byte> vert_drag_start_;  // the brush when the drag began
  bool extrude_ = false;                    // the face drag extrudes a new brush instead of moving the face
  float extrude_dist_ = 1.f;                // the inspector's Extrude amount
  int extrude_request_ = -1;                // the inspector's Extrude button: this face of the primary brush (done at the start of the next frame)
  bool convert_pending_ = false;            // the inspector asked to convert the selected brushes (done at the start of the next frame)
  uint64_t extrude_uid_ = 0;
  bool clip_has_ = false, clip_dragging_ = false;
  int clip_keep_ = 0;                       // 0 both, 1 back, 2 front
  float clip_n_[3] = {0, 1, 0}, clip_d_ = 0.f;   // the clip plane (world)
  ImVec2 clip_p0_{}, clip_p1_{};
  uint64_t face_uid_ = 0;
  int face_sel_ = -1;
  int face_drag_ = -1, face_hover_ = -1;
  float face_drag_px_[2] = {}, face_drag_dir_[2] = {}, face_drag_units_ = 0.f, face_drag_done_ = 0.f;
  std::vector<std::byte> face_drag_start_;
  Tool tool_ = Tool::Move;
  std::string tool_report_;
  bool box_drag_ = false, measure_drag_ = false, measure_has_ = false;
  ImVec2 box_a_{};
  float measure_a_[3] = {}, measure_b_[3] = {};
  int place_kind_ = 1;
  bool place_at_ = false;   // spawn_point() returns place_pos_ (the Place tool's click)
  float place_pos_[3] = {};
  ImVec2 brush_bar_min_{}, brush_bar_max_{};
  void net_overlays(const Projector& pj, ImDrawList* dl);
  void ai_overlays(const Projector& pj, ImDrawList* dl);
  void ai_node_ui(const ai::Tree& tree, uint32_t id, const ai::Runner* runner);
  std::string ai_document_path(const std::string& file) const;
  void material_panel();
  void instance_params(uint32_t idx);
  // ---- Material Graph workspace (editor/material_graph_panel.cpp, docs/MATERIALS.md) ----
  std::shared_ptr<GraphEditor> graph_ed_;   // made on first use
  GraphEditor& graph_editor();
  bool graph_focused_ = false;              // the graph canvas has focus: Undo / Redo / Delete act on the graph
  void material_graph_panel();
  void graph_undo();
  void graph_redo();
  // ---- Scripting workspace: visual scripts (editor/script_graph_panel.cpp, docs/VISUAL_SCRIPTING.md) ----
  std::shared_ptr<ScriptEditor> script_ed_;
  ScriptEditor& script_editor();
  bool script_focused_ = false;             // the script canvas has focus: Undo / Redo / Delete act on the graph
  void script_graph_panel();
  void script_undo();
  void script_redo();
  uint32_t selected_material() const;
  uint32_t material_sel_ = 0;
  void terrain_viewport(ImDrawList* dl, const ViewSpec& v);
  Entity selected_terrain() const;
  bool brush_target(const float origin[3], const float dir[3], float* local_x, float* local_z, float* radius_local, terrain::TerrainHit* hit_out = nullptr);
  void meshes_panel();
  void console_panel();
  void modals();
  void guard_unsaved(std::function<void()> action);
  void error(const std::string& msg);
  void spawn_point(float out[3]) const;
public:
  bool shadows_enabled() const { return shadows_; }
  // Viewport quality toggles (View menu): soft shadows, ambient occlusion, bloom.
  struct RenderSettings {
    float shadow_softness = 0.5f;
    bool ssao = true;
    float ssao_radius = 0.6f, ssao_strength = 1.f;
    bool bloom = true;
    float bloom_threshold = 1.f, bloom_intensity = 0.25f;
    bool taa = false;
    float taa_blend = 0.1f;
    float exposure = 1.f, contrast = 1.f, saturation = 1.f, vignette = 0.f;
    bool dof = false;
    float dof_focus = 10.f, dof_range = 2.f, dof_blur = 8.f;
  };
  const RenderSettings& render_settings() const { return render_; }
private:
  void create_primitive(const std::string& name, int kind);
  bool entity_bounds(uint64_t uid, float lo[3], float hi[3]) const;
  void delete_selection();
  void duplicate_selection();
  void copy_selection(bool cut = false);
  void paste(bool as_child = false);

  Document& doc_;
  EditorSettings settings_;
  std::string settings_path_;
  bool settings_dirty_ = false, style_dirty_ = false, prefs_open_ = false, srgb_target_ = true;
  // Project Settings window (editor/project_settings_panel.cpp)
  void project_settings_window();
  void project_settings_follow(const std::string& project_file, bool loading);   // the project file changed: maybe a new folder
  void load_project_settings_from(const std::string& dir);
  bool ps_field_row(const SettingField& f);
  bool ps_scene_defaults(const std::string& query, size_t* count_only = nullptr);   // count_only: just counts the matching rows
  ProjectSettings project_;
  InputActionMap input_map_;
  std::function<bool(InputKey)> scripted_keys_;
  float applied_bus_db_[5] = {0, 0, 0, 0, 0};   // the project's bus volumes as last given to the audio engine (Simulate)
  void update_input_actions();
  void apply_project_audio(bool simulating);
  bool ps_action_editor(const std::string& query);
  std::string ps_root_, ps_category_ = "Rendering", ps_status_;
  bool ps_root_fixed_ = false, ps_open_ = false, ps_dirty_ = false;
  float ps_save_timer_ = 0.f;
  char ps_search_[128] = "";
  size_t ps_rows_ = 0;
  // packaging and the asset cache (editor/package_panel.cpp)
  void package_update();
  void package_window();
  void asset_cache_preferences();
  std::shared_ptr<struct PackageJob> pkg_job_;
  std::string pkg_result_, cache_root_;
  char pkg_out_[1024] = "";
  bool pkg_open_ = false, pkg_strip_ = true, pkg_zip_ = true, pkg_runtime_ = true;
  uint32_t cache_limit_applied_ = ~0u;
  // plugins (editor/plugins_panel.cpp)
  void plugins_update(float dt);
  void plugins_window();
  std::string plugin_engine_dir_, plugins_root_, plugins_selected_;
  bool plugins_scanned_ = false, plugins_open_ = false;
  size_t plugin_panels_drawn_ = 0;
  float settings_save_timer_ = 0.f, dpi_ = 1.f;
  std::string capture_action_;                  // Preferences: the action waiting for a key chord
  WindowState win_state_;
  WindowCommand win_cmd_ = WindowCommand::None;
  float title_rect_[4] = {0, 0, 0, 0};              // x0 y0 x1 y1 of the title bar (empty when hidden)
  std::vector<std::array<float, 4>> title_items_;   // its buttons: not draggable
  float frame_ms_ = 0.f;                            // smoothed frame time for the toolbar
  std::vector<std::string> pending_focus_;          // panels to bring to the front after a layout was built
  int pending_focus_frames_ = 0;
  std::unordered_set<uint64_t> hidden_, locked_;
  ImVec2 vp_header_min_{0, 0}, vp_header_max_{0, 0};
  // Content browser (editor/content_browser.cpp); the folder shown is files_.dir().
  struct CbEntry { std::string path, name; bool dir = false; int kind = -1; };
  std::vector<CbEntry> cb_entries_;
  std::filesystem::path cb_scanned_, cb_root_;
  float cb_scan_age_ = 0.f, cb_tile_ = 84.f;
  int cb_kind_ = 0;
  char cb_search_[128] = "";
  void cb_scan(const std::filesystem::path& dir);
  void cb_tree(const std::filesystem::path& dir, int depth);
  void cb_activate(const std::string& path);
  // thumbnails.cpp: content browser previews
  bool thumbnail(const std::string& path, ImTextureRef* out);   // true with the picture once it is ready; else queues it (false meanwhile)
  void thumb_update();                                          // once per frame: cache loads, image decodes, the next GPU job
  struct Thumb {
    ImTextureData* tex = nullptr;
    int state = 0;   // 0 queued, 1 ready, 2 none (unsupported, failed, over the limit)
  };
  std::unordered_map<std::string, Thumb> thumbs_;
  std::deque<std::string> thumb_queue_;
  std::unique_ptr<ThumbJob> thumb_job_, thumb_retired_;
  uint64_t thumb_next_id_ = 1;
  std::string thumb_dir_;
  bool thumb_dir_set_ = false;
  size_t thumb_rendered_ = 0, thumb_from_cache_ = 0, thumb_textures_ = 0;
  bool thumb_make_texture(Thumb& t, const uint8_t* rgba_srgb, uint32_t w, uint32_t h);
  std::string thumb_cache_path(const std::string& path) const;
  FlyCamera fly_;
  terrain::TerrainSystem terrain_;
  GraphTextures graph_tex_;   // material graphs' texture parameters, loaded into doc_.assets (generated: detached like terrain)
  terrain::VoxelSystem voxel_;
  terrain::WaterSystem water_;
  ::ignis::brush::BrushSystem brushes_;   // CSG of the scene's Brush entities: generated surfaces (never saved)
  ::ignis::brush::PvsCulling pvs_;          // BSP visibility (bsp_view.cpp)
  bool pvs_cull_ = false, pvs_show_ = false, pvs_built_ = false, pvs_dirty_ = false;
  uint64_t pvs_sig_ = 0;
  // importing (import_view.cpp)
  struct Drop {
    std::string path;
    float x = 0.f, y = 0.f;
    bool has_point = false;
  };
  std::vector<Drop> drops_;
  uint32_t drops_done_ = 0, reimports_ = 0;
  std::vector<std::pair<int64_t, int64_t>> import_times_;   // per import: the file's and its sidecar's modification times
  float watch_clock_ = 0.f;
  bool import_settings_open_ = false;
  std::string import_settings_path_;
  ImportSettings import_settings_edit_;
  void detach_generated();
  void remember_import_times();
  void watch_imports(float dt);
  void handle_drops(const ViewSpec& v);
  void drop_audio_source(const std::string& path, const float at[3]);   // an entity with a playing AudioSource for a dropped clip
  void import_settings_window();
  void thumb_forget(const std::string& path) { thumbs_.erase(path); }
  uint32_t pvs_builds_ = 0;
  void update_pvs(bool brushes_changed);
  void pvs_menu();
  void pvs_overlays(const brushview::Proj& pj, ImDrawList* dl);
  terrain::ScatterSystem scatter_;
  terrain::WindSystem wind_;
  GiSystem gi_;
  sky::SkySystem sky_;      // time of day + atmosphere; the clock runs only while playing
  bool sky_preview_ = false;          // the Sky & Weather panel's time-lapse (the editor's sky only)
  float sky_preview_speed_ = 1.f;     // hours per second
  nav::NavSystem nav_{doc_.nav};
  bool show_navmesh_ = false, show_nav_gizmos_ = true;
  uint64_t nav_test_a_ = 0, nav_test_b_ = 0;
  nav::Path nav_test_path_;
  std::string nav_error_;
  double nav_bake_ms_ = 0;
  void nav_update_test();
  ai::AISystem ai_{doc_.ai};
  bool show_ai_gizmos_ = true, show_ai_labels_ = true;
  std::string project_name_;
  bool show_gi_probes_ = false;
  int gi_probe_level_ = 0;
  float gi_probe_size_ = 5.f;
  size_t gi_probes_drawn_ = 0;
  std::string ai_loaded_file_, ai_doc_error_, ai_edit_key_, ai_edit_error_;
  std::vector<char> ai_edit_buf_;
  terrain::Brush brush_;
  struct VoxelStroke { std::unordered_map<uint32_t, std::pair<uint8_t, uint8_t>> cells; };  // flat cell index -> (before, after)
  std::vector<VoxelStroke> vundo_, vredo_;
  VoxelStroke vcur_;
  bool vstroking_ = false;
  uint64_t vhist_uid_ = 0;
  float voxel_radius_ = 3.f;
  int voxel_material_ = 1;
  struct MaskSnap { std::vector<uint8_t> v; };
  std::vector<MaskSnap> sundo_, sredo_;
  MaskSnap scur_;
  bool sstroking_ = false;
  uint64_t shist_uid_ = 0;
  void scatter_panel(Entity e);
  void scatter_viewport(ImDrawList* dl, const ViewSpec& v, Entity e);
  bool scatter_terrain_local(Entity scatter, const float world_point[3], float* lx, float* lz, float* scale) const;
  void voxel_panel(Entity e);
  void voxel_viewport(ImDrawList* dl, const ViewSpec& v, Entity e);
  void voxel_apply(Entity e, const VoxelStroke& s, bool redo);
  terrain::TerrainHistory thist_;
  bool sculpt_ = false, stroking_ = false;
  uint64_t thist_uid_ = 0;                         // the terrain thist_ belongs to
  uint64_t terrain_epoch_ = 0, terrain_assets_rev_ = ~uint64_t(0);
  float terrain_hit_[3] = {}, terrain_hit_n_[3] = {0, 1, 0};
  bool terrain_hover_ = false;
  std::string terrain_msg_;
  ImTextureID vp_tex_ = 0;
  bool vp_visible_ = false;
  uint32_t vp_px_w_ = 0, vp_px_h_ = 0;
  float vp_aspect_ = 16.f / 9.f;
  ImVec2 vp_origin_{0, 0}, vp_size_{1, 1};
  bool looking_ = false, vp_hovered_ = false, vp_focused_ = false;
  bool click_armed_ = false;
  ImVec2 click_pos_{0, 0};
  bool gizmo_was_using_ = false;
  int gizmo_op_ = 0;      // 0 translate, 1 rotate, 2 scale
  char filter_[64] = {};                                           // hierarchy name filter
  bool show_colliders_ = false, show_joints_ = false;  // draw every collider / joint (selected ones are always drawn)
  std::unique_ptr<Simulation> sim_;
  std::unique_ptr<NetPlay> netplay_;   // declared after sim_: destroyed first (its server session feeds the simulation's script)
  NetPlayConfig net_cfg_;
  bool net_enabled_ = false, show_net_ghosts_ = true;
  int net_ghost_client_ = 0;
  std::string net_error_;
  std::unique_ptr<LockstepPlay> lockstep_;   // declared after sim_: destroyed first (its local session feeds the simulation's script)
  LockstepPlayConfig ls_cfg_;
  bool ls_enabled_ = false;
  std::string ls_error_;
  std::unique_ptr<AnimationPreview> anim_;
  std::unique_ptr<AudioPreview> audio_;
  std::unique_ptr<VfxPreview> vfxp_;
  float fx_scroll_ = -1.f;
  bool fx_open_all_ = false;
  struct EffectEdit {
    std::string path;
    vfx::EffectDef def;
    vfx::EffectDef last;                      // the definition as of the previous frame (the state an undo step returns to)
    std::vector<vfx::EffectDef> undo, redo;   // one entry per edit session (a drag is one)
    bool loaded = false, dirty = false, changed = false, in_edit = false, check_pending = false;
    int emitter = 0;
    std::string error, warning;               // error: load / save failure; warning: what finalize() says about the current edit
  } fx_;
  std::unique_ptr<UiDesigner> uid_;
  bool designer_on_ = false, designer_fonts_tried_ = false;
  ui::UiFrame dframe_;
  float designer_zoom_ = 1.f;
  std::string designer_msg_;
  audio::EngineStats audio_stats_;
  float meter_hold_db_[audio::kMaxChannels] = {};
  bool show_audio_ = false;
  std::string focus_panel_, audio_error_, mixer_edit_;
  std::vector<char> mixer_buf_;
  std::string audition_info_;
  bool sim_paused_ = false;
  float last_dt_ = 1.f / 60.f;   // the previous frame's time step (particle trails age by it)
  uint64_t sim_steps_ = 0;
  bool handle_hover_ = false, handle_drag_ = false;
  uint64_t handle_uid_ = 0;
  HandleKind handle_kind_ = HandleKind::AnchorA;
  bool gizmo_local_ = false, show_grid_ = true, show_overlays_ = true, shadows_ = true;
  RenderSettings render_;
  float fov_deg_ = 60.f;

  bool quit_ = false, reset_layout_ = false, shader_reload_ = false;
  bool want_unsaved_popup_ = false, want_error_popup_ = false;
  std::function<void()> pending_action_;
  std::string error_;
  FileDialog dialog_;
  FileBrowser files_;
  std::string files_selected_;
  uint64_t rename_uid_ = 0;
  bool rename_focus_ = false;
  struct EulerCache { uint64_t uid = 0; float quat[4] = {0, 0, 0, 1}; float euler[3] = {0, 0, 0}; } euler_;
  std::deque<std::string> log_;
  bool log_scroll_ = false;
  SceneRenderStats stats_;
  float fps_ = 0;
  std::string backend_;
  std::unique_ptr<PluginManager> plugins_;   // last: destroyed first, while log_ (its unload messages go there) still exists
};

// A colour for ImGui overlays that looks the same on sRGB and linear framebuffers (what the editor uses for its own drawing).
ImU32 overlay_color(float r, float g, float b, float a = 1.f);

}  // namespace ignis::editor
