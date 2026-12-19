#include "editor_ui.h"
#include "editor_icons.h"
#include "brush_view.h"
#include "theme.h"
#include "asset/image.h"
#include "physics/character.h"
#include "physics/physics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include <imgui_internal.h>
#include <ImGuizmo.h>

namespace ignis::editor {
namespace fs = std::filesystem;

namespace {
constexpr const char* kLayoutKey = "dock";   // settings_.layouts entry holding Dear ImGui's .ini text
}  // namespace

namespace {
using theme::lin;
ImU32 C(float r, float g, float b, float a = 1.f) { return theme::col(r, g, b, a); }
}  // namespace
ImU32 overlay_color(float r, float g, float b, float a) { return C(r, g, b, a); }
namespace {

Mat4 gl_projection(const Mat4& p) {  // clip depth [0,1] -> [-1,1] (what ImGuizmo expects)
  Mat4 o = p;
  for (int c = 0; c < 4; ++c) o.at(2, c) = 2.f * p.at(2, c) - p.at(3, c);
  return o;
}

void xform_point(const Mat4& m, const float p[3], float out[3]) {
  for (int r = 0; r < 3; ++r) out[r] = m.at(r, 0) * p[0] + m.at(r, 1) * p[1] + m.at(r, 2) * p[2] + m.at(r, 3);
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return s;
}

const char* kProjectExt = ".ignis";
}  // namespace

// ---- screen-space projection helper for overlays --------------------------------------------------------------------------
struct EditorUi::Projector {
  Mat4 vp;
  ImVec2 origin, size;
  void clip(const float p[3], float c[4]) const {
    for (int r = 0; r < 4; ++r) c[r] = vp.at(r, 0) * p[0] + vp.at(r, 1) * p[1] + vp.at(r, 2) * p[2] + vp.at(r, 3);
  }
  ImVec2 screen(const float c[4]) const {
    const float x = c[0] / c[3] * 0.5f + 0.5f, y = c[1] / c[3] * 0.5f + 0.5f;
    return ImVec2(origin.x + x * size.x, origin.y + (1.f - y) * size.y);
  }
  bool point(const float p[3], ImVec2* out) const {
    float c[4];
    clip(p, c);
    if (c[2] < 0 || c[3] <= 1e-6f) return false;
    *out = screen(c);
    return true;
  }
  // Line clipped against the near plane (clip z >= 0).
  void line(ImDrawList* dl, const float a[3], const float b[3], ImU32 col, float th = 1.f) const {
    float ca[4], cb[4];
    clip(a, ca);
    clip(b, cb);
    if (ca[2] < 0 && cb[2] < 0) return;
    if (ca[2] < 0 || cb[2] < 0) {
      float* out = ca[2] < 0 ? ca : cb;
      const float* in = ca[2] < 0 ? cb : ca;
      const float t = in[2] / (in[2] - out[2]);
      for (int i = 0; i < 4; ++i) out[i] = in[i] + (out[i] - in[i]) * t;
    }
    if (ca[3] <= 1e-6f || cb[3] <= 1e-6f) return;
    dl->AddLine(screen(ca), screen(cb), col, th);
  }
};

EditorUi::EditorUi(Document& doc) : doc_(doc), files_(".") {
  terrain_.set_image_loader(load_image_rgba);   // TerrainLayers images
  gi_.set_ground([this](float x, float z, float* y, float rgb[3]) { return terrain_.surface_at(doc_.world, x, z, y, rgb); },   // terrains as a coarse grid
                 [this](Entity e) { return doc_.world.has<terrain::TerrainChunk>(e) || doc_.world.has<terrain::ScatterCell>(e); });
  anim_ = std::make_unique<AnimationPreview>(doc_);
  audio_ = std::make_unique<AudioPreview>();
  vfxp_ = std::make_unique<VfxPreview>(doc_, &audio_->engine(), &audio_->bank());
  vfxp_->set_wind(&wind_);
  uid_ = std::make_unique<UiDesigner>();
  fly_.position[0] = 6;
  fly_.position[1] = 4.5f;
  fly_.position[2] = 8;
  const float origin[3] = {0, 0.5f, 0};
  fly_.look_at(origin);
}

// ---- style ----------------------------------------------------------------------------------------------------------------------
void EditorUi::setup_style(bool srgb_target, float dpi) {
  srgb_target_ = srgb_target;
  dpi_ = dpi;
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigDragClickToInputText = true;
  io.ConfigWindowsMoveFromTitleBarOnly = true;
  io.IniFilename = nullptr;   // panel layouts live in the editor settings file (every workspace's dock space is in the one .ini text)
  theme::load_fonts();
  theme::apply(settings_.accent, settings_.ui_scale, dpi_, srgb_target_);
  ImGuizmo::AllowAxisFlip(false);
}

void EditorUi::before_frame() {
  if (!style_dirty_) return;
  style_dirty_ = false;
  theme::apply(settings_.accent, settings_.ui_scale, dpi_, srgb_target_);
}

// ---- helpers --------------------------------------------------------------------------------------------------------------------
void EditorUi::log(const std::string& msg) {
  log_.push_back(msg);
  while (log_.size() > 500) log_.pop_front();
  log_scroll_ = true;
  std::fprintf(stderr, "[editor] %s\n", msg.c_str());
}

void EditorUi::error(const std::string& msg) {
  error_ = msg;
  want_error_popup_ = true;
  log("error: " + msg);
}

std::string EditorUi::window_title() const {
  std::string name = !project_name_.empty() ? project_name_ : doc_.project_path().empty() ? "Untitled" : fs::path(doc_.project_path()).filename().string();
  return name + (doc_.dirty() ? "*" : "") + (doc_.simulating() ? (sim_paused_ ? " [paused]" : " [simulating]") : "") + " - Ignis Editor";
}

ViewSpec EditorUi::view() const {
  ViewSpec v;
  v.view = affine_inverse(compose(fly_.transform()));
  v.proj = perspective(fov_deg_ * 3.14159265f / 180.f, vp_aspect_, 0.1f, 2000.f);
  for (int i = 0; i < 3; ++i) v.position[i] = fly_.position[i];
  return v;
}

void EditorUi::spawn_point(float out[3]) const {
  if (place_at_) {   // the Place tool's click
    for (int i = 0; i < 3; ++i) out[i] = place_pos_[i];
    return;
  }
  float f[3];
  fly_.forward_vector(f);
  for (int i = 0; i < 3; ++i) out[i] = fly_.position[i] + f[i] * 5.f;
  out[1] = std::max(out[1], 0.f);  // don't spawn below the ground plane
}

void EditorUi::create_primitive(const std::string& name, int kind) {
  Transform t;
  spawn_point(t.position);
  uint64_t u = 0;
  switch (kind) {
    case 0: u = doc_.create_entity(name, 0, &t); break;
    case 1: u = doc_.create_mesh_entity(name, Document::kBuiltinCube, 0, &t); break;
    case 2: u = doc_.create_mesh_entity(name, Document::kBuiltinSphere, 0, &t); break;
    case 3: u = doc_.create_mesh_entity(name, Document::kBuiltinPlane, 0, &t); break;
    case 4: u = doc_.create_camera_entity(name, 0, &t); break;
    case 5: u = doc_.create_light_entity(name, LightType::Directional, 0, &t); break;
    case 6: t.position[1] += 2.f; u = doc_.create_light_entity(name, LightType::Point, 0, &t); break;
    case 7: t.position[1] += 3.f; u = doc_.create_light_entity(name, LightType::Spot, 0, &t); break;
  }
  doc_.select(u);
}

bool EditorUi::entity_bounds(uint64_t uid, float lo[3], float hi[3]) const {
  Entity e = doc_.find(uid);
  if (!e.valid()) return false;
  auto* wm = doc_.world.get<WorldMatrix>(e);
  if (!wm) return false;
  auto* mr = doc_.world.get<MeshRenderer>(e);
  for (int i = 0; i < 3; ++i) { lo[i] = 1e30f; hi[i] = -1e30f; }
  bool any = false;
  if (mr && mr->mesh < doc_.assets.meshes.size()) {
    for (const SubMesh& sm : doc_.assets.meshes[mr->mesh].submeshes)
      for (int k = 0; k < 8; ++k) {
        const float p[3] = {(k & 1) ? sm.bmax[0] : sm.bmin[0], (k & 2) ? sm.bmax[1] : sm.bmin[1], (k & 4) ? sm.bmax[2] : sm.bmin[2]};
        float w[3];
        xform_point(wm->m, p, w);
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], w[a]); hi[a] = std::max(hi[a], w[a]); }
        any = true;
      }
  }
  if (!any) {
    for (int a = 0; a < 3; ++a) lo[a] = hi[a] = wm->m.at(a, 3);
    return true;
  }
  return true;
}

void EditorUi::frame_selection() { frame_entities(doc_.selection()); }
void EditorUi::frame_all() { frame_entities(doc_.hierarchy().roots); }

void EditorUi::save_bookmark(size_t slot) {
  CameraBookmark b;
  b.name = slot < doc_.bookmarks.size() ? doc_.bookmarks[slot].name : "View " + std::to_string(doc_.bookmarks.size() + 1);
  for (int i = 0; i < 3; ++i) b.position[i] = fly_.position[i];
  b.yaw = fly_.yaw; b.pitch = fly_.pitch;
  if (slot < doc_.bookmarks.size()) { doc_.bookmarks[slot] = b; doc_.mark_modified(); }
  else if (doc_.bookmarks.size() < 9) doc_.add_bookmark(b);
  else { doc_.bookmarks.back() = b; doc_.mark_modified(); }
}

bool EditorUi::recall_bookmark(size_t index) {
  if (index >= doc_.bookmarks.size()) return false;
  const CameraBookmark& b = doc_.bookmarks[index];
  for (int i = 0; i < 3; ++i) fly_.position[i] = b.position[i];
  fly_.yaw = b.yaw; fly_.pitch = b.pitch;
  return true;
}

bool EditorUi::align_selection_to_view() {
  const uint64_t u = doc_.primary();
  if (!u || doc_.locked()) return false;
  const Entity e = doc_.find(u);
  const Transform* et = e.valid() ? doc_.world.get<Transform>(e) : nullptr;
  if (!et) return false;
  Mat4 pw, pinv;
  if (Entity par = doc_.find(doc_.parent_of(u)); par.valid())
    if (auto* pwm = doc_.world.get<WorldMatrix>(par)) pw = pwm->m;
  if (!invert(pw, &pinv)) return false;
  Transform nt = decompose(pinv * compose(fly_.transform()));
  for (int i = 0; i < 3; ++i) nt.scale[i] = et->scale[i];   // only the pose
  doc_.set_component(u, doc_.core.transform, &nt);
  return true;
}

bool EditorUi::align_view_to_selection() {
  const uint64_t u = doc_.primary();
  const Entity e = u ? doc_.find(u) : Entity{};
  const WorldMatrix* w = e.valid() ? doc_.world.get<WorldMatrix>(e) : nullptr;
  if (!w) return false;
  const Transform t = decompose(w->m);
  // forward = rotation applied to -Z
  const float x = t.rotation[0], y = t.rotation[1], z = t.rotation[2], q = t.rotation[3];
  const float f[3] = {-2.f * (x * z + q * y), -2.f * (y * z - q * x), -(1.f - 2.f * (x * x + y * y))};
  for (int i = 0; i < 3; ++i) fly_.position[i] = t.position[i];
  fly_.yaw = std::atan2(-f[0], -f[2]);
  fly_.pitch = std::clamp(std::asin(std::clamp(f[1], -1.f, 1.f)), -1.5533430f, 1.5533430f);
  return true;
}

void EditorUi::view_preset(int axis) {
  float c[3] = {0, 0, 0};
  {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    bool any = false;
    for (uint64_t u : doc_.selection()) {
      float l[3], h[3];
      if (!entity_bounds(u, l, h)) continue;
      for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], l[a]); hi[a] = std::max(hi[a], h[a]); }
      any = true;
    }
    if (any) for (int a = 0; a < 3; ++a) c[a] = 0.5f * (lo[a] + hi[a]);
  }
  float dist = std::sqrt((fly_.position[0] - c[0]) * (fly_.position[0] - c[0]) + (fly_.position[1] - c[1]) * (fly_.position[1] - c[1]) + (fly_.position[2] - c[2]) * (fly_.position[2] - c[2]));
  dist = std::max(dist, 3.f);
  fly_.yaw = axis == 2 ? 1.5707963f : 0.f;
  fly_.pitch = axis == 0 ? -1.5533430f : 0.f;  // (the camera clamps at 89 degrees)
  float f[3];
  fly_.forward_vector(f);
  for (int i = 0; i < 3; ++i) fly_.position[i] = c[i] - f[i] * dist;
}

bool EditorUi::frame_entities(const std::vector<uint64_t>& roots) {
  float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
  bool any = false;
  const Hierarchy hier = doc_.hierarchy();
  std::vector<uint64_t> todo(roots.begin(), roots.end());
  while (!todo.empty()) {  // selected entities and everything below them
    const uint64_t u = todo.back();
    todo.pop_back();
    for (uint64_t k : hier.kids(u)) todo.push_back(k);
    float l[3], h[3];
    if (!entity_bounds(u, l, h)) continue;
    for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], l[a]); hi[a] = std::max(hi[a], h[a]); }
    any = true;
  }
  if (!any) return false;
  const float c[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
  const float r = std::max(0.5f, 0.5f * std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2])));
  float f[3];
  fly_.forward_vector(f);
  for (int i = 0; i < 3; ++i) fly_.position[i] = c[i] - f[i] * r * 2.6f;
  return true;
}

// ---- project actions --------------------------------------------------------------------------------------------------------------
void EditorUi::build_default_scene() {
  Transform t;
  const uint64_t ground = doc_.create_mesh_entity("Ground", Document::kBuiltinPlane);
  add_body_preset(doc_, ground, PhysicsPreset::StaticBox);  // so dynamic bodies have something to land on
  t = Transform{};
  t.position[1] = 0.5f;
  doc_.create_mesh_entity("Cube", Document::kBuiltinCube, 0, &t);
  t.position[0] = 2.f;
  t.position[1] = 0.5f;
  doc_.create_mesh_entity("Sphere", Document::kBuiltinSphere, 0, &t);
  Transform ct;
  ct.position[0] = 0; ct.position[1] = 2; ct.position[2] = 6;
  doc_.create_camera_entity("Main Camera", 0, &ct);
  doc_.clear_history();
  doc_.clear_selection();
}

void EditorUi::new_project() {
  stop_simulation();
  doc_.new_project();
  project_settings_follow("", true);
  build_default_scene();
  const float origin[3] = {0, 0.5f, 0};
  fly_.position[0] = 6; fly_.position[1] = 4.5f; fly_.position[2] = 8;
  fly_.look_at(origin);
  log("new project");
}

bool EditorUi::open_project(const std::string& path) {
  stop_simulation();
  std::string err;
  if (!doc_.load_project(path, &err)) {
    error(err);
    return false;
  }
  log("opened " + path);
  if (!doc_.bookmarks.empty()) recall_bookmark(0);   // a scene with camera bookmarks opens at the first one
  project_settings_follow(path, true);
  settings_.add_recent(fs::absolute(path).lexically_normal().string());
  settings_dirty_ = true;
  for (const auto& w : doc_.warnings()) log("warning: " + w);
  files_.set_dir(fs::path(path).parent_path());
  return true;
}

bool EditorUi::save_project(const std::string& path) {
  stop_simulation();  // never save simulated state
  const std::string target = path.empty() ? doc_.project_path() : path;
  if (target.empty()) {
    dialog_.open(FileDialog::Mode::Save, "Save Project", fs::current_path(), {kProjectExt}, "scene.ignis", [this](const std::string& p) { save_project(p); });
    return false;
  }
  if (!save_terrains(target)) return false;  // edited height / splat maps first, so the project never points at stale files
  save_script_graphs();                      // visual scripts are files of their own
  std::string err;
  if (!doc_.save_project(target, &err)) {
    error(err);
    return false;
  }
  log("saved " + target);
  project_settings_follow(target, false);
  settings_.add_recent(fs::absolute(target).lexically_normal().string());
  settings_dirty_ = true;
  files_.refresh();
  return true;
}

void EditorUi::guard_unsaved(std::function<void()> action) {
  if (!doc_.dirty()) {
    action();
    return;
  }
  pending_action_ = std::move(action);
  want_unsaved_popup_ = true;
}

void EditorUi::request_quit() { guard_unsaved([this] { quit_ = true; }); }

void EditorUi::delete_selection() {
  const auto sel = doc_.selection();
  if (sel.empty()) return;
  for (uint64_t u : sel) {
    std::string why;
    if (!doc_.can_modify_structure(u, &why)) log("cannot delete " + doc_.name_of(u) + ": " + why);
  }
  doc_.destroy(sel);
}

