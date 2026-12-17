// File > Package Project (engine/editor/package.h, docs/PACKAGING.md) and the project's model cache (asset/asset_cache.h).
#include "editor_ui.h"

#include "asset/asset_cache.h"
#include "editor_icons.h"
#include "imgui.h"
#include "scene/project_manifest.h"

#include <atomic>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace ignis::editor {

// One packaging run on its own thread: the editor keeps drawing and shows its progress.
struct PackageJob {
  std::thread thread;
  std::atomic<bool> done{false};
  mutable std::mutex mutex;
  float progress = 0.f;
  std::string step;
  bool ok = false;
  std::string error;
  PackageReport report;
  ~PackageJob() { if (thread.joinable()) thread.join(); }
};

namespace {
std::string project_manifest_in(const std::string& root) {
  if (root.empty()) return {};
  std::error_code ec;
  const fs::path p = fs::path(root) / ".ignisproject";
  return fs::exists(p, ec) ? p.string() : std::string();
}

std::string bytes_text(uint64_t b) {
  char t[64];
  if (b >= (1ull << 30)) std::snprintf(t, sizeof t, "%.2f GiB", double(b) / double(1ull << 30));
  else if (b >= (1ull << 20)) std::snprintf(t, sizeof t, "%.1f MiB", double(b) / double(1ull << 20));
  else std::snprintf(t, sizeof t, "%.0f KiB", double(b) / 1024.0);
  return t;
}
}  // namespace

bool EditorUi::package_running() const { return pkg_job_ && !pkg_job_->done; }

bool EditorUi::start_package(const PackageOptions& o) {
  if (package_running()) { log("packaging: one is already running"); return false; }
  if (pkg_job_ && pkg_job_->thread.joinable()) pkg_job_->thread.join();
  auto job = std::make_shared<PackageJob>();
  pkg_job_ = job;
  pkg_result_.clear();
  log("packaging " + o.project + " into " + o.out_dir);
  job->thread = std::thread([job, o] {
    std::string err;
    PackageReport rep;
    const bool ok = package_project(o, &rep, &err, [&](float f, const std::string& what) {
      std::lock_guard<std::mutex> l(job->mutex);
      job->progress = f;
      job->step = what;
    });
    {
      std::lock_guard<std::mutex> l(job->mutex);
      job->ok = ok;
      job->error = err;
      job->report = std::move(rep);
    }
    job->done = true;
  });
  return true;
}

void EditorUi::wait_package() {
  if (pkg_job_ && pkg_job_->thread.joinable()) pkg_job_->thread.join();
  package_update();   // reports it
}

void EditorUi::open_package_window() {
  pkg_open_ = true;
  if (!pkg_out_[0] && !ps_root_.empty()) {   // next to the project folder, not inside it
    const fs::path def = fs::path(ps_root_).parent_path() / "packages";
    std::snprintf(pkg_out_, sizeof pkg_out_, "%s", def.string().c_str());
  }
}

// Once per frame from draw(): the cache follows the project folder and the limit; a finished packaging is reported; the window is drawn.
void EditorUi::package_update() {
  if (cache_root_ != ps_root_) {
    cache_root_ = ps_root_;
    set_asset_cache_dir(ps_root_.empty() ? std::string() : (fs::path(ps_root_) / ".cache" / "cooked").string());
  }
  if (cache_limit_applied_ != settings_.asset_cache_gib) {
    cache_limit_applied_ = settings_.asset_cache_gib;
    set_asset_cache_limit(uint64_t(settings_.asset_cache_gib) << 30);
  }
  if (pkg_job_ && pkg_job_->done && pkg_result_.empty()) {
    if (pkg_job_->thread.joinable()) pkg_job_->thread.join();
    std::lock_guard<std::mutex> l(pkg_job_->mutex);
    const PackageReport& r = pkg_job_->report;
    for (const std::string& w : r.warnings) log("warning: packaging: " + w);
    if (pkg_job_->ok) {
      char b[256];
      std::snprintf(b, sizeof b, "%zu files, %zu models cooked, %zu left out, %s", r.files, r.models_cooked, r.left_out, bytes_text(r.bytes).c_str());
      pkg_result_ = "packaged " + r.folder + ": " + b;
      log(pkg_result_);
      if (!r.zip.empty()) log("zip: " + r.zip);
    } else {
      pkg_result_ = "packaging failed: " + pkg_job_->error;
      error(pkg_result_);
    }
  }
  package_window();
}

