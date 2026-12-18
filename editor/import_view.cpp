// Importing in the editor (docs/IMPORTING.md): placing an import where it was dropped, files dropped on the window from the desktop, reimporting
// (by hand, or on its own when the file or its import settings change on disk), and the Import settings window that edits a model's sidecar.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <system_error>

#include <imgui.h>

#include "asset/fbx_obj.h"
#include "asset/image_formats.h"
#include "asset/import_settings.h"
#include "audio/audio_scene.h"
#include "editor_ui.h"

namespace ignis::editor {

namespace fs = std::filesystem;

namespace {
std::string lower_extension(const std::string& p) {
  std::string e = fs::path(p).extension().string();
  for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
  return e;
}
// 0 when the file is not there (a sidecar that does not exist yet is a state like any other: its appearing is a change)
int64_t mtime_of(const std::string& p) {
  std::error_code ec;
  const auto t = fs::last_write_time(p, ec);
  return ec ? 0 : int64_t(t.time_since_epoch().count());
}
}  // namespace

void EditorUi::detach_generated() {
  scatter_.detach(doc_.world, doc_.assets);
  voxel_.detach(doc_.world, doc_.assets);
  water_.detach(doc_.world, doc_.assets);
  brushes_.detach(doc_.world, doc_.assets);
  terrain_.detach(doc_.world, doc_.assets);  // generated assets sit at the end of the lists; take them away so the import's indices stay what a reload gives
  graph_tex_.detach(doc_.assets);   // (last: it may sit below the others; they were taken away already)
  doc_.mesh_names.resize(doc_.assets.meshes.size());
}

void EditorUi::import_gltf(const std::string& path, const float* at) {
  detach_generated();
  std::string err;
  Transform t;
  if (at)
    for (int i = 0; i < 3; ++i) t.position[i] = at[i] + 0.f;   // + 0: no negative zero from a ray hit
  const uint64_t root = doc_.import_gltf(path, 0, &err, at ? &t : nullptr);
  if (!root) {
    error(err);
    return;
  }
  doc_.select(root);
  doc_.update();
  if (!at) frame_selection();
  if (at) {
    char buf[128];
    std::snprintf(buf, sizeof buf, " at %.2f %.2f %.2f", at[0], at[1], at[2]);
    log("imported " + path + buf);
  } else {
    log("imported " + path);
  }
  for (const auto& w : doc_.warnings()) log("warning: " + w);
  remember_import_times();
}

bool EditorUi::reimport(size_t index) {
  if (index >= doc_.imported().size()) return false;
  detach_generated();
  std::string err, report;
  const size_t warnings_before = doc_.warnings().size();
  const bool ok = doc_.reimport(index, &err, &report);
  if (!ok) {
    error(err);
  } else {
    log(report);
    for (size_t i = warnings_before; i < doc_.warnings().size(); ++i) log("warning: " + doc_.warnings()[i]);
    ++reimports_;
    thumb_forget(doc_.imported()[index].path);
  }
  doc_.update();
  remember_import_times();
  return ok;
}

void EditorUi::remember_import_times() {
  import_times_.resize(doc_.imported().size());
  for (size_t i = 0; i < doc_.imported().size(); ++i) {
    const std::string& p = doc_.imported()[i].path;
    import_times_[i] = {mtime_of(p), mtime_of(import_settings_path(p))};
  }
}

void EditorUi::watch_imports(float dt) {
  if (!settings_.auto_reimport || doc_.simulating()) return;
  watch_clock_ += dt;
  if (watch_clock_ < 1.f) return;
  watch_clock_ = 0.f;
  if (import_times_.size() != doc_.imported().size()) {   // a project was opened, or imports came from elsewhere: start from what is there now
    remember_import_times();
    return;
  }
  for (size_t i = 0; i < doc_.imported().size(); ++i) {
    const std::string& p = doc_.imported()[i].path;
    const std::pair<int64_t, int64_t> now{mtime_of(p), mtime_of(import_settings_path(p))};
    if (now == import_times_[i]) continue;
    if (now.first == 0) {   // the file went away (or is being rewritten): keep what is loaded, look again later
      continue;
    }
    log("changed on disk: " + fs::path(p).filename().string());
    reimport(i);
  }
}

// ---- files dropped on the window -----------------------------------------------------------------------------------------------------------

void EditorUi::drop_file(const std::string& path, float x, float y, bool has_point) {
  drops_.push_back({path, x, y, has_point});
}

void EditorUi::handle_drops(const ViewSpec& v) {
  if (drops_.empty()) return;
  std::vector<Drop> todo;
  todo.swap(drops_);
  for (const Drop& d : todo) {
    const std::string ext = lower_extension(d.path);
    std::error_code ec;
    if (!fs::is_regular_file(d.path, ec)) {
      error("dropped " + d.path + ": not a file");
      continue;
    }
    // where on the scene it was dropped: a surface under the pointer, else in front of the camera
    float at[3];
    const ImVec2 m(d.x, d.y);
    const bool in_view = d.has_point && m.x >= vp_origin_.x && m.y >= vp_origin_.y && m.x < vp_origin_.x + vp_size_.x && m.y < vp_origin_.y + vp_size_.y;
    if (!(in_view && surface_hit(v, m, at, nullptr, false))) spawn_point(at);
    if (is_model_file(d.path)) {
      import_gltf(d.path, at);
    } else if (ext == ".prefab") {
      std::copy(at, at + 3, place_pos_);
      place_at_ = true;
      instantiate_prefab(d.path);
      place_at_ = false;
    } else if (is_environment_file(d.path)) {   // .hdr / .exr / float .dds / .ktx2 light the scene (an 8-bit DDS / KTX2 says why it cannot)
      std::string err;
      if (doc_.set_environment_map(d.path, &err)) log("environment " + d.path);
      else error(err);
    } else if (ext == ".ignis") {
      const std::string p = d.path;
      guard_unsaved([this, p] { open_project(p); });
    } else if (AudioPreview::is_audio_file(d.path) && ext != ".sound") {   // a clip: a playing sound source where it landed
      drop_audio_source(d.path, at);
    } else {
      cb_activate(d.path);   // whatever double-clicking it in the content browser does (sounds, effects, UI files)
    }
    ++drops_done_;
  }
}

void EditorUi::drop_audio_source(const std::string& path, const float at[3]) {
  // keep the project portable: a path under the working folder is stored relative to it
  std::error_code ec;
  const fs::path rel = fs::path(path).lexically_relative(fs::current_path(ec));
  std::string sound = (!ec && !rel.empty() && *rel.begin() != "..") ? rel.generic_string() : fs::path(path).generic_string();
  audio::AudioSource as{};
  if (sound.size() >= sizeof as.sound) {
    error("dropped " + path + ": path too long for an audio source (" + std::to_string(sizeof as.sound - 1) + " characters at most)");
    return;
  }
  std::snprintf(as.sound, sizeof as.sound, "%s", sound.c_str());
  as.play_on_start = 1;
  Transform t;
  std::copy(at, at + 3, t.position);
  doc_.begin_edit("Add audio source");
  const uint64_t u = doc_.create_entity(fs::path(path).stem().string(), 0, &t);
  doc_.add_component(u, doc_.audio.source);
  doc_.set_component(u, doc_.audio.source, &as);
  doc_.end_edit();
  doc_.select(u);
  log("audio source " + sound);
}

// ---- the Import settings window ------------------------------------------------------------------------------------------------------------

void EditorUi::open_import_settings(const std::string& path) {
  import_settings_path_ = path;
  std::string err;
  import_settings_edit_ = ImportSettings{};
  if (!load_import_settings(path, &import_settings_edit_, &err) && !err.empty()) log("warning: " + err);
  import_settings_open_ = true;
}

bool EditorUi::apply_import_settings_edit() {
  std::string err;
  if (import_settings_edit_.is_default()) {   // nothing to keep: no sidecar
    std::error_code ec;
    fs::remove(import_settings_path(import_settings_path_), ec);
  } else if (!save_import_settings(import_settings_path_, import_settings_edit_, &err)) {
    error(err);
    return false;
  }
  log("import settings saved for " + fs::path(import_settings_path_).filename().string());
  const int idx = doc_.find_import(import_settings_path_);
  if (idx < 0) return true;   // not in the scene yet: the next import uses them
  return reimport(size_t(idx));
}

void EditorUi::import_settings_window() {
  if (!import_settings_open_) return;
  ImGui::SetNextWindowSize(ImVec2(380, 0), ImGuiCond_FirstUseEver);
  const std::string title = "Import settings: " + fs::path(import_settings_path_).filename().string() + "###ImportSettings";
  if (!ImGui::Begin(title.c_str(), &import_settings_open_)) {
    ImGui::End();
    return;
  }
  ImportSettings& s = import_settings_edit_;
  ImGui::TextDisabled("Saved next to the file as %s", fs::path(import_settings_path(import_settings_path_)).filename().string().c_str());
  ImGui::SeparatorText("Geometry");
  ImGui::DragFloat("Scale", &s.scale, 0.001f, 0.0001f, 10000.f, "%.4g", ImGuiSliderFlags_Logarithmic);
  ImGui::SameLine();
  if (ImGui::SmallButton("cm")) s.scale = 0.01f;
  ImGui::SameLine();
  if (ImGui::SmallButton("in")) s.scale = 0.0254f;
  ImGui::SameLine();
  if (ImGui::SmallButton("1")) s.scale = 1.f;
  int up = int(s.up_axis);
  if (ImGui::Combo("Up axis", &up, "Y up (glTF)\0Z up\0")) s.up_axis = ImportSettings::Up(up);
  int nm = int(s.normals);
  if (ImGui::Combo("Normals", &nm, "From the file\0Smooth (recompute)\0Flat (recompute)\0")) s.normals = ImportSettings::Normals(nm);
  ImGui::Checkbox("Flip V", &s.flip_v);
  ImGui::SeparatorText("Collision");
  int col = int(s.collision);
  if (ImGui::Combo("Collider", &col, "None\0Box (bounds)\0Convex hull\0Convex decomposition\0Triangle mesh (static)\0")) s.collision = ImportSettings::Collision(col);
  ImGui::SetItemTooltip("A MeshCollider on every unskinned mesh node of new imports; built when the simulation starts");
  if (s.collision == ImportSettings::Collision::Decomposed) {
    int hulls = int(s.collision_hulls);
    if (ImGui::SliderInt("Max convex parts", &hulls, 1, 32)) s.collision_hulls = uint32_t(hulls);
  }
  ImGui::SeparatorText("Lightmap UVs");
  ImGui::Checkbox("Generate (TEXCOORD_1)", &s.lightmap_uvs);
  ImGui::SetItemTooltip("Non-overlapping second UV set for baked lighting; replaces the file's own. No baker uses it yet");
  ImGui::BeginDisabled(!s.lightmap_uvs);
  static const uint32_t kRes[] = {64, 128, 256, 512, 1024, 2048};
  int ri = 2;
  for (int i = 0; i < 6; ++i) if (kRes[i] == s.lightmap_resolution) ri = i;
  if (ImGui::Combo("Lightmap size", &ri, "64\0" "128\0" "256\0" "512\0" "1024\0" "2048\0")) s.lightmap_resolution = kRes[ri];
  ImGui::SetItemTooltip("Charts keep 2 texels apart at this size");
  ImGui::EndDisabled();
  ImGui::SeparatorText("Levels of detail");
  int lods = int(s.lods);
  if (ImGui::SliderInt("LODs", &lods, 0, 8, lods == 0 ? "off" : "%d")) s.lods = uint32_t(lods);
  ImGui::BeginDisabled(s.lods == 0);
  ImGui::SliderFloat("Triangles kept per level", &s.lod_reduction, 0.05f, 0.95f, "%.2f");
  ImGui::SliderFloat("LOD 1 below screen size", &s.lod_screen_size, 0.02f, 2.f, "%.2f", ImGuiSliderFlags_Logarithmic);
  ImGui::SetItemTooltip("Bounding-sphere diameter over the viewport height; every further level halves it");
  ImGui::EndDisabled();
  ImGui::SeparatorText("Textures");
  ImGui::BeginDisabled(!s.materials);
  int tc = int(s.texture_compression);
  if (ImGui::Combo("Compression", &tc, "None (RGBA8)\0Fast (BC1 / BC3)\0High quality (BC7)\0")) s.texture_compression = ImportSettings::Compression(tc);
  ImGui::SetItemTooltip("Normal maps become BC5 and occlusion BC4 either way; sizes that are not a multiple of 4 stay RGBA8");
  static const uint32_t kMax[] = {0, 256, 512, 1024, 2048, 4096};
  int mi = 0;
  for (int i = 0; i < 6; ++i) if (kMax[i] == s.max_texture_size) mi = i;
  if (ImGui::Combo("Max size", &mi, "No limit\0" "256\0" "512\0" "1024\0" "2048\0" "4096\0")) s.max_texture_size = kMax[mi];
  ImGui::SetItemTooltip("Larger textures drop their top mip levels until they fit");
  ImGui::Checkbox("Renormalise normal-map mips", &s.normal_renormalize);
  ImGui::EndDisabled();
  ImGui::SeparatorText("Content");
  ImGui::Checkbox("Materials and textures", &s.materials);
  ImGui::Checkbox("Animations", &s.animations);
  ImGui::Checkbox("Cameras and lights", &s.cameras_lights);
  ImGui::Separator();
  const int idx = doc_.find_import(import_settings_path_);
  if (ImGui::Button(idx >= 0 ? "Apply and reimport" : "Apply")) apply_import_settings_edit();
  ImGui::SameLine();
  if (ImGui::Button("Defaults")) s = ImportSettings{};
  ImGui::SameLine();
  if (ImGui::Button("Revert")) open_import_settings(import_settings_path_);
  if (idx >= 0) {
    const auto& r = doc_.imported()[size_t(idx)];
    size_t lod_levels = 0, tex_bytes = 0, compressed = 0;
    for (uint32_t i = 0; i < r.meshes && r.mesh_base + i < doc_.assets.meshes.size(); ++i) lod_levels += doc_.assets.meshes[r.mesh_base + i].lods.size();
    for (uint32_t i = 0; i < r.textures && r.texture_base + i < doc_.assets.textures.size(); ++i) {
      const TextureData& t = doc_.assets.textures[r.texture_base + i];
      for (const auto& m : t.mips) tex_bytes += m.size();
      compressed += is_block_compressed(t.format) ? 1 : 0;
    }
    ImGui::TextDisabled("In the scene: %u meshes, %u materials, %u textures, %zu LOD levels", r.meshes, r.materials, r.textures, lod_levels);
    ImGui::TextDisabled("Texture memory %.2f MB, %zu block-compressed", double(tex_bytes) / (1024.0 * 1024.0), compressed);
  }
  ImGui::End();
}

}  // namespace ignis::editor