bool EditorUi::make_prefab(const std::string& path) {
  const uint64_t u = doc_.primary();
  std::string err;
  if (!u) { error("select the entity to turn into a prefab"); return false; }
  if (!doc_.make_prefab(u, path, &err)) { error("make prefab: " + err); return false; }
  log("prefab " + path + " created from " + doc_.name_of(u));
  return true;
}

uint64_t EditorUi::instantiate_prefab(const std::string& path) {
  Transform t;
  spawn_point(t.position);
  std::string err;
  const uint64_t r = doc_.instantiate_prefab(path, 0, &t, &err);
  if (!r) { error("instantiate prefab: " + err); return 0; }
  doc_.select(r);
  doc_.update();
  log("instantiated " + path);
  return r;
}

// ---- simulate in editor --------------------------------------------------------------------------------------------------------------
void EditorUi::play_simulation() {
  if (!doc_.simulating()) {
    bool unsaved_terrain = false;
    doc_.world.each<terrain::Terrain>([&](Entity e, terrain::Terrain&) { unsaved_terrain |= terrain_.edited(e); });
    doc_.world.each<terrain::VoxelTerrain>([&](Entity e, terrain::VoxelTerrain&) { unsaved_terrain |= voxel_.edited(e); });
    if (unsaved_terrain) { error("save the project first: unsaved terrain edits would be lost when the simulation restores the scene"); return; }
    anim_->stop();  // a preview holds the document lock
    vfxp_->stop();
    save_script_graphs();   // the simulation runs the files: edited graphs first
    sim_ = std::make_unique<Simulation>(doc_, &audio_->engine(), &audio_->bank());
    sim_->set_timing(simulation_timing());   // Project Settings > Engine
    sim_->set_input(&input_map_);            // Project Settings > Input: actions for the script
    sim_->set_terrain(&terrain_);
    sim_->set_sky(&sky_);
    sim_->set_gi(&gi_);
    sim_->set_wind(&wind_);
    sim_->set_nav(&nav_);
    sim_->set_graph_base_dir(doc_.project_path().empty() ? fs::current_path().generic_string() : fs::path(doc_.project_path()).parent_path().generic_string());
    brushes_.update(doc_.world, doc_.assets, &sim_->physics());   // brush colliders from the first step (later edits follow in update_terrain)
    ai_.forget();
    sim_->set_ai(&ai_);
    net_error_.clear();
    if (net_enabled_) {
      try {
        netplay_ = std::make_unique<NetPlay>(doc_, net_cfg_);
        sim_->set_net(&netplay_->server());
        log(net_cfg_.host_udp ? "multiplayer: hosting on UDP port " + std::to_string(netplay_->server().local_address().port)
                              : "multiplayer: server with " + std::to_string(netplay_->client_count()) + " virtual clients");
      } catch (const std::exception& e) {
        net_error_ = e.what();
        error(std::string("multiplayer: ") + e.what());
      }
    }
    ls_error_.clear();
    if (ls_enabled_ && !net_enabled_) {
      try {
        lockstep_ = std::make_unique<LockstepPlay>(doc_, ls_cfg_, doc_.script_path());
        sim_->set_p2p(&lockstep_->local());
        log("lockstep: " + std::to_string(ls_cfg_.peers) + " peers" + std::string(ls_cfg_.rollback ? ", rollback" : ""));
      } catch (const std::exception& e) {
        ls_error_ = e.what();
        error(std::string("lockstep: ") + e.what());
      }
    }
    nav_.forget_entities();   // obstacles / agents of the document are picked up fresh by the simulation
    if (sim_->audio()) sim_->audio()->system.cfg.use_camera = false;  // the viewport camera listens; an AudioListener entity in the scene overrides it
    audio_->stop_audition();
    sim_steps_ = 0;
    log("simulation started");
    size_t dynamic = 0, colliders = 0, statics = 0;
    for (uint64_t u : doc_.all_uids()) {
      Entity e = doc_.find(u);
      const bool col = doc_.world.has<Collider>(e);
      const RigidBody* rb = doc_.world.get<RigidBody>(e);
      colliders += col;
      if (rb && rb->type == uint32_t(BodyType::Dynamic) && col) ++dynamic;
      else if (col && !doc_.world.get<Collider>(e)->trigger) ++statics;
    }
    if (dynamic == 0) log("note: nothing is dynamic. Select an entity and use Add Component > Physics presets > Dynamic ... body");
    else if (statics == 0) log("warning: dynamic bodies but no static collider: they will fall forever. Add a Static box collider to the ground");
    if (!doc_.script_path().empty()) {
      std::string err;
      if (sim_->start_script(doc_.script_path(), &err)) log("script " + doc_.script_path());
      else error("script: " + err);  // the physics still runs
    }
  }
  sim_paused_ = false;
  audio_->engine().set_paused(false);
}

void EditorUi::pause_simulation() {
  if (doc_.simulating()) { sim_paused_ = true; audio_->engine().set_paused(true); }
}

// Keys for the script while the viewport has focus and the camera is not being flown (WASD would move both).
IgnisInput EditorUi::script_input() const {
  static const ImGuiKey keys[IGNIS_KEY_COUNT] = {ImGuiKey_W, ImGuiKey_A, ImGuiKey_S, ImGuiKey_D, ImGuiKey_Q, ImGuiKey_E, ImGuiKey_Space, ImGuiKey_LeftShift,
                                                 ImGuiKey_LeftCtrl, ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow,
                                                 ImGuiKey_R, ImGuiKey_F, ImGuiKey_1, ImGuiKey_2, ImGuiKey_3, ImGuiKey_4};
  IgnisInput in{};
  if (!ImGui::GetCurrentContext() || !vp_focused_ || looking_) return in;
  for (int i = 0; i < IGNIS_KEY_COUNT; ++i) {
    in.key_down[i] = ImGui::IsKeyDown(keys[i]) ? 1 : 0;
    in.key_pressed[i] = ImGui::IsKeyPressed(keys[i], false) ? 1 : 0;
  }
  return in;
}

// The pointer over the viewport for the script (viewport-relative pixels), only while the viewport is hovered and the camera is not being flown.
IgnisPointer EditorUi::script_pointer() const {
  IgnisPointer p{};
  if (!ImGui::GetCurrentContext() || vp_size_.x < 1.f || vp_size_.y < 1.f) return p;
  p.viewport_w = uint32_t(vp_size_.x);
  p.viewport_h = uint32_t(vp_size_.y);
  if (!vp_hovered_ || looking_) return p;
  const ImVec2 m = ImGui::GetIO().MousePos;
  p.x = m.x - vp_origin_.x;
  p.y = m.y - vp_origin_.y;
  p.inside = p.x >= 0 && p.y >= 0 && p.x < vp_size_.x && p.y < vp_size_.y ? 1u : 0u;
  p.wheel = ImGui::GetIO().MouseWheel;
  p.buttons = (ImGui::IsMouseDown(0) ? uint32_t(IGNIS_BUTTON_LEFT) : 0u) | (ImGui::IsMouseDown(1) ? uint32_t(IGNIS_BUTTON_RIGHT) : 0u) | (ImGui::IsMouseDown(2) ? uint32_t(IGNIS_BUTTON_MIDDLE) : 0u);
  return p;
}

void EditorUi::step_simulation() {
  if (!doc_.simulating()) {
    play_simulation();
    sim_paused_ = true;
  }
  if (sim_paused_ && sim_) {
    if (netplay_) netplay_->update(1.0 / 60.0);
    if (lockstep_) lockstep_->update(1.0 / 60.0);
    sim_->set_timing(simulation_timing());
    { const IgnisPointer ptr = script_pointer(); sim_->step(script_input(), &ptr); }
    ++sim_steps_;
  }
}

void EditorUi::stop_simulation() {
  if (!doc_.simulating()) return;
  netplay_.reset();  // its sessions point into the document's world and the script's runtime
  lockstep_.reset();
  sim_.reset();  // shuts the script down and restores the scene
  nav_.forget_entities();
  ai_.forget();
  sim_paused_ = false;
  audio_->engine().set_paused(false);
  log("simulation stopped: scene restored");
}

void EditorUi::tick_simulation(float dt) {
  last_dt_ = dt;
  update_input_actions();
  apply_project_audio(doc_.simulating());
  anim_->tick(dt);
  vfxp_->tick(dt);
  if (!doc_.simulating() || sim_paused_ || !sim_) return;
  const IgnisPointer ptr = script_pointer();
  if (netplay_) netplay_->update(dt);
  if (lockstep_) lockstep_->update(dt);
  sim_->set_timing(simulation_timing());   // edits in Project Settings apply while it runs
  sim_->tick(dt, script_input(), &ptr);
  ++sim_steps_;
  if (sim_->quit_requested()) stop_simulation();
}

void EditorUi::reload_prefabs() {
  std::string rep;
  doc_.reload_prefabs(&rep);
  log("prefabs: " + rep);
}

void EditorUi::prefab_items(uint64_t uid) {
  const uint64_t root = doc_.is_prefab_root(uid) ? uid : doc_.instance_of(uid);
  if (ImGui::MenuItem("Make Prefab...", nullptr, false, uid && !doc_.instance_of(uid) && !doc_.is_prefab_root(uid)))
    dialog_.open(FileDialog::Mode::Save, "Make Prefab", files_.dir(), {".prefab"}, doc_.name_of(uid) + ".prefab", [this](const std::string& p) { make_prefab(p); });
  if (ImGui::MenuItem("Instantiate Prefab..."))
    dialog_.open(FileDialog::Mode::Open, "Instantiate Prefab", files_.dir(), {".prefab"}, "", [this](const std::string& p) { instantiate_prefab(p); });
  ImGui::Separator();
  if (ImGui::MenuItem("Apply to Prefab", nullptr, false, root != 0)) {
    std::string err;
    if (doc_.apply_instance(root, &err)) log("applied " + doc_.name_of(root) + " to " + doc_.prefab_path(root));
    else error("apply: " + err);
  }
  if (ImGui::MenuItem("Revert Instance", nullptr, false, root != 0)) doc_.revert_instance(root);
  if (ImGui::MenuItem("Unpack", nullptr, false, root != 0)) doc_.unpack(root);
  if (ImGui::MenuItem("Select Instance Root", nullptr, false, root != 0 && root != uid)) doc_.select(root);
  ImGui::Separator();
  if (ImGui::MenuItem("Reload Prefab Files")) reload_prefabs();
}

void EditorUi::shader_report(const std::string& summary, const std::string& errors, bool popup) {
  if (!errors.empty()) {
    if (popup) error(errors);
    else log("error: " + errors);
  }
  if (!summary.empty() || popup) log(summary.empty() ? std::string("shaders: up to date") : summary);
}

void EditorUi::copy_selection(bool cut) {
  if (doc_.selection().empty()) return;
  ImGui::SetClipboardText(doc_.copy_text(doc_.selection()).c_str());
  if (cut) delete_selection();
}

void EditorUi::copy_paste() {
  copy_selection();
  paste();
}

void EditorUi::paste(bool as_child) {
  const char* text = ImGui::GetClipboardText();
  if (!text || !*text) return;
  const uint64_t prim = doc_.primary();
  const uint64_t parent = prim ? (as_child ? prim : doc_.parent_of(prim)) : 0;
  std::string err;
  const auto made = doc_.paste_text(text, parent, &err);
  if (!made.empty()) doc_.select_only(made);
  if (!err.empty()) log("paste: " + err);
}

void EditorUi::duplicate_selection() {
  const auto sel = doc_.selection();
  if (sel.empty()) return;
  auto made = doc_.duplicate(sel);
  doc_.select_only(made);
}

// ---- frame -----------------------------------------------------------------------------------------------------------------------
void EditorUi::frame(const FrameInput& in) {
  tick_simulation(in.dt);
  watch_imports(in.dt);
  ImGuiIO& io = ImGui::GetIO();
  ImGuizmo::BeginFrame();
  if (doc_.in_edit() && !ImGui::IsAnyItemActive() && !gizmo_was_using_ && face_drag_ < 0 && vert_drag_ < 0) doc_.end_edit();  // a widget vanished mid-edit (brush handle drags keep theirs)
  doc_.update();
  sync_hidden();
  if (extrude_request_ >= 0) {   // the brush inspector's Extrude button
    const uint64_t u = brush_extrude(doc_.primary(), extrude_request_, extrude_dist_);
    if (u) { doc_.select(u); face_uid_ = u; face_sel_ = -1; }
    else error("extrude: the face cannot be extruded by that distance");
    extrude_request_ = -1;
    doc_.update();
  }
  if (convert_pending_) {   // the brush inspector's Convert button: safe here, outside any component UI
    convert_pending_ = false;
    std::string err;
    if (!convert_brushes_to_mesh(doc_.selection(), &err)) error("convert to mesh: " + err);
    doc_.update();
  }

  // viewport camera. In Play, a CharacterController with `player` set takes the keys (WASD, Shift runs, Space jumps) and the right-mouse look,
  // and the viewport views through its first- or third-person camera.
  Entity player{};
  if (doc_.simulating() && sim_ && !sim_paused_)
    doc_.world.each<CharacterController>([&](Entity e, CharacterController& c) { if (c.player && c.camera != 0 && !player.valid()) player = e; });
  if (player.valid()) {
    CharacterController& pc = *doc_.world.get<CharacterController>(player);
    CharacterInput ci;
    if (vp_focused_ || looking_) {
      ci.forward = float(in.key_w) - float(in.key_s);
      ci.right = float(in.key_d) - float(in.key_a);
      ci.run = in.key_shift;
      ci.jump = ImGui::IsKeyPressed(ImGuiKey_Space, false);
    }
    if (looking_) { ci.look_dx = in.look_dx; ci.look_dy = in.look_dy; }
    apply_character_input(pc, ci);
    Transform view;
    if (character_camera(doc_.world, sim_->physics(), player, CharacterCamera(pc.camera), &view)) {
      for (int i = 0; i < 3; ++i) fly_.position[i] = view.position[i];
      fly_.yaw = pc.yaw;
      fly_.pitch = pc.pitch;
    }
  } else if (looking_) {
    FlyCameraInput fi;
    fi.forward = float(in.key_w) - float(in.key_s);
    fi.right = float(in.key_d) - float(in.key_a);
    fi.up = float(in.key_e) - float(in.key_q);
    fi.fast = in.key_shift;
    fi.look_dx = in.look_dx;
    fi.look_dy = in.look_dy;
    if (io.MouseWheel != 0) fly_.speed = std::clamp(fly_.speed * std::pow(1.2f, io.MouseWheel), 0.2f, 200.f);
    fly_.apply(in.dt, fi);
  }

  // audio: the viewport camera is the listener (a Simulation uses the scene's AudioListener / camera when it has one), and the engine's per-frame housekeeping
  audio_->set_listener_from_camera(compose(fly_.transform()), in.dt);
  audio_->update();
  audio_stats_ = audio_->engine().stats();
  for (uint32_t c = 0; c < audio::kMaxChannels; ++c) {
    const float db = audio::gain_to_db(audio_stats_.peak[c]);
    meter_hold_db_[c] = std::max(db, meter_hold_db_[c] - 24.f * in.dt);  // falls 24 dB per second
  }
  title_bar();   // side bars stack in call order: title, menus, toolbar (top); status (bottom); the dock space takes the rest
  main_menu();
  toolbar();
  status_bar();
  if (workspace_has(current_workspace(), "Viewport")) tool_strip();   // left of the dock space
  else tool_sync();
  const Workspace& ws = current_workspace();
  const ImGuiID dock = ImGui::DockSpaceOverViewport(ImHashStr((std::string("workspace/") + ws.id).c_str()), ImGui::GetMainViewport());
  if (reset_layout_ || !ImGui::DockBuilderGetNode(dock) || ImGui::DockBuilderGetNode(dock)->IsEmpty()) {
    reset_layout_ = false;
    build_layout(ws, dock);
  }
  draw_workspace_panels(ws);   // in the workspace's own order: a new layout's tabs come out in that order
  if (!pending_focus_.empty()) {   // after a new layout (once its windows are docked): the first tab of each area on top,
    if (--pending_focus_frames_ <= 0) {   // one per frame (several in one frame do not all stick)
      ImGui::SetWindowFocus(panel_id(pending_focus_.front().c_str()).c_str());
      pending_focus_.erase(pending_focus_.begin());
    }
  } else if (!focus_panel_.empty()) {   // then a requested panel, which may be in another workspace: go there first (drawn from the next frame)
    if (shows(focus_panel_.c_str())) {
      ImGui::SetWindowFocus(panel_id(focus_panel_.c_str()).c_str());
      focus_panel_.clear();
    } else if (const Workspace* w = first_workspace_with(focus_panel_)) {
      set_workspace(w->id);
    } else {
      focus_panel_.clear();
    }
  }
  shortcuts();
  thumb_update();
  preferences_window();
  project_settings_window();
  import_settings_window();
  plugins_update(in.dt);
  package_update();
  sync_settings(in.dt);
  modals();
  dialog_.draw();
}