void EditorUi::package_window() {
  if (!pkg_open_) return;
  ImGui::SetNextWindowSize(ImVec2(560.f * dpi_, 0.f), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin(ICON_PACKAGE "  Package Project###PackageProject", &pkg_open_, ImGuiWindowFlags_NoDocking)) { ImGui::End(); return; }
  const std::string manifest = project_manifest_in(ps_root_);
  if (manifest.empty()) {
    ImGui::TextWrapped("Packaging needs a project folder with a .ignisproject. Open the project with ignis_editor --project, or from the launcher.");
    ImGui::End();
    return;
  }
  ProjectManifest pm;
  std::string err;
  const bool readable = load_project_manifest(manifest, &pm, &err);
  ImGui::Text("Project: %s", readable ? pm.name.c_str() : "(unreadable manifest)");
  if (!readable) ImGui::TextColored(ImVec4(1.f, 0.4f, 0.3f, 1.f), "%s", err.c_str());
  const bool busy = package_running();
  ImGui::BeginDisabled(busy);
  ImGui::SetNextItemWidth(-120.f * dpi_);
  ImGui::InputText("Output folder", pkg_out_, sizeof pkg_out_);
  ImGui::SetItemTooltip("The game goes to <output folder>/%s/", package_slug(pm.name).c_str());
  ImGui::Checkbox("Leave out model sources", &pkg_strip_);
  ImGui::SetItemTooltip("Models are cooked for the game either way. On: their source files, sidecars and textures nothing else names stay behind.");
  ImGui::Checkbox("Include the runtime", &pkg_runtime_);
  ImGui::SetItemTooltip("The executable, fonts and the engine plugins the project has on. Off: the game/ folder only.");
  ImGui::Checkbox("Also write a zip", &pkg_zip_);
  ImGui::EndDisabled();

  if (busy) {
    float f = 0.f;
    std::string step;
    {
      std::lock_guard<std::mutex> l(pkg_job_->mutex);
      f = pkg_job_->progress;
      step = pkg_job_->step;
    }
    ImGui::ProgressBar(f, ImVec2(-1.f, 0.f), step.c_str());
  } else {
    ImGui::BeginDisabled(!readable || !pkg_out_[0]);
    if (ImGui::Button(ICON_PACKAGE "  Package")) {
      PackageOptions o;
      o.project = manifest;
      o.out_dir = pkg_out_;
      o.strip_sources = pkg_strip_;
      o.zip = pkg_zip_;
      // the engine folder: the editor's own (an installed engine keeps ignis_run next to it, as does a build tree)
      if (pkg_runtime_ && !plugin_engine_dir_.empty()) o.runtime_dir = fs::path(plugin_engine_dir_).parent_path().string();
      start_package(o);
    }
    ImGui::EndDisabled();
    if (!pkg_result_.empty()) ImGui::TextWrapped("%s", pkg_result_.c_str());
  }
  ImGui::End();
}

// Preferences > Asset cache
void EditorUi::asset_cache_preferences() {
  ImGui::SeparatorText("Asset cache");
  const std::string dir = asset_cache_dir();
  if (dir.empty()) {
    ImGui::TextDisabled("No project folder: models are imported each time they load.");
  } else {
    size_t files = 0;
    const uint64_t size = asset_cache_size(&files);
    ImGui::Text("%zu cooked models, %s", files, bytes_text(size).c_str());
    ImGui::SetItemTooltip("%s", dir.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) log("asset cache: removed " + std::to_string(clear_asset_cache()) + " files");
  }
  int gib = int(settings_.asset_cache_gib);
  ImGui::SetNextItemWidth(120.f * dpi_);
  if (ImGui::InputInt("Size limit (GiB)", &gib)) {
    settings_.asset_cache_gib = uint32_t(std::clamp(gib, 0, 1024));
    settings_dirty_ = true;
  }
  ImGui::SetItemTooltip("The least recently used cooked models go first; 0 = no limit.");
}

}  // namespace ignis::editor