// ---- shortcuts: every chord comes from the settings (Preferences > Shortcuts), see editor_actions() ---------------------------------
namespace {
ImGuiKey key_named(const std::string& name) {
  static std::unordered_map<std::string, ImGuiKey> keys;
  if (keys.empty())
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) keys.emplace(ImGui::GetKeyName(ImGuiKey(k)), ImGuiKey(k));
  const auto it = keys.find(name);
  return it == keys.end() ? ImGuiKey_None : it->second;
}
bool is_modifier_key(ImGuiKey k) {
  return k == ImGuiKey_LeftCtrl || k == ImGuiKey_RightCtrl || k == ImGuiKey_LeftShift || k == ImGuiKey_RightShift || k == ImGuiKey_LeftAlt ||
         k == ImGuiKey_RightAlt || k == ImGuiKey_LeftSuper || k == ImGuiKey_RightSuper || k == ImGuiKey_ReservedForModCtrl ||
         k == ImGuiKey_ReservedForModShift || k == ImGuiKey_ReservedForModAlt || k == ImGuiKey_ReservedForModSuper;
}
bool is_mouse_key(ImGuiKey k) { return k >= ImGuiKey_MouseLeft && k <= ImGuiKey_MouseWheelY; }
uint8_t current_mods() {
  const ImGuiIO& io = ImGui::GetIO();
  return uint8_t((io.KeyCtrl ? Shortcut::kCtrl : 0) | (io.KeyShift ? Shortcut::kShift : 0) | (io.KeyAlt ? Shortcut::kAlt : 0) | (io.KeySuper ? Shortcut::kSuper : 0));
}
}  // namespace

bool EditorUi::action(const char* id) const {
  const Shortcut s = settings_.shortcut(id);
  if (!s.bound() || s.mods != current_mods()) return false;
  const ImGuiKey k = key_named(s.key);
  return k != ImGuiKey_None && ImGui::IsKeyPressed(k, false);
}

std::string EditorUi::chord(const char* id) const { return format_shortcut(settings_.shortcut(id)); }

void EditorUi::shortcuts() {
  ImGuiIO& io = ImGui::GetIO();
  if (io.WantTextInput || looking_ || !capture_action_.empty()) return;
  if (action("sim.play")) play_simulation();
  if (action("sim.stop")) stop_simulation();
  if (action("sim.pause")) pause_simulation();
  if (action("sim.step")) step_simulation();
  const bool terrain_keys = sculpting() && (vp_hovered_ || vp_focused_) && (selected_terrain().valid() || selected_voxel().valid() || selected_scatter().valid());  // sculpt strokes have their own history
  const bool vx = selected_voxel().valid(), sx = selected_scatter().valid();
  if (script_focused_) {   // the Script Graph panel keeps its own history (editor/script_graph_panel.cpp)
    if (action("edit.undo")) script_undo();
    if (action("edit.redo") || action("edit.redo_alt")) script_redo();
  } else if (graph_focused_) {   // the Material Graph panel keeps its own history (editor/material_graph_panel.cpp)
    if (action("edit.undo")) graph_undo();
    if (action("edit.redo") || action("edit.redo_alt")) graph_redo();
  } else if (action("edit.undo")) { if (terrain_keys) (vx ? voxel_undo() : sx ? scatter_undo() : terrain_undo()); else doc_.undo(); }
  if (!graph_focused_ && !script_focused_ && (action("edit.redo") || action("edit.redo_alt"))) { if (terrain_keys) (vx ? voxel_redo() : sx ? scatter_redo() : terrain_redo()); else doc_.redo(); }
  if (action("file.save")) save_project();
  if (action("file.save_as"))
    dialog_.open(FileDialog::Mode::Save, "Save Project As", fs::current_path(), {kProjectExt}, "scene.ignis", [this](const std::string& p) { save_project(p); });
  if (action("file.new")) guard_unsaved([this] { new_project(); });
  if (action("file.open"))
    guard_unsaved([this] { dialog_.open(FileDialog::Mode::Open, "Open Project", files_.dir(), {kProjectExt}, "", [this](const std::string& p) { open_project(p); }); });
  if (io.KeyAlt) {   // bookmarks (fixed chords): Alt+1..9 recall, Alt+Shift+1..9 store
    for (int i = 0; i < 9; ++i)
      if (ImGui::IsKeyPressed(ImGuiKey(int(ImGuiKey_1) + i), false)) { if (io.KeyShift) save_bookmark(size_t(i) < doc_.bookmarks.size() ? size_t(i) : ~size_t(0)); else recall_bookmark(size_t(i)); }
  }
  if (graph_focused_) return;   // Delete, Duplicate, ... act on graph nodes there
  if (action("view.align_view")) align_view_to_selection();
  if (action("view.align_selection")) align_selection_to_view();
  if (action("edit.duplicate")) duplicate_selection();
  if (action("edit.copy")) copy_selection();
  if (action("edit.cut")) copy_selection(true);
  if (action("edit.paste")) paste(false);
  if (action("edit.paste_under")) paste(true);
  if (action("edit.delete")) delete_selection();
  if (vp_hovered_ || vp_focused_) {   // viewport tools: only while the pointer or the focus is in the viewport
    if (action("tool.select")) set_tool(Tool::Select);
    if (action("tool.translate")) set_tool(Tool::Move);
    if (action("tool.rotate")) set_tool(Tool::Rotate);
    if (action("tool.scale")) set_tool(Tool::Scale);
    if (action("tool.box_select")) set_tool(Tool::BoxSelect);
    if (action("tool.measure")) set_tool(Tool::Measure);
    if (action("tool.sculpt")) set_tool(Tool::Sculpt);
    if (action("tool.paint")) set_tool(Tool::Paint);
    if (action("tool.foliage")) set_tool(Tool::Foliage);
    if (action("tool.place")) set_tool(Tool::Place);
    if (action("tool.brush")) set_tool(Tool::Brush);
    if (action("tool.eyedropper")) set_tool(Tool::Eyedropper);
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && (measure_has_ || box_drag_)) { measure_has_ = measure_drag_ = box_drag_ = false; }
    if (action("tool.space")) gizmo_local_ = !gizmo_local_;
    if (action("view.frame_selection")) frame_selection();
    if (action("view.frame_all")) frame_all();
    if (action("view.top")) view_preset(0);
    if (action("view.front")) view_preset(1);
    if (action("view.right")) view_preset(2);
  }
}

// ---- settings ------------------------------------------------------------------------------------------------------------------
void EditorUi::load_settings(const std::string& path) {
  settings_path_ = path;
  std::vector<std::string> warnings;
  if (!path.empty() && !::ignis::editor::load_settings(path, &settings_, &warnings)) {
    std::error_code ec;   // unreadable or not JSON: keep a copy before this run writes defaults over it
    fs::copy_file(path, path + ".bad", fs::copy_options::overwrite_existing, ec);
    if (!ec) log("settings: kept a copy of the unreadable file in " + path + ".bad");
  }
  for (const std::string& w : warnings) log(w);
  if (!path.empty()) log("settings: " + path);
  fly_.speed = settings_.camera_speed;
  if (!find_workspace(settings_.workspace)) { log("settings: unknown workspace \"" + settings_.workspace + "\""); settings_.workspace = workspaces()[0].id; }
  const auto it = settings_.layouts.find(kLayoutKey);
  if (it != settings_.layouts.end() && !it->second.empty() && ImGui::GetCurrentContext()) ImGui::LoadIniSettingsFromMemory(it->second.c_str(), it->second.size());
  style_dirty_ = true;
}

bool EditorUi::save_settings() {
  settings_dirty_ = false;
  settings_save_timer_ = 0.f;
  if (ImGui::GetCurrentContext()) {
    size_t n = 0;
    const char* ini = ImGui::SaveIniSettingsToMemory(&n);
    settings_.layouts[kLayoutKey] = std::string(ini, n);
  }
  settings_.camera_speed = fly_.speed;
  if (settings_path_.empty()) return true;
  std::string err;
  if (!::ignis::editor::save_settings(settings_path_, settings_, &err)) { log("settings: " + err); return false; }
  return true;
}

void EditorUi::sync_settings(float dt) {
  ImGuiIO& io = ImGui::GetIO();
  if (io.WantSaveIniSettings) { io.WantSaveIniSettings = false; settings_dirty_ = true; }   // a panel moved, docked or resized
  if (std::fabs(fly_.speed - settings_.camera_speed) > 1e-4f && !looking_) { settings_.camera_speed = fly_.speed; settings_dirty_ = true; }
  if (!settings_dirty_) return;
  settings_save_timer_ += dt;
  if (settings_save_timer_ >= 1.5f) save_settings();   // a moment after the last change: dragging a slider does not write the file every frame
}

void EditorUi::recent_menu() {
  if (!ImGui::BeginMenu("Open Recent", !settings_.recent_projects.empty())) return;
  std::string open, forget;
  for (const std::string& p : settings_.recent_projects) {
    std::error_code ec;
    const bool there = fs::exists(p, ec);
    const std::string label = fs::path(p).filename().string() + (there ? "" : "  (missing)") + "##" + p;
    if (ImGui::MenuItem(label.c_str(), nullptr, false, there)) open = p;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", p.c_str());
    if (!there && ImGui::IsItemClicked(ImGuiMouseButton_Right)) forget = p;
  }
  ImGui::Separator();
  if (ImGui::MenuItem("Clear list")) { settings_.recent_projects.clear(); settings_dirty_ = true; }
  ImGui::EndMenu();
  if (!forget.empty()) { settings_.remove_recent(forget); settings_dirty_ = true; }
  if (!open.empty()) guard_unsaved([this, open] { open_project(open); });
}

void EditorUi::preferences_window() {
  if (!prefs_open_) { capture_action_.clear(); return; }
  { const float f = ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi; ImGui::SetNextWindowSize(ImVec2(620 * f, 560 * f), ImGuiCond_FirstUseEver); }
  if (!ImGui::Begin(ICON_SETTINGS "  Preferences###Preferences", &prefs_open_, ImGuiWindowFlags_NoDocking)) { ImGui::End(); return; }
  bool changed = false;
  if (ImGui::BeginTabBar("prefs")) {
    if (ImGui::BeginTabItem(ICON_PALETTE "  Appearance")) {
      ImGui::SeparatorText("Accent colour");
      struct Preset { const char* name; float c[3]; };
      static const Preset presets[] = {{"Ember", {0.949f, 0.549f, 0.157f}}, {"Azure", {0.247f, 0.596f, 0.953f}}, {"Jade", {0.180f, 0.769f, 0.561f}},
                                       {"Violet", {0.616f, 0.427f, 0.957f}}, {"Rose", {0.925f, 0.353f, 0.490f}}, {"Gold", {0.929f, 0.765f, 0.239f}}};
      for (const Preset& p : presets) {
        ImGui::PushID(p.name);
        if (ImGui::ColorButton(p.name, ImVec4(lin(ImVec4(p.c[0], p.c[1], p.c[2], 1.f))), ImGuiColorEditFlags_NoTooltip, ImVec2(26 * ImGui::GetStyle().FontScaleDpi, 26 * ImGui::GetStyle().FontScaleDpi))) {
          for (int i = 0; i < 3; ++i) settings_.accent[i] = p.c[i];
          changed = style_dirty_ = true;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", p.name);
        ImGui::PopID();
        ImGui::SameLine();
      }
      ImGui::NewLine();
      {  // the swatch is converted like the presets (the accent is stored as sRGB, the target may be sRGB); the picker edits the stored values
        const float sz = 26 * ImGui::GetStyle().FontScaleDpi;
        if (ImGui::ColorButton("##custom", lin(ImVec4(settings_.accent[0], settings_.accent[1], settings_.accent[2], 1.f)), ImGuiColorEditFlags_NoTooltip, ImVec2(sz, sz)))
          ImGui::OpenPopup("accent_picker");
        ImGui::SameLine();
        ImGui::TextUnformatted("Custom");
        if (ImGui::BeginPopup("accent_picker")) {
          if (ImGui::ColorPicker3("##accent", settings_.accent, ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_NoSidePreview)) changed = style_dirty_ = true;
          ImGui::EndPopup();
        }
      }
      ImGui::SeparatorText("Window");
      if (ImGui::Checkbox("Draw the editor's own title bar", &settings_.custom_title_bar)) changed = true;
      ImGui::SameLine();
      ImGui::TextDisabled("(off: the system's)");
      if (ImGui::Checkbox("Reimport models when they change on disk", &settings_.auto_reimport)) changed = true;
      {
        static const char* kPresent[] = {"VSync (wait for the display)", "Fast (newest frame, no tearing)", "Off (no wait, may tear)"};
        int pm = int(std::min<uint32_t>(settings_.present_mode, 2));
        ImGui::SetNextItemWidth(260.f * dpi_);
        if (ImGui::Combo("Frame presentation", &pm, kPresent, 3)) { settings_.present_mode = uint32_t(pm); changed = true; }
        ImGui::SetItemTooltip("VSync caps the editor at the display's refresh rate. Fast and Off let it run as fast as it can.");
      }
      asset_cache_preferences();
      ImGui::SeparatorText("Size");
      static float scale_edit = 1.f;   // applied on release: resizing everything while dragging would move the slider under the pointer
      static bool scale_dragging = false;
      if (!scale_dragging) scale_edit = settings_.ui_scale;
      ImGui::SetNextItemWidth(220);
      ImGui::SliderFloat("UI scale", &scale_edit, EditorSettings::kMinScale, EditorSettings::kMaxScale, "%.2fx");
      scale_dragging = ImGui::IsItemActive();
      if (ImGui::IsItemDeactivatedAfterEdit()) { settings_.ui_scale = scale_edit; changed = style_dirty_ = true; }
      ImGui::TextDisabled("On top of the display's own scale (%.2fx).", dpi_);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(ICON_MOVE_3D "  Viewport")) {
      ImGui::SeparatorText("Gizmo snapping");
      changed |= ImGui::Checkbox("Snap by default (Ctrl inverts while dragging)", &settings_.snap);
      changed |= ImGui::DragFloat("Move step (m)", &settings_.snap_move, 0.01f, 0.001f, 100.f, "%.3f");
      changed |= ImGui::DragFloat("Rotate step (deg)", &settings_.snap_rotate, 0.1f, 0.1f, 180.f, "%.1f");
      changed |= ImGui::DragFloat("Scale step", &settings_.snap_scale, 0.01f, 0.001f, 10.f, "%.3f");
      ImGui::SeparatorText("Camera");
      if (ImGui::DragFloat("Fly speed (m/s)", &fly_.speed, 0.1f, 0.2f, 200.f, "%.1f")) { settings_.camera_speed = fly_.speed; changed = true; }
      ImGui::TextDisabled("The mouse wheel changes it while flying (right mouse button held).");
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem(ICON_KEYBOARD "  Shortcuts")) {
      const auto conflicts = settings_.conflicts();
      for (const auto& [a, b] : conflicts)
        ImGui::TextColored(ImVec4(lin(ImVec4(0.95f, 0.65f, 0.25f, 1))), ICON_TRIANGLE_ALERT "  %s and %s share %s", find_action(a)->label, find_action(b)->label, chord(a.c_str()).c_str());
      if (!capture_action_.empty()) ImGui::TextColored(ImVec4(lin(ImVec4(0.95f, 0.55f, 0.16f, 1))), "Press the new chord for \"%s\" (Esc cancels, Backspace unbinds)", find_action(capture_action_)->label);
      else ImGui::TextDisabled("Click a chord to change it.");
      if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH, ImVec2(0, -ImGui::GetFrameHeightWithSpacing()))) {
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Shortcut", ImGuiTableColumnFlags_WidthFixed, 170 * ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi);
        ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        const char* category = "";
        for (const EditorAction& a : editor_actions()) {
          if (std::strcmp(category, a.category) != 0) {
            category = a.category;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushFont(theme::bold(), 0.f);
            ImGui::TextUnformatted(category);
            ImGui::PopFont();
          }
          ImGui::PushID(a.id);
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Indent();
          ImGui::AlignTextToFramePadding();
          ImGui::TextUnformatted(a.label);
          ImGui::Unindent();
          ImGui::TableNextColumn();
          const bool capturing = capture_action_ == a.id;
          const std::string c = chord(a.id);
          const std::string label = (capturing ? std::string("...") : c.empty() ? std::string("(none)") : c) + "##chord";
          if (capturing) ImGui::PushStyleColor(ImGuiCol_Button, theme::accent(0.35f));
          if (ImGui::Button(label.c_str(), ImVec2(-1, 0))) capture_action_ = a.id;
          if (capturing) ImGui::PopStyleColor();
          ImGui::TableNextColumn();
          if (settings_.shortcuts.count(a.id)) {
            if (theme::icon_button(ICON_ROTATE_CCW, "Back to the default")) { settings_.shortcuts.erase(a.id); changed = true; }
          }
          ImGui::PopID();
        }
        ImGui::EndTable();
      }
      if (ImGui::Button("Restore all default shortcuts")) { settings_.shortcuts.clear(); capture_action_.clear(); changed = true; }
      ImGui::EndTabItem();
    } else {
      capture_action_.clear();
    }
    ImGui::EndTabBar();
  }
  // chord capture: the first non-modifier key pressed, with the modifiers held
  if (!capture_action_.empty()) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) capture_action_.clear();
    else if (ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) { settings_.set_shortcut(capture_action_, Shortcut{}); capture_action_.clear(); changed = true; }
    else
      for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        const ImGuiKey key = ImGuiKey(k);
        if (is_modifier_key(key) || is_mouse_key(key) || !ImGui::IsKeyPressed(key, false)) continue;
        Shortcut sc;
        sc.mods = current_mods();
        sc.key = ImGui::GetKeyName(key);
        settings_.set_shortcut(capture_action_, sc);
        capture_action_.clear();
        changed = true;
        break;
      }
  }
  if (changed) { settings_.clamp(); settings_dirty_ = true; }
  ImGui::End();
}

void EditorUi::show_flag_items() {   // View menu and the viewport's Show chip
  ImGui::MenuItem("Grid", nullptr, &show_grid_);
  ImGui::MenuItem("Selection overlays", nullptr, &show_overlays_);
  ImGui::MenuItem("All colliders", nullptr, &show_colliders_);
  ImGui::MenuItem("All joints", nullptr, &show_joints_);
  ImGui::MenuItem("All audio ranges", nullptr, &show_audio_);
  ImGui::MenuItem("Navigation mesh", nullptr, &show_navmesh_);
  ImGui::MenuItem("Navigation gizmos", nullptr, &show_nav_gizmos_);
  ImGui::MenuItem("AI gizmos (sight, hearing)", nullptr, &show_ai_gizmos_);
  ImGui::MenuItem("AI state labels", nullptr, &show_ai_labels_);
  ImGui::MenuItem("Network ghosts (a client's view)", nullptr, &show_net_ghosts_);
}

void EditorUi::bookmark_items() {   // View > Bookmarks and the viewport's camera chip
  if (ImGui::MenuItem("Save current view")) save_bookmark();
  if (!doc_.bookmarks.empty()) ImGui::Separator();
  for (size_t i = 0; i < doc_.bookmarks.size(); ++i) {
    ImGui::PushID(int(i));
    char label[96];
    std::snprintf(label, sizeof label, "%zu  %s", i + 1, doc_.bookmarks[i].name.c_str());
    if (ImGui::MenuItem(label, i < 9 ? (std::string("Alt+") + char('1' + i)).c_str() : nullptr)) recall_bookmark(i);
    if (ImGui::BeginPopupContextItem("##bm")) {
      if (ImGui::MenuItem("Replace with current view")) save_bookmark(i);
      if (ImGui::MenuItem("Remove")) { doc_.remove_bookmark(i); ImGui::EndPopup(); ImGui::PopID(); break; }
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }
  if (doc_.bookmarks.empty()) ImGui::TextDisabled("(none; Alt+Shift+1..9 stores the view)");
}

void EditorUi::main_menu() {
  if (!ImGui::BeginMainMenuBar()) return;
  if (ImGui::BeginMenu("File")) {
    if (ImGui::MenuItem(ICON_FILE_PLUS "  New", chord("file.new").c_str())) guard_unsaved([this] { new_project(); });
    if (ImGui::MenuItem(ICON_FOLDER_OPEN "  Open...", chord("file.open").c_str()))
      guard_unsaved([this] { dialog_.open(FileDialog::Mode::Open, "Open Project", files_.dir(), {kProjectExt}, "", [this](const std::string& p) { open_project(p); }); });
    if (ImGui::MenuItem(ICON_SAVE "  Save", chord("file.save").c_str())) save_project();
    if (ImGui::MenuItem("Save As...", chord("file.save_as").c_str()))
      dialog_.open(FileDialog::Mode::Save, "Save Project As", files_.dir(), {kProjectExt}, "scene.ignis", [this](const std::string& p) { save_project(p); });
    recent_menu();
    ImGui::Separator();
    if (ImGui::MenuItem("Import Model..."))
      dialog_.open(FileDialog::Mode::Open, "Import Model", files_.dir(), {".gltf", ".glb", ".fbx", ".obj"}, "", [this](const std::string& p) { import_gltf(p); });
    if (ImGui::MenuItem(ICON_PACKAGE "  Package Project...")) open_package_window();
    ImGui::Separator();
    if (ImGui::MenuItem("Quit")) request_quit();
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Edit")) {
    const std::string u = doc_.can_undo() ? "Undo " + doc_.undo_label() : "Undo", r = doc_.can_redo() ? "Redo " + doc_.redo_label() : "Redo";
    if (ImGui::MenuItem(u.c_str(), chord("edit.undo").c_str(), false, doc_.can_undo())) doc_.undo();
    if (ImGui::MenuItem(r.c_str(), chord("edit.redo").c_str(), false, doc_.can_redo())) doc_.redo();
    ImGui::Separator();
    const bool has = !doc_.selection().empty();
    if (ImGui::MenuItem("Cut", chord("edit.cut").c_str(), false, has)) copy_selection(true);
    if (ImGui::MenuItem("Copy", chord("edit.copy").c_str(), false, has)) copy_selection();
    if (ImGui::MenuItem("Paste", chord("edit.paste").c_str())) paste();
    if (ImGui::MenuItem("Paste as child", chord("edit.paste_under").c_str(), false, has)) paste(true);
    if (ImGui::MenuItem("Duplicate", chord("edit.duplicate").c_str(), false, has)) duplicate_selection();
    if (ImGui::MenuItem("Delete", chord("edit.delete").c_str(), false, has)) delete_selection();
    if (ImGui::MenuItem("Frame Selected", chord("view.frame_selection").c_str(), false, has)) frame_selection();
    if (ImGui::MenuItem("Frame All", chord("view.frame_all").c_str())) frame_all();
    ImGui::Separator();
    if (ImGui::MenuItem(ICON_SETTINGS "  Project Settings...")) ps_open_ = true;
    if (ImGui::MenuItem(ICON_PUZZLE "  Plugins...")) plugins_open_ = true;
    if (ImGui::MenuItem("Reload Shaders")) request_shader_reload();
    if (ImGui::MenuItem(ICON_SETTINGS "  Preferences...")) prefs_open_ = true;
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Create")) {
    if (ImGui::MenuItem("Empty")) create_primitive("Empty", 0);
    if (ImGui::MenuItem("Cube")) create_primitive("Cube", 1);
    if (ImGui::MenuItem("Sphere")) create_primitive("Sphere", 2);
    if (ImGui::MenuItem("Plane")) create_primitive("Plane", 3);
    if (ImGui::MenuItem("Terrain")) create_terrain();
    if (ImGui::BeginMenu("Brush")) {   // a 4 x 3 x 4 m brush in front of the camera; the Brush tool draws them
      for (int k = 0; k < int(brush::BrushShape::Count); ++k)
        for (int sub = 0; sub < 2; ++sub) {
          const std::string item = std::string(brush::shape_name(brush::BrushShape(k))) + (sub ? " (subtract)" : "");
          if (ImGui::MenuItem(item.c_str(), nullptr, false, !doc_.locked())) {
            float p[3];
            spawn_point(p);
            for (float& c : p) c = std::round(c * 2.f) / 2.f;
            const float mn[3] = {p[0] - 2.f, p[1], p[2] - 2.f}, mx[3] = {p[0] + 2.f, p[1] + 3.f, p[2] + 2.f};
            create_brush(k, sub == 1, mn, mx);
          }
        }
      ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Sky", nullptr, false, !doc_.locked())) {   // time of day, clouds and weather (one per scene)
      if (scene_sky().valid()) error("the scene already has a Sky");
      else add_sky();
    }
    if (ImGui::MenuItem("GI volume", nullptr, false, !doc_.locked())) {   // Lumina GI probes (the first enabled one is used)
      if (scene_gi_volume().valid()) error("the scene already has a GiVolume");
      else add_gi_volume();
    }
    if (ImGui::MenuItem("Wind", nullptr, false, !doc_.locked())) {   // the world's wind field (one per scene)
      bool have = false;
      doc_.world.each<terrain::Wind>([&](Entity, terrain::Wind&) { have = true; });
      if (have) error("the scene already has a Wind entity");
      else { const uint64_t u = doc_.create_entity("Wind"); doc_.add_component(u, doc_.wind.wind); doc_.select(u); }
    }
    if (ImGui::BeginMenu("Physics")) {
      if (ImGui::MenuItem("Dynamic box")) { create_primitive("Dynamic Box", 1); add_body_preset(doc_, doc_.primary(), PhysicsPreset::DynamicBox); }
      if (ImGui::MenuItem("Dynamic sphere")) { create_primitive("Dynamic Sphere", 2); add_body_preset(doc_, doc_.primary(), PhysicsPreset::DynamicSphere); }
      if (ImGui::MenuItem("Static ground")) {
        Transform gt; gt.scale[0] = gt.scale[2] = 4.f;
        const uint64_t g = doc_.create_mesh_entity("Static Ground", Document::kBuiltinPlane, 0, &gt);
        add_body_preset(doc_, g, PhysicsPreset::StaticBox);
        doc_.select(g);
      }
      ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Camera")) create_primitive("Camera", 4);
    ImGui::Separator();
    if (ImGui::MenuItem("Directional Light")) create_primitive("Directional Light", 5);
    if (ImGui::MenuItem("Point Light")) create_primitive("Point Light", 6);
    if (ImGui::MenuItem("Spot Light")) create_primitive("Spot Light", 7);
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Simulate")) {
    const bool on = doc_.simulating();
    if (ImGui::MenuItem(on && !sim_paused_ ? "Running" : on ? "Resume" : "Play", chord("sim.play").c_str(), false, !on || sim_paused_)) play_simulation();
    if (ImGui::MenuItem("Pause", chord("sim.pause").c_str(), false, on && !sim_paused_)) pause_simulation();
    if (ImGui::MenuItem("Step", chord("sim.step").c_str())) step_simulation();
    if (ImGui::MenuItem("Stop (restore scene)", chord("sim.stop").c_str(), false, on)) stop_simulation();
    ImGui::Separator();
    const std::string& sp = doc_.script_path();
    ImGui::TextDisabled("Script: %s", sp.empty() ? "(none)" : fs::path(sp).filename().string().c_str());
    if (ImGui::MenuItem("Choose script plugin...", nullptr, false, !on))
      dialog_.open(FileDialog::Mode::Open, "Script plugin", files_.dir(), {".so", ".dll", ".dylib"}, "", [this](const std::string& p) { choose_script(p); });
    if (ImGui::MenuItem("Clear script", nullptr, false, !on && !sp.empty())) doc_.set_script_path("");
    ImGui::Separator();
    ImGui::MenuItem("Multiplayer test (server + virtual clients)", nullptr, &net_enabled_, !on);
    ImGui::MenuItem("Lockstep test (peer-to-peer, virtual peers)", nullptr, &ls_enabled_, !on);
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("Prefab")) {
    prefab_items(doc_.primary());
    ImGui::EndMenu();
  }
  if (ImGui::BeginMenu("View")) {
    show_flag_items();
    if (ImGui::MenuItem("Snap (rounded steps)", nullptr, &settings_.snap)) settings_dirty_ = true;
    if (ImGui::BeginMenu("Snap steps")) {
      if (ImGui::DragFloat("Move (m)", &settings_.snap_move, 0.01f, 0.001f, 100.f, "%.3f")) settings_dirty_ = true;
      if (ImGui::DragFloat("Rotate (deg)", &settings_.snap_rotate, 0.1f, 0.1f, 180.f, "%.1f")) settings_dirty_ = true;
      if (ImGui::DragFloat("Scale", &settings_.snap_scale, 0.01f, 0.001f, 10.f, "%.3f")) settings_dirty_ = true;
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View from")) {
      if (ImGui::MenuItem("Top", chord("view.top").c_str())) view_preset(0);
      if (ImGui::MenuItem("Front", chord("view.front").c_str())) view_preset(1);
      if (ImGui::MenuItem("Right", chord("view.right").c_str())) view_preset(2);
      ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Bookmarks")) {
      bookmark_items();
      ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Align selection to view", "Ctrl+Alt+F", false, doc_.primary() != 0 && !doc_.locked())) align_selection_to_view();
    if (ImGui::MenuItem("Align view to selection", "Alt+F", false, doc_.primary() != 0)) align_view_to_selection();
    ImGui::MenuItem("Local gizmo space", "X", &gizmo_local_);
    ImGui::MenuItem("Shadows", nullptr, &shadows_);
    pvs_menu();
    if (ImGui::BeginMenu("Rendering")) {
      ImGui::SliderFloat("Shadow softness", &render_.shadow_softness, 0.f, 4.f, "%.2f");
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 = fixed PCF; above 0 the penumbra widens with blocker distance (PCSS)");
      ImGui::Checkbox("Ambient occlusion", &render_.ssao);
      if (render_.ssao) {
        ImGui::SliderFloat("AO radius", &render_.ssao_radius, 0.1f, 3.f, "%.2f m");
        ImGui::SliderFloat("AO strength", &render_.ssao_strength, 0.f, 1.f, "%.2f");
      }
      ImGui::Checkbox("Bloom", &render_.bloom);
      if (render_.bloom) {
        ImGui::SliderFloat("Bloom threshold", &render_.bloom_threshold, 0.f, 4.f, "%.2f");
        ImGui::SliderFloat("Bloom intensity", &render_.bloom_intensity, 0.f, 2.f, "%.2f");
      }
      ImGui::SliderFloat("Exposure", &render_.exposure, 0.1f, 4.f, "%.2f");
      ImGui::SliderFloat("Contrast", &render_.contrast, 0.5f, 2.f, "%.2f");
      ImGui::SliderFloat("Saturation", &render_.saturation, 0.f, 2.f, "%.2f");
      ImGui::SliderFloat("Vignette", &render_.vignette, 0.f, 1.f, "%.2f");
      ImGui::Checkbox("Depth of field", &render_.dof);
      if (render_.dof) {
        ImGui::SliderFloat("Focus distance", &render_.dof_focus, 0.5f, 100.f, "%.1f m", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("Sharp range", &render_.dof_range, 0.f, 50.f, "%.1f m");
        ImGui::SliderFloat("Blur radius", &render_.dof_blur, 0.f, 24.f, "%.0f px");
      }
      ImGui::Checkbox("Temporal anti-aliasing", &render_.taa);
      if (render_.taa) ImGui::SliderFloat("TAA blend", &render_.taa_blend, 0.02f, 0.5f, "%.2f");
      ImGui::EndMenu();
    }
    ImGui::SliderFloat("Field of view", &fov_deg_, 20.f, 110.f, "%.0f deg");
    ImGui::Separator();
    if (ImGui::BeginMenu("Environment")) {
      Environment& env = doc_.environment;
      bool ch = false;
      ch |= ImGui::ColorEdit3("Sky top", env.sky_top, ImGuiColorEditFlags_Float);
      ch |= ImGui::ColorEdit3("Sky horizon", env.sky_horizon, ImGuiColorEditFlags_Float);
      ch |= ImGui::ColorEdit3("Ground", env.ground, ImGuiColorEditFlags_Float);
      ch |= ImGui::SliderFloat("Intensity", &env.intensity, 0.f, 4.f, "%.2f");
      ch |= ImGui::Checkbox("Default sun when no lights", &env.implicit_sun);
      ch |= ImGui::Checkbox("Show as background", &env.draw_background);
      ImGui::Separator();
      const std::string& mp = doc_.environment_map_path();
      ImGui::TextDisabled("HDR map: %s", mp.empty() ? "(none: gradient sky)" : mp.substr(mp.find_last_of("/\\") == std::string::npos ? 0 : mp.find_last_of("/\\") + 1).c_str());
      if (ImGui::Button("Load HDR...")) {
        dialog_.open(FileDialog::Mode::Open, "Load HDR environment", files_.dir(), {".hdr", ".exr", ".dds", ".ktx2"}, "", [this](const std::string& p) {
          std::string err;
          if (doc_.set_environment_map(p, &err)) log("environment " + p);
          else error(err);
        });
      }
      if (doc_.environment.map) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) doc_.clear_environment_map();
        float deg = env.rotation * 57.29578f;
        if (ImGui::SliderFloat("Rotation", &deg, -180.f, 180.f, "%.0f deg")) { env.rotation = deg / 57.29578f; ch = true; }
      }
      if (ch) doc_.environment_changed();
      if (ImGui::Button("Reset colours")) {
        const EnvironmentMap* keep = env.map;
        const float rot = env.rotation;
        const bool bg = env.draw_background;
        env = Environment{};
        env.map = keep;
        env.rotation = rot;
        env.draw_background = bg;
        doc_.environment_changed();
      }
      ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::BeginMenu("Workspace")) {
      for (size_t i = 0; i < kWorkspaceCount; ++i) {
        const Workspace& w = workspaces()[i];
        if (ImGui::MenuItem((std::string(w.icon) + "  " + w.label).c_str(), nullptr, &w == &current_workspace())) set_workspace(w.id);
      }
      ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Reset layout", nullptr, false)) reset_layout_ = true;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("Puts this workspace's panels back where they started");
    ImGui::EndMenu();
  }
  workspace_menu();
  ImGui::EndMainMenuBar();
}

// ---- hierarchy -------------------------------------------------------------------------------------------------------------------
// Flat list of every entity whose name contains the filter (case-insensitive); the hover text shows where it sits in the tree.
void EditorUi::hierarchy_filtered() {
  auto lower = [](std::string x) { for (char& c : x) c = char(std::tolower((unsigned char)c)); return x; };
  const std::string needle = lower(filter_);
  size_t shown = 0;
  for (uint64_t uid : doc_.all_uids()) {
    const std::string name = doc_.name_of(uid);
    if (lower(name).find(needle) == std::string::npos) continue;
    ++shown;
    ImGui::PushID(int(uid & 0x7fffffff));
    ImGui::PushID(int(uid >> 31));
    if (ImGui::Selectable((std::string(entity_icon(uid)) + "  " + (name.empty() ? "(unnamed)" : name)).c_str(), doc_.is_selected(uid), ImGuiSelectableFlags_AllowOverlap))
      doc_.select(uid, ImGui::GetIO().KeyCtrl);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) frame_entities({uid});
    if (ImGui::IsItemHovered()) {
      std::string path = name;
      for (uint64_t a = doc_.parent_of(uid); a != 0; a = doc_.parent_of(a)) path = doc_.name_of(a) + " / " + path;
      ImGui::SetTooltip("%s", path.c_str());
    }
    outliner_toggles(uid);
    ImGui::PopID();
    ImGui::PopID();
  }
  if (!shown) ImGui::TextDisabled("No entity matches");
}

void EditorUi::hierarchy_node(const Hierarchy& h, uint64_t uid) {
  const auto& kids = h.kids(uid);
  ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_FramePadding |
                             ImGuiTreeNodeFlags_AllowOverlap;   // the eye / lock sit on top of the row
  if (kids.empty()) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
  if (doc_.is_selected(uid)) flags |= ImGuiTreeNodeFlags_Selected;
  ImGui::PushID(int(uid & 0x7fffffff));
  ImGui::PushID(int(uid >> 31));
  const std::string name = doc_.name_of(uid);
  bool open;
  if (rename_uid_ == uid) {
    ImGui::SetNextItemWidth(-1);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s", name.c_str());
    if (rename_focus_) { ImGui::SetKeyboardFocusHere(); rename_focus_ = false; }
    if (ImGui::InputText("##rename", buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
      doc_.set_name(uid, buf);
      rename_uid_ = 0;
    } else if (ImGui::IsItemDeactivated()) {
      if (!ImGui::IsKeyPressed(ImGuiKey_Escape)) doc_.set_name(uid, buf);
      rename_uid_ = 0;
    }
    open = !kids.empty();
    if (open) ImGui::TreePush("");
  } else {
    const bool is_root = doc_.is_prefab_root(uid), member = doc_.instance_of(uid) != 0;
    const bool dim = hidden(uid);
    if (member || is_root) ImGui::PushStyleColor(ImGuiCol_Text, is_root ? ImVec4(0.45f, 0.72f, 1.f, 1.f) : ImVec4(0.62f, 0.78f, 0.95f, 1.f));
    if (dim) ImGui::PushStyleColor(ImGuiCol_Text, theme::text_dim());
    open = ImGui::TreeNodeEx("##node", flags, "%s  %s%s", entity_icon(uid), name.empty() ? "(unnamed)" : name.c_str(), is_root ? "  [prefab]" : "");
    if (dim) ImGui::PopStyleColor();
    if (member || is_root) ImGui::PopStyleColor();
    if (is_root && ImGui::IsItemHovered()) ImGui::SetTooltip("Prefab instance of %s", doc_.prefab_path(uid).c_str());
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) doc_.select(uid, ImGui::GetIO().KeyCtrl);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) { rename_uid_ = uid; rename_focus_ = true; }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !doc_.is_selected(uid)) doc_.select(uid);
    if (ImGui::BeginPopupContextItem("ctx")) {
      if (ImGui::MenuItem("Create empty child")) {
        uint64_t c = doc_.create_entity("Empty", uid);
        doc_.select(c);
      }
      if (ImGui::MenuItem("Rename")) { rename_uid_ = uid; rename_focus_ = true; }
      if (ImGui::MenuItem("Copy")) copy_selection();
      if (ImGui::MenuItem("Paste as child")) paste(true);
      if (ImGui::MenuItem("Duplicate")) duplicate_selection();
      if (ImGui::MenuItem("Delete")) delete_selection();
      ImGui::Separator();
      if (ImGui::BeginMenu("Prefab")) {
        prefab_items(uid);
        ImGui::EndMenu();
      }
      ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropSource()) {
      ImGui::SetDragDropPayload("ENTITY", &uid, sizeof uid);
      ImGui::TextUnformatted(name.c_str());
      ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ENTITY")) {
        const uint64_t dragged = *static_cast<const uint64_t*>(p->Data);
        std::vector<uint64_t> moving = doc_.is_selected(dragged) ? doc_.selection() : std::vector<uint64_t>{dragged};
        doc_.begin_edit("Reparent");
        for (uint64_t m : moving) {
          std::string why;
          if (!doc_.reparent(m, uid, true, &why)) log("reparent: " + why);
        }
        doc_.end_edit();
      }
      ImGui::EndDragDropTarget();
    }
    outliner_toggles(uid);
  }
  if (open && !kids.empty()) {
    for (uint64_t k : kids) hierarchy_node(h, k);
    ImGui::TreePop();
  }
  ImGui::PopID();
  ImGui::PopID();
}

void EditorUi::hierarchy_panel() {
  if (ImGui::Begin(panel_id("Hierarchy").c_str())) {
    if (ImGui::Button("+")) ImGui::OpenPopup("create_menu");
    if (ImGui::BeginPopup("create_menu")) {
      if (ImGui::MenuItem("Empty")) create_primitive("Empty", 0);
      if (ImGui::MenuItem("Cube")) create_primitive("Cube", 1);
      if (ImGui::MenuItem("Sphere")) create_primitive("Sphere", 2);
      if (ImGui::MenuItem("Plane")) create_primitive("Plane", 3);
      if (ImGui::MenuItem("Camera")) create_primitive("Camera", 4);
    ImGui::Separator();
    if (ImGui::MenuItem("Directional Light")) create_primitive("Directional Light", 5);
    if (ImGui::MenuItem("Point Light")) create_primitive("Point Light", 6);
    if (ImGui::MenuItem("Spot Light")) create_primitive("Spot Light", 7);
      ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%zu entities", doc_.all_uids().size());
    ImGui::Separator();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Filter by name...", filter_, sizeof filter_);
    const Hierarchy h = doc_.hierarchy();
    if (filter_[0]) hierarchy_filtered();
    else for (uint64_t r : h.roots) hierarchy_node(h, r);
    // Empty area: click to deselect, drop to unparent.
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("##empty", ImVec2(std::max(avail.x, 1.f), std::max(avail.y, 24.f)));
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) doc_.clear_selection();
    if (ImGui::BeginDragDropTarget()) {
      if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ENTITY")) {
        const uint64_t dragged = *static_cast<const uint64_t*>(p->Data);
        std::vector<uint64_t> moving = doc_.is_selected(dragged) ? doc_.selection() : std::vector<uint64_t>{dragged};
        doc_.begin_edit("Unparent");
        for (uint64_t m : moving) doc_.reparent(m, 0, true);
        doc_.end_edit();
      }
      ImGui::EndDragDropTarget();
    }
  }
  ImGui::End();
}

// ---- inspector ----------------------------------------------------------------------------------------------------------------------
namespace {
struct EditTrack {
  bool changed = false, begin = false, end = false;
  void widget(bool c, const char*) {
    if (ImGui::IsItemActivated()) begin = true;
    if (c) changed = true;
    if (ImGui::IsItemDeactivated()) end = true;
  }
};

ImGuiDataType data_type(FieldType t) {
  switch (t) {
    case FieldType::I8: return ImGuiDataType_S8;
    case FieldType::U8: return ImGuiDataType_U8;
    case FieldType::I16: return ImGuiDataType_S16;
    case FieldType::U16: return ImGuiDataType_U16;
    case FieldType::I32: return ImGuiDataType_S32;
    case FieldType::U32: return ImGuiDataType_U32;
    case FieldType::I64: return ImGuiDataType_S64;
    case FieldType::U64: return ImGuiDataType_U64;
    case FieldType::F64: return ImGuiDataType_Double;
    default: return ImGuiDataType_Float;
  }
}
}  // namespace

namespace {
// An icon for an inspector section, by component name (schema names, see Document::schema).
const char* component_icon(const std::string& n) {
  struct M { const char* key; const char* icon; };
  static const M kMap[] = {{"Transform", ICON_MOVE_3D}, {"Name", ICON_TYPE}, {"MeshRenderer", ICON_BOX}, {"Camera", ICON_VIDEO}, {"Light", ICON_LIGHTBULB},
                           {"Collider", ICON_SHIELD}, {"RigidBody", ICON_ATOM}, {"Joint", ICON_LINK}, {"Skin", ICON_BONE}, {"Anim", ICON_PERSON_STANDING},
                           {"Audio", ICON_VOLUME_2}, {"Reverb", ICON_AUDIO_LINES}, {"Particle", ICON_SPARKLES}, {"Terrain", ICON_MOUNTAIN},
                           {"Voxel", ICON_MOUNTAIN_SNOW}, {"Water", ICON_WAVES}, {"Brush", ICON_HAMMER}, {"Scatter", ICON_TREES}, {"Nav", ICON_ROUTE}, {"AI", ICON_USER},
                           {"Net", ICON_NETWORK}, {"Replic", ICON_NETWORK}, {"Ui", ICON_LAYOUT_TEMPLATE}, {"UI", ICON_LAYOUT_TEMPLATE}, {"Script", ICON_CODE_XML},
                           {"Wind", ICON_WIND}, {"Prefab", ICON_PUZZLE}};
  for (const M& m : kMap)
    if (n.rfind(m.key, 0) == 0) return m.icon;
  return ICON_PUZZLE;
}
}  // namespace

void EditorUi::component_ui(uint64_t uid, ComponentId comp) {
  Entity e = doc_.find(uid);
  World& w = doc_.world;
  const std::string& cname = doc_.schema.name_of(comp);
  const auto* fields = doc_.schema.fields(comp);
  if (!fields) return;
  const bool removable = comp != doc_.core.name && comp != doc_.core.transform;
  bool keep = true;
  ImGui::PushID(int(comp));
  const bool over = doc_.instance_of(uid) != 0 && doc_.component_overridden(uid, comp);
  const std::string header = std::string(component_icon(cname)) + "  " + (over ? cname + "  (overridden)" : cname) + "###" + cname;
  if (over) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.78f, 0.3f, 1.f));
  ImGui::PushStyleColor(ImGuiCol_Header, theme::col(0.165f, 0.184f, 0.216f));          // section bars: slate, not the accent (that marks selection)
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, theme::col(0.20f, 0.224f, 0.267f));
  ImGui::PushStyleColor(ImGuiCol_HeaderActive, theme::col(0.231f, 0.259f, 0.314f));
  const bool open = removable ? ImGui::CollapsingHeader(header.c_str(), &keep, ImGuiTreeNodeFlags_DefaultOpen) : ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
  ImGui::PopStyleColor(3);
  if (over) ImGui::PopStyleColor();
  if (over && ImGui::BeginPopupContextItem("revert_comp")) {
    if (ImGui::MenuItem("Revert to prefab")) doc_.revert_component(uid, comp);
    ImGui::EndPopup();
  }
  if (!keep) {
    doc_.begin_edit("Remove " + cname);
    if (doc_.is_selected(uid)) for (uint64_t u : std::vector<uint64_t>(doc_.selection())) doc_.remove_component(u, comp);
    else doc_.remove_component(uid, comp);
    doc_.end_edit();
    ImGui::PopID();
    return;
  }
  if (!open) {
    ImGui::PopID();
    return;
  }
  std::vector<std::byte> buf(w.info(comp).size);
  std::memcpy(buf.data(), w.get_raw(e, comp), buf.size());
  const std::vector<std::byte> orig = buf;
  EditTrack tr;
  const CoreComponents& cc = doc_.core;

  if (comp == cc.transform) {
    auto* t = reinterpret_cast<Transform*>(buf.data());
    float deg[3];
    if (euler_.uid != uid || std::fabs(euler_.quat[0] - t->rotation[0]) + std::fabs(euler_.quat[1] - t->rotation[1]) +
                                     std::fabs(euler_.quat[2] - t->rotation[2]) + std::fabs(euler_.quat[3] - t->rotation[3]) > 1e-5f) {
      euler_.uid = uid;
      std::memcpy(euler_.quat, t->rotation, sizeof euler_.quat);
      quat_to_euler(t->rotation, euler_.euler);
    }
    for (int i = 0; i < 3; ++i) deg[i] = euler_.euler[i] * 57.29578f + 0.0f;  // + 0 turns -0 into 0
    tr.widget(theme::vec3_field("Position", t->position, 0.05f), "Position");
    const bool rot = theme::vec3_field("Rotation", deg, 0.5f, "%.1f");
    tr.widget(rot, "Rotation");
    if (rot) {
      for (int i = 0; i < 3; ++i) euler_.euler[i] = deg[i] / 57.29578f;
      euler_to_quat(euler_.euler, t->rotation);
      std::memcpy(euler_.quat, t->rotation, sizeof euler_.quat);
    }
    tr.widget(theme::vec3_field("Scale", t->scale, 0.01f), "Scale");
  } else if (comp == cc.camera) {
    auto* c = reinterpret_cast<Camera*>(buf.data());
    int proj = int(c->projection);
    const char* names[] = {"Perspective", "Orthographic"};
    if (ImGui::BeginCombo("Projection", names[proj ? 1 : 0])) {
      for (int i = 0; i < 2; ++i)
        if (ImGui::Selectable(names[i], proj == i)) { c->projection = uint32_t(i); tr.changed = true; tr.begin = tr.end = true; }
      ImGui::EndCombo();
    }
    if (c->projection == uint32_t(Projection::Perspective)) {
      float deg = c->fov_y * 57.29578f;
      ImGui::SliderFloat("Field of view", &deg, 5.f, 150.f, "%.1f deg");
      tr.widget(ImGui::IsItemEdited(), "fov");
      c->fov_y = deg / 57.29578f;
    } else {
      ImGui::DragFloat("Height", &c->ortho_height, 0.05f, 0.01f, 1000.f);
      tr.widget(ImGui::IsItemEdited(), "height");
    }
    ImGui::DragFloat("Near", &c->near_plane, 0.01f, 0.001f, 1000.f);
    tr.widget(ImGui::IsItemEdited(), "near");
    ImGui::DragFloat("Far", &c->far_plane, 1.f, 0.1f, 100000.f);
    tr.widget(ImGui::IsItemEdited(), "far");
    c->near_plane = std::max(c->near_plane, 0.0005f);
    c->far_plane = std::max(c->far_plane, c->near_plane + 0.01f);
  } else if (comp == cc.mesh_renderer) {
    auto* m = reinterpret_cast<MeshRenderer*>(buf.data());
    const std::string cur = m->mesh < doc_.mesh_names.size() ? doc_.mesh_names[m->mesh] : "(none)";
    if (ImGui::BeginCombo("Mesh", cur.c_str())) {
      if (ImGui::Selectable("(none)", m->mesh == kNoAsset)) { m->mesh = kNoAsset; tr.changed = tr.begin = tr.end = true; }
      for (uint32_t i = 0; i < doc_.mesh_names.size(); ++i)
        if (ImGui::Selectable((doc_.mesh_names[i] + "##" + std::to_string(i)).c_str(), m->mesh == i)) { m->mesh = i; tr.changed = tr.begin = tr.end = true; }
      ImGui::EndCombo();
    }
    const std::string mcur = m->material == kNoAsset ? "(from mesh)" : "Material " + std::to_string(m->material);
    if (ImGui::BeginCombo("Material", mcur.c_str())) {
      if (ImGui::Selectable("(from mesh)", m->material == kNoAsset)) { m->material = kNoAsset; tr.changed = tr.begin = tr.end = true; }
      for (uint32_t i = 0; i < doc_.assets.materials.size(); ++i)
        if (ImGui::Selectable(("Material " + std::to_string(i)).c_str(), m->material == i)) { m->material = i; tr.changed = tr.begin = tr.end = true; }
      ImGui::EndCombo();
    }
  } else if (comp == cc.light) {
    auto* l = reinterpret_cast<Light*>(buf.data());
    const char* names[] = {"Directional", "Point", "Spot"};
    const int ty = int(std::min<uint32_t>(l->type, 2));
    if (ImGui::BeginCombo("Type", names[ty])) {
      for (int i = 0; i < 3; ++i)
        if (ImGui::Selectable(names[i], ty == i)) { l->type = uint32_t(i); tr.changed = true; tr.begin = tr.end = true; }
      ImGui::EndCombo();
    }
    ImGui::ColorEdit3("Colour", l->color, ImGuiColorEditFlags_Float);
    tr.widget(ImGui::IsItemEdited(), "colour");
    ImGui::DragFloat("Intensity", &l->intensity, 0.05f, 0.f, 100000.f, "%.2f");
    tr.widget(ImGui::IsItemEdited(), "intensity");
    l->intensity = std::max(l->intensity, 0.f);
    if (l->type != uint32_t(LightType::Directional)) {
      ImGui::DragFloat("Range", &l->range, 0.05f, 0.f, 10000.f, l->range > 0.f ? "%.2f m" : "unlimited");
      tr.widget(ImGui::IsItemEdited(), "range");
      l->range = std::max(l->range, 0.f);
    }
    if (l->type == uint32_t(LightType::Spot)) {
      float inner = l->inner_cone * 57.29578f, outer = l->outer_cone * 57.29578f;
      ImGui::SliderFloat("Outer cone", &outer, 1.f, 89.f, "%.1f deg");
      tr.widget(ImGui::IsItemEdited(), "outer");
      ImGui::SliderFloat("Inner cone", &inner, 0.f, outer, "%.1f deg");
      tr.widget(ImGui::IsItemEdited(), "inner");
      l->outer_cone = outer / 57.29578f;
      l->inner_cone = std::min(inner, outer) / 57.29578f;
    }
    {
      bool sh = l->cast_shadows != 0;
      if (ImGui::Checkbox("Cast shadows", &sh)) { l->cast_shadows = sh ? 1u : 0u; tr.changed = true; tr.begin = tr.end = true; }
    }
  } else if (comp == doc_.brush.brush) {
    brush_inspector(uid, buf.data(), &tr.changed, &tr.begin, &tr.end);
  } else if (comp == cc.parent) {
    auto* p = reinterpret_cast<Parent*>(buf.data());
    const uint64_t pu = doc_.uid_of(p->entity);
    ImGui::TextDisabled("Parent");
    ImGui::SameLine();
    if (ImGui::SmallButton(pu ? doc_.name_of(pu).c_str() : "(none)") && pu) doc_.select(pu);
  } else {
    // Generic editor driven by the schema.
    for (const FieldDesc& f : *fields) {
      std::byte* p = buf.data() + f.offset;
      const char* label = f.name.c_str();
      switch (f.type) {
        case FieldType::Bool:
          ImGui::Checkbox(label, reinterpret_cast<bool*>(p));
          tr.widget(ImGui::IsItemEdited(), label);
          if (ImGui::IsItemEdited()) { tr.begin = tr.end = true; }
          break;
        case FieldType::String:
          ImGui::InputText(label, reinterpret_cast<char*>(p), f.count);
          tr.widget(ImGui::IsItemEdited(), label);
          break;
        case FieldType::Entity:
          for (uint32_t k = 0; k < f.count; ++k) {
            Entity* en = reinterpret_cast<Entity*>(p) + k;
            const uint64_t tu = doc_.uid_of(*en);
            ImGui::PushID(int(k));
            ImGui::TextUnformatted(label);
            ImGui::SameLine();
            const std::string txt = tu ? doc_.name_of(tu) : "(none)";
            if (ImGui::Button((txt + "##ref").c_str())) ImGui::OpenPopup("pick_entity");
            if (ImGui::BeginPopup("pick_entity")) {  // click to pick from a searchable list (dragging from the hierarchy works too)
              static char pick_filter[48] = {};
              ImGui::SetNextItemWidth(220);
              ImGui::InputTextWithHint("##pf", "search...", pick_filter, sizeof pick_filter);
              std::string needle = lower(pick_filter);
              if (ImGui::Selectable("(none / world)")) { *en = Entity{}; tr.changed = tr.begin = tr.end = true; }
              ImGui::BeginChild("pick_list", ImVec2(220, 200));
              for (uint64_t cand : doc_.all_uids()) {
                const std::string nm = doc_.name_of(cand);
                if (!needle.empty() && lower(nm).find(needle) == std::string::npos) continue;
                ImGui::PushID(int(cand));
                if (ImGui::Selectable(nm.c_str(), cand == tu)) {
                  *en = doc_.find(cand);
                  tr.changed = tr.begin = tr.end = true;
                  ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
              }
              ImGui::EndChild();
              ImGui::EndPopup();
            }
            if (ImGui::BeginDragDropTarget()) {
              if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("ENTITY")) {
                *en = doc_.find(*static_cast<const uint64_t*>(pl->Data));
                tr.changed = tr.begin = tr.end = true;
              }
              ImGui::EndDragDropTarget();
            }
            if (tu) {
              ImGui::SameLine();
              if (ImGui::SmallButton("x")) { *en = Entity{}; tr.changed = tr.begin = tr.end = true; }
            }
            ImGui::PopID();
          }
          break;
        default: {
          const bool is_float = f.type == FieldType::F32 || f.type == FieldType::F64;
          const size_t elem = f.type == FieldType::F64 || f.type == FieldType::I64 || f.type == FieldType::U64 ? 8 :
                              f.type == FieldType::F32 || f.type == FieldType::I32 || f.type == FieldType::U32 ? 4 :
                              f.type == FieldType::I16 || f.type == FieldType::U16 ? 2 : 1;
          (void)elem;
          ImGui::DragScalarN(label, data_type(f.type), p, int(f.count), is_float ? 0.01f : 0.25f);
          tr.widget(ImGui::IsItemEdited(), label);
        }
      }
    }
  }

  if (comp == doc_.audio.source) {  // audition the source from where it sits in the scene
    ImGui::PushID("audio_src");
    if (ImGui::Button("Play")) { std::string e; if (!audio_->play_source(doc_, uid, &e)) error("audio: " + e); }
    ImGui::SameLine();
    if (ImGui::Button("Stop")) audio_->stop_all(0.05f);
    ImGui::SameLine();
    ImGui::TextDisabled("(plays from the entity; the viewport camera listens)");
    ImGui::PopID();
  }
  if (tr.begin) doc_.begin_edit("Edit " + cname);
  if (tr.changed) {
    doc_.set_component(uid, comp, buf.data());
    // Multi-select: the bytes this edit changed are written to every other selected entity that has the component.
    if (doc_.selection().size() > 1 && doc_.is_selected(uid))
      for (uint64_t u : std::vector<uint64_t>(doc_.selection())) {
        Entity oe = doc_.find(u);
        if (u == uid || !oe.valid() || !w.has_raw(oe, comp)) continue;
        std::vector<std::byte> other(buf.size());
        std::memcpy(other.data(), w.get_raw(oe, comp), other.size());
        for (size_t i = 0; i < buf.size(); ++i)
          if (buf[i] != orig[i]) other[i] = buf[i];
        doc_.set_component(u, comp, other.data());
      }
  }
  if (tr.end) doc_.end_edit();
  ImGui::PopID();
}

// Prefab box at the top of the inspector: where the entity comes from and what differs from it.
void EditorUi::prefab_inspector(uint64_t uid) {
  const uint64_t root = doc_.instance_of(uid);
  const bool is_root = doc_.is_prefab_root(uid);
  if (!root && !is_root) return;
  const uint64_t inst = is_root ? uid : root;
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.72f, 1.f, 1.f));
  const std::string path = doc_.prefab_path(inst);
  ImGui::Text("Prefab: %s", path.substr(path.find_last_of("/\\") == std::string::npos ? 0 : path.find_last_of("/\\") + 1).c_str());
  ImGui::PopStyleColor();
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", path.c_str());
  if (ImGui::SmallButton("Apply")) {
    std::string err;
    if (!doc_.apply_instance(inst, &err)) error("apply: " + err);
  }
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("Write this instance into the prefab file; every other instance follows (except what it overrides)");
  ImGui::SameLine();
  if (ImGui::SmallButton("Revert all")) doc_.revert_instance(inst);
  ImGui::SameLine();
  if (ImGui::SmallButton("Unpack")) doc_.unpack(inst);
  if (!is_root) { ImGui::SameLine(); if (ImGui::SmallButton("Root")) doc_.select(root); }
  // what differs, field by field, for the selected entity
  const std::vector<PrefabFieldKey> mine = doc_.entity_overrides(uid);
  const auto removed = doc_.removed_components(uid);
  if (!mine.empty() || !removed.empty()) {
    if (ImGui::TreeNodeEx("Overrides", ImGuiTreeNodeFlags_DefaultOpen)) {
      for (const PrefabFieldKey& k : mine) {
        ImGui::PushID((k.comp + k.field).c_str());
        ImGui::Text("%s.%s", k.comp.c_str(), k.field.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Revert")) doc_.revert_field(uid, doc_.schema.find(k.comp), k.field);
        ImGui::PopID();
      }
      for (ComponentId c : removed) {
        ImGui::PushID(int(c));
        ImGui::Text("%s removed", doc_.schema.name_of(c).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Restore")) doc_.revert_component(uid, c);
        ImGui::PopID();
      }
      ImGui::TreePop();
    }
  }
}

void EditorUi::inspector_panel() {
  if (ImGui::Begin(panel_id("Inspector").c_str())) {
    const uint64_t uid = doc_.primary();
    if (!uid) {
      ImGui::TextDisabled("Nothing selected");
    } else {
      if (doc_.selection().size() > 1) {
        ImGui::TextDisabled("%zu selected (showing the last)", doc_.selection().size());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Edits set the changed fields on every selected entity that has the component");
      }
      char name[64];
      std::snprintf(name, sizeof name, "%s", doc_.name_of(uid).c_str());
      ImGui::SetNextItemWidth(-1);
      const bool changed = ImGui::InputText("##name", name, sizeof name);
      EditTrack tr;
      tr.widget(changed, "name");
      if (tr.begin) doc_.begin_edit("Rename");
      if (tr.changed) doc_.set_name(uid, name);
      if (tr.end) doc_.end_edit();
      ImGui::TextDisabled("id %llu", (unsigned long long)uid);
      prefab_inspector(uid);
      ImGui::Separator();
      for (ComponentId c : doc_.components_of(uid)) {
        if (c == doc_.core.name) continue;
        if (!doc_.exists(uid)) break;
        component_ui(uid, c);
      }
      ImGui::Spacing();
      if (doc_.exists(uid)) {
        if (ImGui::Button("Add Component", ImVec2(-1, 0))) ImGui::OpenPopup("add_comp");
        if (ImGui::BeginPopup("add_comp")) {
          if (ImGui::BeginMenu("Physics presets")) {
            physics_presets_menu();
            ImGui::EndMenu();
          }
          ImGui::Separator();
          auto list = doc_.addable_components(uid);
          if (list.empty()) ImGui::TextDisabled("Nothing to add");
          for (ComponentId c : list)
            if (ImGui::MenuItem(doc_.schema.name_of(c).c_str())) {
              doc_.begin_edit("Add " + doc_.schema.name_of(c));
              for (uint64_t u : std::vector<uint64_t>(doc_.selection())) doc_.add_component(u, c);
              doc_.end_edit();
            }
          ImGui::EndPopup();
        }
      }
    }
  }
  ImGui::End();
}

// ---- viewport ------------------------------------------------------------------------------------------------------------------------
void EditorUi::nav_overlays(const Projector& pj, ImDrawList* dl) {
  if (!(show_navmesh_ && nav_.mesh.valid()) && !nav_test_path_.found()) return;
  struct Sink : LineSink {
    const Projector& pj;
    ImDrawList* dl;
    Sink(const Projector& p, ImDrawList* d) : pj(p), dl(d) {}
    void line(const float a[3], const float b[3], const float c[4], float w) override { pj.line(dl, a, b, C(c[0], c[1], c[2], c[3]), w); }
  } sink(pj, dl);
  if (show_navmesh_ && nav_.mesh.valid()) draw_navmesh(nav_.mesh, sink);
  if (nav_test_path_.found()) draw_nav_path(nav_test_path_, sink);
}

void EditorUi::net_overlays(const Projector& pj, ImDrawList* dl) {
  if (!netplay_ || !show_net_ghosts_ || netplay_->client_count() == 0) return;
  struct Sink : LineSink {
    const Projector& pj;
    ImDrawList* dl;
    Sink(const Projector& p, ImDrawList* d) : pj(p), dl(d) {}
    void line(const float a[3], const float b[3], const float c[4], float w) override { pj.line(dl, a, b, C(c[0], c[1], c[2], c[3]), w); }
  } sink(pj, dl);
  const size_t which = size_t(std::clamp(net_ghost_client_, 0, int(netplay_->client_count()) - 1));
  const float col[4] = {1.f, 0.6f, 0.15f, 0.9f};   // orange: what client `which` sees (the real entities are drawn as usual)
  draw_net_ghosts(netplay_->ghosts(which), sink, col);
}

void EditorUi::ai_overlays(const Projector& pj, ImDrawList* dl) {
  if (!doc_.simulating() || !show_ai_labels_) return;
  doc_.world.each<ai::AIAgent, WorldMatrix>([&](Entity e, ai::AIAgent& a, WorldMatrix& wm) {
    const float head[3] = {wm.m.m[12], wm.m.m[13] + 2.2f, wm.m.m[14]};
    ImVec2 p;
    if (!pj.point(head, &p)) return;
    const ai::Blackboard* bb = ai_.blackboard(e);
    std::string text = bb ? bb->text("state") : std::string();
    if (text.empty()) text = ai::status_name(ai::Status(a.status));
    const ai::AIPerception* per = doc_.world.get<ai::AIPerception>(e);
    if (per && per->visible) text += "  (sees)";
    const ImVec2 sz = ImGui::CalcTextSize(text.c_str());
    dl->AddRectFilled(ImVec2(p.x - sz.x * 0.5f - 4, p.y - sz.y - 2), ImVec2(p.x + sz.x * 0.5f + 4, p.y + 2), IM_COL32(20, 20, 24, 190), 3.f);
    dl->AddText(ImVec2(p.x - sz.x * 0.5f, p.y - sz.y), a.status == 2 ? IM_COL32(120, 235, 130, 255) : IM_COL32(230, 230, 235, 255), text.c_str());
  });
}

// Lumina GI probes: a dot per probe of one level, coloured by the light it holds (the mean over six directions, tone-mapped), at its relocated place;
// probes inside geometry as red rings, those not traced yet as grey rings.
void EditorUi::gi_overlays(const Projector& pj, ImDrawList* dl) {
  gi_probes_drawn_ = 0;
  const gi::ProbeCascades* c = gi_.volume();
  if (!show_gi_probes_ || !c || c->levels() == 0) return;
  const gi::ProbeVolume& v = c->level(uint32_t(std::clamp(gi_probe_level_, 0, int(c->levels()) - 1)));
  const gi::V3 dirs[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  for (uint32_t i = 0; i < v.probe_count(); ++i) {
    const gi::V3 p = v.probe_position(i);
    const float pf[3] = {p.x, p.y, p.z};
    ImVec2 s;
    if (!pj.point(pf, &s)) continue;
    if (s.x < pj.origin.x || s.y < pj.origin.y || s.x > pj.origin.x + pj.size.x || s.y > pj.origin.y + pj.size.y) continue;
    ++gi_probes_drawn_;
    if (v.probe_updates(i) == 0) {
      dl->AddCircle(s, gi_probe_size_, IM_COL32(150, 150, 150, 200), 12, 1.5f);
      continue;
    }
    if (!v.probe_active(i)) {
      dl->AddCircle(s, gi_probe_size_, IM_COL32(230, 60, 50, 230), 12, 2.f);
      continue;
    }
    gi::V3 e{};
    for (const gi::V3& d : dirs) e = e + v.probe_irradiance(i, d);
    e = e * (1.f / 6.f);
    auto tone = [](float x) { return int(std::lround(std::pow(std::clamp(x / (1.f + x), 0.f, 1.f), 1.f / 2.2f) * 255.f)); };
    dl->AddCircleFilled(s, gi_probe_size_, IM_COL32(tone(e.x), tone(e.y), tone(e.z), 255), 12);
    dl->AddCircle(s, gi_probe_size_, IM_COL32(0, 0, 0, 160), 12, 1.f);
  }
}

void EditorUi::draw_overlays(const Projector& pj, ImDrawList* dl) {
  gi_overlays(pj, dl);
  const ViewSpec v = view();
  if (show_grid_) {
    const float h = std::max(std::fabs(v.position[1]), 1.f);
    const float step = std::pow(10.f, std::floor(std::log10(h * 0.6f)));
    const float cx = std::round(v.position[0] / step) * step, cz = std::round(v.position[2] / step) * step;
    const int n = 30;
    for (int i = -n; i <= n; ++i) {
      const float fade = 1.f - std::fabs(float(i)) / float(n + 1);
      const bool major = std::fmod(std::fabs(cx / step + i), 10.f) < 0.5f;
      const float a = (major ? 0.45f : 0.2f) * fade;
      const float x = cx + float(i) * step, z = cz + float(i) * step;
      const float a0[3] = {x, 0, cz - n * step}, a1[3] = {x, 0, cz + n * step};
      const float b0[3] = {cx - n * step, 0, z}, b1[3] = {cx + n * step, 0, z};
      const bool axis_x = std::fabs(x) < step * 0.01f, axis_z = std::fabs(z) < step * 0.01f;
      pj.line(dl, a0, a1, axis_x ? C(0.3f, 0.5f, 1.f, 0.8f) : C(0.7f, 0.7f, 0.75f, a));
      pj.line(dl, b0, b1, axis_z ? C(1.f, 0.3f, 0.3f, 0.8f) : C(0.7f, 0.7f, 0.75f, a));
    }
  }
  nav_overlays(pj, dl);
  pvs_overlays(brushview::Proj{pj.vp, pj.origin, pj.size}, dl);
  ai_overlays(pj, dl);
  net_overlays(pj, dl);
  if (!show_overlays_) return;
  const uint64_t prim = doc_.primary();
  for (uint64_t uid : doc_.all_uids()) {
    Entity e = doc_.find(uid);
    auto* wm = doc_.world.get<WorldMatrix>(e);
    if (!wm) continue;
    const bool sel = doc_.is_selected(uid);
    {
      struct Sink : LineSink {
        const Projector& pj;
        ImDrawList* dl;
        Sink(const Projector& p, ImDrawList* d) : pj(p), dl(d) {}
        void line(const float a[3], const float b[3], const float c[4], float w) override { pj.line(dl, a, b, C(c[0], c[1], c[2], c[3]), w); }
      } sink(pj, dl);
      if (doc_.world.has<Collider>(e) && (sel || show_colliders_)) draw_collider(doc_, uid, sink, sel);
      if (doc_.world.has<Joint>(e) && (sel || show_joints_)) draw_joint(doc_, uid, sink, sel);
      if (sel || show_nav_gizmos_) {
        if (doc_.world.has<nav::NavMeshVolume>(e) || doc_.world.has<nav::NavObstacle>(e) || doc_.world.has<nav::NavArea>(e) || doc_.world.has<nav::NavLink>(e)) draw_nav_components(doc_, uid, sink, sel);
        if (doc_.simulating() && doc_.world.has<nav::NavAgent>(e)) draw_nav_agent(nav_, doc_, uid, sink);
      }
      if ((sel || show_ai_gizmos_) && (doc_.world.has<ai::AIPerception>(e) || doc_.world.has<ai::AITarget>(e))) draw_ai(doc_, uid, sink, sel);
      if ((sel || show_audio_) && (doc_.world.has<audio::AudioSource>(e) || doc_.world.has<audio::ReverbZone>(e) || doc_.world.has<audio::AudioListener>(e)))
        draw_audio(doc_, uid, sink, sel, &audio_->bank());
    }
    const ImU32 col = sel ? (uid == prim ? C(1.f, 0.62f, 0.12f) : C(0.95f, 0.5f, 0.1f, 0.8f)) : C(0.75f, 0.75f, 0.8f, 0.55f);
    auto* mr = doc_.world.get<MeshRenderer>(e);
    const bool has_mesh = mr && mr->mesh < doc_.assets.meshes.size();
    if (has_mesh) {
      if (!sel) continue;
      // object-space bounds drawn through the world matrix (so rotated meshes get an oriented box)
      float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
      for (const SubMesh& sm : doc_.assets.meshes[mr->mesh].submeshes)
        for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], sm.bmin[a]); hi[a] = std::max(hi[a], sm.bmax[a]); }
      if (lo[0] > hi[0]) continue;
      float c[8][3];
      for (int k = 0; k < 8; ++k) {
        const float p[3] = {(k & 1) ? hi[0] : lo[0], (k & 2) ? hi[1] : lo[1], (k & 4) ? hi[2] : lo[2]};
        xform_point(wm->m, p, c[k]);
      }
      static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
      for (auto& ed : edges) pj.line(dl, c[ed[0]], c[ed[1]], col, 1.5f);
      continue;
    }
    const float origin[3] = {wm->m.at(0, 3), wm->m.at(1, 3), wm->m.at(2, 3)};
    if (auto* cam = doc_.world.get<Camera>(e)) {
      // frustum pyramid, 1.5 m deep (orthographic: a box)
      const float depth = 1.5f;
      const float hh = cam->projection == uint32_t(Projection::Orthographic) ? cam->ortho_height * 0.5f * 0.2f : std::tan(cam->fov_y * 0.5f) * depth;
      const float hw = hh * 16.f / 9.f;
      const float local[5][3] = {{0, 0, 0}, {-hw, -hh, -depth}, {hw, -hh, -depth}, {hw, hh, -depth}, {-hw, hh, -depth}};
      float w[5][3];
      for (int k = 0; k < 5; ++k) xform_point(wm->m, local[k], w[k]);
      for (int k = 1; k <= 4; ++k) {
        pj.line(dl, w[0], w[k], col);
        pj.line(dl, w[k], w[k % 4 + 1], col);
      }
      continue;
    }
    if (auto* lt = doc_.world.get<Light>(e)) {
      float fwd[3] = {-wm->m.at(0, 2), -wm->m.at(1, 2), -wm->m.at(2, 2)};
      const float fl = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
      if (fl > 1e-6f) for (float& f : fwd) f /= fl;
      auto world_pt = [&](float x, float y, float z, float* out) { const float lp[3] = {x, y, z}; xform_point(wm->m, lp, out); };
      const ImU32 lcol = sel ? col : C(1.f, 0.9f, 0.4f, 0.75f);
      if (lt->type == uint32_t(LightType::Directional)) {
        float tip[3];
        world_pt(0, 0, -1.5f, tip);
        pj.line(dl, origin, tip, lcol, 2.f);
        for (int k = 0; k < 4; ++k) {  // arrow head + a ring of rays around the shaft
          const float a = float(k) * 1.5707963f, r = 0.25f;
          float b0[3], b1[3];
          world_pt(std::cos(a) * r, std::sin(a) * r, 0, b0);
          world_pt(std::cos(a) * r, std::sin(a) * r, -1.5f, b1);
          pj.line(dl, b0, b1, lcol, 1.f);
          float h[3];
          world_pt(std::cos(a) * 0.12f, std::sin(a) * 0.12f, -1.2f, h);
          pj.line(dl, tip, h, lcol, 1.5f);
        }
      } else if (lt->type == uint32_t(LightType::Point)) {
        const float r = lt->range > 0.f ? std::min(lt->range, 50.f) : 0.4f;
        for (int plane = 0; plane < 3; ++plane) {
          float prev[3];
          for (int k = 0; k <= 24; ++k) {
            const float a = float(k) * 6.2831853f / 24.f, cx = std::cos(a) * r, cy = std::sin(a) * r;
            float cur[3];
            if (plane == 0) world_pt(cx, cy, 0, cur);
            else if (plane == 1) world_pt(cx, 0, cy, cur);
            else world_pt(0, cx, cy, cur);
            if (k) pj.line(dl, prev, cur, lcol, 1.f);
            std::memcpy(prev, cur, sizeof prev);
          }
        }
      } else {
        const float len = lt->range > 0.f ? std::min(lt->range, 20.f) : 2.5f;
        const float rad = std::tan(std::min(lt->outer_cone, 1.5f)) * len;
        float apex[3];
        world_pt(0, 0, 0, apex);
        float prev[3];
        for (int k = 0; k <= 24; ++k) {
          const float a = float(k) * 6.2831853f / 24.f;
          float cur[3];
          world_pt(std::cos(a) * rad, std::sin(a) * rad, -len, cur);
          if (k) pj.line(dl, prev, cur, lcol, 1.f);
          if (k % 6 == 0 && k < 24) pj.line(dl, apex, cur, lcol, 1.f);
          std::memcpy(prev, cur, sizeof prev);
        }
      }
    }
    // plain entity: a small cross marker with a constant on-screen size
    ImVec2 s;
    if (pj.point(origin, &s)) {
      const float r = sel ? 7.f : 5.f;
      dl->AddLine(ImVec2(s.x - r, s.y), ImVec2(s.x + r, s.y), col, 1.5f);
      dl->AddLine(ImVec2(s.x, s.y - r), ImVec2(s.x, s.y + r), col, 1.5f);
      dl->AddCircle(s, r, col, 12, 1.f);
    }
  }
}

void EditorUi::draw_gizmo(const ImVec2& origin, const ImVec2& size) {
  const uint64_t prim = doc_.primary();
  Entity pe = doc_.find(prim);
  bool using_now = false;
  if (pe.valid() && vp_visible_) {
    if (auto* wm = doc_.world.get<WorldMatrix>(pe)) {
      const ViewSpec v = view();
      const Mat4 gl_p = gl_projection(v.proj);
      ImGuizmo::SetOrthographic(false);
      ImGuizmo::SetDrawlist();
      ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);
      ImGuizmo::OPERATION op = gizmo_op_ == 0 ? ImGuizmo::TRANSLATE : gizmo_op_ == 1 ? ImGuizmo::ROTATE : ImGuizmo::SCALE;
      ImGuizmo::MODE mode = (gizmo_local_ || gizmo_op_ == 2) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
      const bool snap = settings_.snap != ImGui::GetIO().KeyCtrl;
      const float snaps[3][3] = {{settings_.snap_move, settings_.snap_move, settings_.snap_move}, {settings_.snap_rotate, settings_.snap_rotate, settings_.snap_rotate}, {settings_.snap_scale, settings_.snap_scale, settings_.snap_scale}};
      Mat4 m = wm->m, delta;
      const bool changed = ImGuizmo::Manipulate(v.view.m, gl_p.m, op, mode, m.m, delta.m, snap ? snaps[gizmo_op_] : nullptr);
      using_now = ImGuizmo::IsUsing();
      if (using_now && !gizmo_was_using_) doc_.begin_edit("Transform");
      if (changed && using_now) {
        // Apply the world-space delta to every selected entity whose ancestors are not also selected.
        for (uint64_t u : doc_.selection()) {
          bool covered = false;
          for (uint64_t a = doc_.parent_of(u); a != 0 && !covered; a = doc_.parent_of(a)) covered = doc_.is_selected(a);
          if (covered) continue;
          Entity e = doc_.find(u);
          auto* ew = doc_.world.get<WorldMatrix>(e);
          auto* et = doc_.world.get<Transform>(e);
          if (!ew || !et) continue;
          Mat4 pw, pinv;
          if (Entity par = doc_.find(doc_.parent_of(u)); par.valid())
            if (auto* pwm = doc_.world.get<WorldMatrix>(par)) pw = pwm->m;
          if (!invert(pw, &pinv)) continue;
          const Transform nt = decompose(pinv * (delta * ew->m));
          Transform out = *et;
          const bool single = doc_.selection().size() == 1;
          if (gizmo_op_ == 0 || !single) std::memcpy(out.position, nt.position, sizeof out.position);
          if (gizmo_op_ == 1) std::memcpy(out.rotation, nt.rotation, sizeof out.rotation);
          if (gizmo_op_ == 2) std::memcpy(out.scale, nt.scale, sizeof out.scale);
          doc_.set_component(u, doc_.core.transform, &out);
        }
      }
    }
  }
  if (!using_now && gizmo_was_using_) doc_.end_edit();
  gizmo_was_using_ = using_now;
}

// Draggable handles of the selected joint: anchors, axes, pulley points. Dragging moves them on the plane facing the camera.
void EditorUi::joint_handles_ui(const Projector& pj, ImDrawList* dl, const ViewSpec& v) {
  ImGuiIO& io = ImGui::GetIO();
  handle_hover_ = false;
  const uint64_t uid = doc_.primary();
  if (!uid || !doc_.world.has<Joint>(doc_.find(uid)) || ImGuizmo::IsUsing()) {
    if (handle_drag_) { doc_.end_edit(); handle_drag_ = false; }
    return;
  }
  const auto hs = joint_handles(doc_, uid);
  const ImVec2 mouse = io.MousePos;
  int hot = -1;
  float best = 10.f;
  std::vector<ImVec2> pos(hs.size());
  for (size_t i = 0; i < hs.size(); ++i) {
    if (!pj.point(hs[i].pos, &pos[i])) { pos[i] = ImVec2(-1e4f, -1e4f); continue; }
    const float dist = std::hypot(mouse.x - pos[i].x, mouse.y - pos[i].y);
    if (dist < best) { best = dist; hot = int(i); }
  }
  if (handle_drag_) {
    for (size_t i = 0; i < hs.size(); ++i) if (hs[i].kind == handle_kind_) hot = int(i);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      doc_.end_edit();
      handle_drag_ = false;
    } else if (hot >= 0) {
      Ray ray;
      float f[3];
      fly_.forward_vector(f);
      if (ray_from_viewport(v.view, v.proj, (mouse.x - vp_origin_.x) / vp_size_.x, (mouse.y - vp_origin_.y) / vp_size_.y, &ray)) {
        const float denom = ray.dir[0] * f[0] + ray.dir[1] * f[1] + ray.dir[2] * f[2];
        if (std::fabs(denom) > 1e-5f) {
          const float* hp = hs[size_t(hot)].pos;
          const float t = ((hp[0] - ray.origin[0]) * f[0] + (hp[1] - ray.origin[1]) * f[1] + (hp[2] - ray.origin[2]) * f[2]) / denom;
          float p[3] = {ray.origin[0] + ray.dir[0] * t, ray.origin[1] + ray.dir[1] * t, ray.origin[2] + ray.dir[2] * t};
          if (settings_.snap != io.KeyCtrl)
            for (float& c : p) c = std::round(c / settings_.snap_move) * settings_.snap_move;
          drag_joint_handle(doc_, uid, handle_kind_, p);
          doc_.update();
        }
      }
    }
  } else if (hot >= 0 && vp_hovered_ && !ImGuizmo::IsOver()) {
    handle_hover_ = true;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      handle_drag_ = true;
      handle_kind_ = hs[size_t(hot)].kind;
      doc_.begin_edit("Move joint handle");
    }
  }
  for (size_t i = 0; i < hs.size(); ++i) {
    const bool active = int(i) == hot && (handle_hover_ || handle_drag_);
    const float r = active ? 6.5f : 5.f;
    const ImU32 col = active ? C(1.f, 1.f, 0.5f) : C(1.f, 0.82f, 0.25f);
    dl->AddRectFilled(ImVec2(pos[i].x - r, pos[i].y - r), ImVec2(pos[i].x + r, pos[i].y + r), col);
    dl->AddRect(ImVec2(pos[i].x - r, pos[i].y - r), ImVec2(pos[i].x + r, pos[i].y + r), C(0.1f, 0.1f, 0.1f), 0.f, 0, 1.f);
  }
}

// Collider / body / joint presets, sized from the selection (joints: a = first selected, b = second, the world when only one is selected).
void EditorUi::physics_presets_menu() {
  const auto& sel = doc_.selection();
  for (int i = 0; i <= int(PhysicsPreset::SixDofJoint); ++i) {
    const PhysicsPreset p = PhysicsPreset(i);
    if (i == int(PhysicsPreset::BallJoint)) ImGui::Separator();
    if (ImGui::MenuItem(preset_name(p), nullptr, false, !sel.empty())) {
      if (is_joint_preset(p)) {
        const uint64_t j = create_joint_preset(doc_, p, sel[0], sel.size() > 1 ? sel[1] : 0);
        if (j) doc_.select(j);
      } else {
        doc_.begin_edit(std::string("Add ") + preset_name(p));
        for (uint64_t u : std::vector<uint64_t>(sel)) add_body_preset(doc_, u, p);
        doc_.end_edit();
      }
    }
  }
}

void EditorUi::viewport_panel() {
  ImGuiIO& io = ImGui::GetIO();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  const bool shown = ImGui::Begin(panel_id("Viewport").c_str(), nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar();
  vp_visible_ = false;
  vp_hovered_ = vp_focused_ = false;
  if (shown) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    if (avail.x >= 8 && avail.y >= 8) {
      vp_visible_ = true;
      vp_origin_ = origin;
      vp_size_ = avail;
      vp_aspect_ = avail.x / avail.y;
      vp_px_w_ = std::max(1u, uint32_t(std::lround(avail.x * io.DisplayFramebufferScale.x)));
      vp_px_h_ = std::max(1u, uint32_t(std::lround(avail.y * io.DisplayFramebufferScale.y)));
      ImGui::Image(vp_tex_, avail);
      const bool item_hovered = ImGui::IsItemHovered() && !ImGui::IsMouseHoveringRect(vp_header_min_, vp_header_max_, false) &&   // not over the chips
                                !ImGui::IsMouseHoveringRect(brush_bar_min_, brush_bar_max_, false);                                  // or the brush bar
      vp_hovered_ = item_hovered;
      vp_focused_ = ImGui::IsWindowFocused();
      ImDrawList* dl = ImGui::GetWindowDrawList();

      Projector pj;
      const ViewSpec v = view();
      pj.vp = v.proj * v.view;
      pj.origin = origin;
      pj.size = avail;
      dl->PushClipRect(origin, ImVec2(origin.x + avail.x, origin.y + avail.y), true);
      if (designer_on_) {
        designer_viewport(origin, avail);   // the UI preview replaces the scene (the host draws dframe_ into the viewport)
      } else {
        draw_overlays(pj, dl);
        terrain_viewport(dl, v);
        if (!doc_.locked() && !sculpting()) {
          joint_handles_ui(pj, dl, v);
          if (gizmo_tool()) draw_gizmo(origin, avail);
        }
        tool_viewport(dl, v);
      }
      dl->PopClipRect();
      if (designer_on_) {
        // skip the scene interactions below: no camera look, no picking
        looking_ = false;
        ImGui::End();
        return;
      }

      // camera look: right mouse held on the viewport
      if (!looking_ && vp_hovered_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !ImGuizmo::IsUsing()) looking_ = true;
      if (looking_ && !ImGui::IsMouseDown(ImGuiMouseButton_Right)) looking_ = false;

      // picking: a click (press+release without dragging) selects
      if (vp_hovered_ && !sculpting() && !click_tool() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing() && !looking_ && !handle_hover_ && !handle_drag_) {
        click_armed_ = true;
        click_pos_ = io.MousePos;
      }
      if (click_armed_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        click_armed_ = false;
        const float dx = io.MousePos.x - click_pos_.x, dy = io.MousePos.y - click_pos_.y;
        if (dx * dx + dy * dy < 16.f && !ImGuizmo::IsUsing()) {   // (a longer drag is the box select tool's)
          Ray ray;
          if (ray_from_viewport(v.view, v.proj, (io.MousePos.x - origin.x) / avail.x, (io.MousePos.y - origin.y) / avail.y, &ray)) {
            PickHit hit = pick(doc_, ray, [this](uint64_t u) { return hidden(u) || locked(u); });
            terrain::TerrainHit th;
            if (terrain_.raycast(doc_.world, ray.origin, ray.dir, hit.uid ? hit.distance : 1e6f, &th)) {  // a terrain surface in front of the nearest entity selects its entity
              const uint64_t tu = doc_.uid_of(th.terrain);
              if (tu) { hit.uid = tu; hit.distance = th.t; }
            }
            if (hit.uid) doc_.select(hit.uid, io.KeyCtrl);
            else if (!io.KeyCtrl) doc_.clear_selection();
          }
        }
      }
      if (doc_.simulating()) {
        const ImU32 sc = sim_paused_ ? C(1.f, 0.8f, 0.2f) : C(1.f, 0.35f, 0.3f);
        dl->AddRect(ImVec2(origin.x + 1, origin.y + 1), ImVec2(origin.x + avail.x - 1, origin.y + avail.y - 1), sc, 0.f, 0, 3.f);
        char st[96];
        std::snprintf(st, sizeof st, "%s  %llu steps  (Shift+F5 stops and restores the scene)", sim_paused_ ? "PAUSED" : "SIMULATING", (unsigned long long)sim_steps_);
        dl->AddText(ImVec2(origin.x + 8, origin.y + avail.y - ImGui::GetTextLineHeight() - 8), sc, st);
      }
      viewport_header(origin, avail);
      brush_bar(origin, avail);
      handle_drops(view());
      // accept dropped glTF files from the assets panel
      if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_GLTF")) {   // where it was let go: a surface under the pointer, else in front of the camera
          float at[3];
          if (!surface_hit(view(), io.MousePos, at, nullptr, false)) spawn_point(at);
          import_gltf(std::string(static_cast<const char*>(p->Data)), at);
        }
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("ASSET_PREFAB")) instantiate_prefab(std::string(static_cast<const char*>(p->Data)));
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("MESH")) {
          const uint32_t mesh = *static_cast<const uint32_t*>(p->Data);
          Transform t;
          spawn_point(t.position);
          uint64_t u = doc_.create_mesh_entity(doc_.mesh_names[mesh], mesh, 0, &t);
          doc_.select(u);
        }
        ImGui::EndDragDropTarget();
      }
    }
  }
  ImGui::End();
  if (!vp_visible_) looking_ = false;
}

// ---- assets / console ---------------------------------------------------------------------------------------------------------------

void EditorUi::meshes_panel() {
  if (ImGui::Begin(panel_id("Meshes").c_str())) {
    for (uint32_t i = 0; i < doc_.mesh_names.size(); ++i) {
      if (doc_.mesh_names[i] == "(terrain)") continue;  // generated chunk meshes
      ImGui::PushID(int(i));
      ImGui::Selectable(doc_.mesh_names[i].c_str());
      if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload("MESH", &i, sizeof i);
        ImGui::TextUnformatted(doc_.mesh_names[i].c_str());
        ImGui::EndDragDropSource();
      }
      if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        Transform t;
        spawn_point(t.position);
        doc_.select(doc_.create_mesh_entity(doc_.mesh_names[i], i, 0, &t));
      }
      ImGui::PopID();
    }
  }
  ImGui::End();
}

void EditorUi::animation_panel() {
  if (ImGui::Begin(panel_id("Animation").c_str())) {
    AnimationPreview& a = *anim_;
    const auto& clips = a.clips();
    const bool avail = a.available();
    if (!avail) ImGui::TextDisabled("Disabled while Simulate runs");
    ImGui::BeginDisabled(!avail);
    ImGui::TextDisabled("Preview only: nothing is saved or added to undo; Stop restores the scene.");
    if (clips.empty()) {
      ImGui::TextDisabled("No animation clips. Import a glTF that has animations (Assets panel).");
    } else {
      const char* cur = a.clip() >= 0 ? clips[size_t(a.clip())].label.c_str() : "(choose a clip)";
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo("##clip", cur)) {
        for (size_t i = 0; i < clips.size(); ++i)
          if (ImGui::Selectable(clips[i].label.c_str(), int(i) == a.clip())) a.select(int(i));
        ImGui::EndCombo();
      }
      const bool have = a.clip() >= 0;
      ImGui::BeginDisabled(!have);
      if (ImGui::Button(a.playing() ? "Pause" : "Play", ImVec2(60, 0))) a.play(!a.playing());
      ImGui::SameLine();
      bool lp = a.loop();
      if (ImGui::Checkbox("Loop", &lp)) a.set_loop(lp);
      ImGui::SameLine();
      float sp = a.speed();
      ImGui::SetNextItemWidth(110);
      if (ImGui::SliderFloat("Speed", &sp, -2.f, 4.f, "%.2fx")) a.set_speed(sp);
      float t = a.time();
      const float d = std::max(a.duration(), 1e-3f);
      char fmt[48];
      std::snprintf(fmt, sizeof fmt, "%%.2f / %.2f s", a.duration());
      ImGui::SetNextItemWidth(-1);
      if (ImGui::SliderFloat("##scrub", &t, 0.f, d, fmt)) {
        a.play(false);
        a.seek(t);
      }
      ImGui::EndDisabled();
    }
    ImGui::Separator();
    const uint64_t uid = doc_.primary();
    const MorphWeights* mw = uid ? doc_.world.get<MorphWeights>(doc_.find(uid)) : nullptr;
    if (!mw) {
      ImGui::TextDisabled(uid ? "The selected entity has no morph targets." : "Select a mesh with morph targets to pose its weights.");
    } else {
      ImGui::Text("Morph weights: %s", doc_.name_of(uid).c_str());
      for (uint32_t i = 0; i < mw->count && i < kMaxMorphTargets; ++i) {
        float w = mw->w[i];
        char lab[24];
        std::snprintf(lab, sizeof lab, "target %u##mw%u", i, i);
        if (ImGui::SliderFloat(lab, &w, 0.f, 1.f)) a.set_morph(uid, i, w);
        mw = doc_.world.get<MorphWeights>(doc_.find(uid));
        if (!mw) break;
      }
    }
    ImGui::EndDisabled();
    ImGui::Separator();
    if (ImGui::Button("Stop and restore", ImVec2(-1, 0))) {
      a.stop();
      log("animation preview stopped: scene restored");
    }
    if (a.active()) ImGui::TextColored(ImVec4(1.f, 0.8f, 0.2f, 1.f), "PREVIEWING: the scene is locked until Stop");
  }
  ImGui::End();
}

void EditorUi::audio_meter(const char* label, float peak_lin, float hold_db) {
  const float db = audio::gain_to_db(peak_lin);
  const float w = std::max(ImGui::GetContentRegionAvail().x - 120.f, 60.f), h = ImGui::GetFrameHeight() * 0.7f;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  auto x_of = [&](float d) { return p.x + w * std::clamp((d + 60.f) / 60.f, 0.f, 1.f); };
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), C(0.12f, 0.12f, 0.14f));
  const ImU32 col = db > -1.f ? C(0.95f, 0.25f, 0.2f) : db > -9.f ? C(0.95f, 0.8f, 0.2f) : C(0.3f, 0.85f, 0.45f);
  dl->AddRectFilled(p, ImVec2(x_of(db), p.y + h), col);
  if (hold_db > -60.f) dl->AddLine(ImVec2(x_of(hold_db), p.y), ImVec2(x_of(hold_db), p.y + h), C(1.f, 1.f, 1.f, 0.9f), 2.f);
  ImGui::Dummy(ImVec2(w, h));
  ImGui::SameLine();
  ImGui::Text("%s %s", label, db > -60.f ? (std::to_string(int(std::round(db))) + " dB").c_str() : "-inf");
}

void EditorUi::audio_panel() {
  if (!ImGui::Begin(panel_id("Audio").c_str())) { ImGui::End(); return; }
  audio::Engine& eng = audio_->engine();
  audio::Graph& g = eng.graph();
  // ---- meters and status ----
  static const char* const kNames[] = {"L ", "R ", "C ", "LFE", "Ls", "Rs", "Lb", "Rb"};
  const uint32_t ch = std::min(eng.channels(), 8u);
  for (uint32_t c = 0; c < ch; ++c) audio_meter(eng.channels() == 2 || c >= 2 ? kNames[c] : kNames[c], audio_stats_.peak[c], meter_hold_db_[c]);
  ImGui::Text("voices %u (audible %u)   CPU %.1f%%   stream underruns %llu   dropped commands %llu", audio_stats_.active_voices, audio_stats_.audible_voices,
              double(audio_stats_.cpu_load * 100.f), (unsigned long long)audio_stats_.underruns, (unsigned long long)audio_stats_.dropped_commands);
  if (ImGui::Button("Stop all sounds")) audio_->stop_all(0.05f);
  ImGui::SameLine();
  int mode = int(eng.spatial_mode());
  ImGui::BeginDisabled(eng.channels() != 2);
  ImGui::SetNextItemWidth(130.f);
  if (ImGui::Combo("Spatial", &mode, "Speakers\0Binaural (headphones)\0")) eng.set_spatial_mode(audio::SpatialMode(mode));
  ImGui::EndDisabled();
  ImGui::Separator();

  // ---- buses ----
  ImGui::TextUnformatted("Buses");
  for (int id : g.ids()) {
    const std::string name = g.name_of(id);
    audio::Node* n = g.node(id);
    const bool bus = n->type() == "gain" && (name == "master" || (name.size() > 4 && name.compare(name.size() - 4, 4, "_bus") == 0));
    if (!bus) continue;
    ImGui::PushID(id);
    float db = n->param("gain_db");
    bool mute = n->param("mute") > 0.5f;
    ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(name.c_str()).x - 150.f, 80.f));
    if (ImGui::SliderFloat(name.c_str(), &db, -60.f, 12.f, "%.1f dB")) n->set_param("gain_db", db);
    ImGui::SameLine();
    if (ImGui::Checkbox("Mute", &mute)) n->set_param("mute", mute ? 1.f : 0.f);
    ImGui::PopID();
  }
  ImGui::Separator();

  // ---- the project mixer file ----
  ImGui::Text("Mixer: %s", audio_->mixer_path().empty() ? "(default)" : audio_->mixer_path().c_str());
  if (ImGui::Button("Load...")) dialog_.open(FileDialog::Mode::Open, "Load mixer", files_.dir(), {".json"}, "", [this](const std::string& p) {
        std::string e;
        if (!audio_->load_mixer(p, &e)) error("mixer: " + e); else { log("mixer " + p); mixer_edit_.clear(); }
      });
  ImGui::SameLine();
  if (ImGui::Button("Save as...")) dialog_.open(FileDialog::Mode::Save, "Save mixer", files_.dir(), {".json"}, "mixer.json", [this](const std::string& p) {
        std::string e;
        if (!audio_->save_mixer(p, &e)) error("mixer: " + e); else log("saved mixer " + p);
      });
  ImGui::SameLine();
  if (ImGui::Button("Reset to default")) { audio_->reset_mixer(); mixer_edit_.clear(); }
  if (!audio_error_.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.35f, 1), "%s", audio_error_.c_str());

  // ---- every node and connection of the DSP graph ----
  if (ImGui::CollapsingHeader("Nodes")) {
    for (int id : g.ids()) {
      audio::Node* n = g.node(id);
      ImGui::PushID(id);
      if (ImGui::TreeNode((g.name_of(id) + "  (" + n->type() + ")").c_str())) {
        if (n->param_defs().empty()) ImGui::TextDisabled("no parameters");
        for (const audio::ParamDef& d : n->param_defs()) {
          float v = n->param(d.name);
          if (ImGui::SliderFloat(d.name, &v, d.min, d.max, "%.3f")) n->set_param(d.name, v);
        }
        ImGui::TreePop();
      }
      ImGui::PopID();
    }
  }
  if (ImGui::CollapsingHeader("Connections")) {
    int k = 0;
    for (const auto& e : g.edges()) {
      ImGui::PushID(k++);
      float gain = e.gain;
      ImGui::SetNextItemWidth(120.f);
      if (ImGui::SliderFloat("##g", &gain, 0.f, 2.f, "%.2f")) g.set_edge_gain(e.from, e.to, gain, e.side);
      ImGui::SameLine();
      ImGui::Text("%s -> %s%s", g.name_of(e.from).c_str(), g.name_of(e.to).c_str(), e.side ? "  (side-chain)" : "");
      ImGui::PopID();
    }
  }
  if (ImGui::CollapsingHeader("Mixer JSON (edit the whole graph)")) {
    if (mixer_buf_.empty()) mixer_buf_.assign(1 << 16, 0);
    if (ImGui::Button("Load current")) { mixer_edit_ = audio_->mixer_json(); std::snprintf(mixer_buf_.data(), mixer_buf_.size(), "%s", mixer_edit_.c_str()); }
    ImGui::SameLine();
    if (ImGui::Button("Apply")) {
      std::string e;
      if (audio_->apply_mixer_json(mixer_buf_.data(), &e)) { audio_error_.clear(); log("mixer applied"); }
      else audio_error_ = e;
    }
    ImGui::InputTextMultiline("##mixerjson", mixer_buf_.data(), mixer_buf_.size(), ImVec2(-1, ImGui::GetTextLineHeight() * 14));
  }
  ImGui::End();
}

void EditorUi::console_panel() {
  if (ImGui::Begin(panel_id("Console").c_str())) {
    ImGui::Text("%s   %.0f fps   %u draws (%u culled)   %zu entities   %s", backend_.c_str(), fps_, stats_.draws, stats_.culled, doc_.world.entity_count(),
                doc_.dirty() ? "unsaved changes" : "saved");
    ImGui::Separator();
    if (ImGui::BeginChild("log", ImVec2(0, 0))) {
      for (const std::string& l : log_) ImGui::TextUnformatted(l.c_str());
      if (log_scroll_) {
        ImGui::SetScrollHereY(1.f);
        log_scroll_ = false;
      }
    }
    ImGui::EndChild();
  }
  ImGui::End();
}

void EditorUi::modals() {
  if (want_unsaved_popup_) {
    ImGui::OpenPopup("Unsaved changes");
    want_unsaved_popup_ = false;
  }
  if (want_error_popup_) {
    ImGui::OpenPopup("Error");
    want_error_popup_ = false;
  }
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  if (ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::TextUnformatted("The project has unsaved changes.");
    if (ImGui::Button("Save", ImVec2(90, 0))) {
      auto act = std::move(pending_action_);
      pending_action_ = nullptr;
      ImGui::CloseCurrentPopup();
      if (doc_.project_path().empty()) {
        dialog_.open(FileDialog::Mode::Save, "Save Project", fs::current_path(), {kProjectExt}, "scene.ignis", [this, act](const std::string& p) {
          if (save_project(p) && act) act();
        });
      } else if (save_project() && act) {
        act();
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard", ImVec2(90, 0))) {
      auto act = std::move(pending_action_);
      pending_action_ = nullptr;
      ImGui::CloseCurrentPopup();
      if (act) act();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(90, 0))) {
      pending_action_ = nullptr;
      ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
  }
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  if (ImGui::BeginPopupModal("Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
    ImGui::PushTextWrapPos(520.f);
    ImGui::TextUnformatted(error_.c_str());
    ImGui::PopTextWrapPos();
    if (ImGui::Button("OK", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
  }
}

}  // namespace ignis::editor
