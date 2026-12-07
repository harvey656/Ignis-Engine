#include "file_browser.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include <imgui.h>

namespace ignis::editor {
namespace fs = std::filesystem;

static std::string lower_ext(const fs::path& p) {
  std::string e = p.extension().string();
  std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return e;
}

FileBrowser::FileBrowser(fs::path start) { set_dir(start); }

void FileBrowser::set_dir(const fs::path& p) {
  std::error_code ec;
  fs::path a = fs::absolute(p, ec);
  if (ec) a = p;
  a = a.lexically_normal();
  if (a.filename().empty() && a.has_parent_path()) a = a.parent_path();
  dir_ = a;
  dirty_ = true;
}

void FileBrowser::scan(const std::vector<std::string>& exts) {
  entries_.clear();
  scanned_exts_ = exts;
  dirty_ = false;
  std::error_code ec;
  for (fs::directory_iterator it(dir_, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name.empty() || name[0] == '.') continue;
    std::error_code e2;
    const bool is_dir = it->is_directory(e2);
    if (!is_dir && !exts.empty() && std::find(exts.begin(), exts.end(), lower_ext(it->path())) == exts.end()) continue;
    entries_.push_back({name, is_dir});
  }
  std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
    if (a.is_dir != b.is_dir) return a.is_dir;
    return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(),
                                        [](char x, char y) { return std::tolower((unsigned char)x) < std::tolower((unsigned char)y); });
  });
}

bool FileBrowser::draw(const char* id, const std::vector<std::string>& exts, std::string* activated, std::string* selected, float height) {
  if (dirty_ || exts != scanned_exts_) scan(exts);
  bool picked = false;
  ImGui::PushID(id);
  if (ImGui::Button("Up") && dir_.has_parent_path() && dir_.parent_path() != dir_) set_dir(dir_.parent_path());
  ImGui::SameLine();
  if (ImGui::Button("Refresh")) dirty_ = true;
  ImGui::SameLine();
  ImGui::TextUnformatted(dir_.string().c_str());
  if (ImGui::BeginChild("list", ImVec2(0, height), ImGuiChildFlags_Borders)) {
    fs::path go_to;
    for (const Entry& e : entries_) {
      const std::string label = (e.is_dir ? "[dir] " : "      ") + e.name;
      const bool sel = selected && !e.is_dir && *selected == e.name;
      if (ImGui::Selectable(label.c_str(), sel, ImGuiSelectableFlags_AllowDoubleClick)) {
        if (!e.is_dir && selected) *selected = e.name;
        if (ImGui::IsMouseDoubleClicked(0)) {
          if (e.is_dir) go_to = dir_ / e.name;
          else if (activated) {
            *activated = (dir_ / e.name).string();
            picked = true;
          }
        }
      }
    }
    if (!go_to.empty()) set_dir(go_to);
  }
  ImGui::EndChild();
  ImGui::PopID();
  return picked;
}

void FileDialog::open(Mode mode, const std::string& title, const fs::path& dir, std::vector<std::string> exts, const std::string& default_name,
                      std::function<void(const std::string&)> accept) {
  mode_ = mode;
  title_ = title;
  exts_ = std::move(exts);
  name_ = default_name;
  accept_ = std::move(accept);
  std::error_code ec;
  browser_.set_dir(fs::is_directory(dir, ec) ? dir : fs::current_path(ec));
  want_open_ = true;
  active_ = true;
}

void FileDialog::draw() {
  if (!active_) return;
  const std::string popup = title_ + "##filedialog";
  if (want_open_) {
    ImGui::OpenPopup(popup.c_str());
    want_open_ = false;
  }
  ImGui::SetNextWindowSize(ImVec2(620, 440), ImGuiCond_Appearing);
  ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
  bool open = true;
  if (ImGui::BeginPopupModal(popup.c_str(), &open)) {
    std::string activated, sel = name_;
    if (browser_.draw("browser", exts_, &activated, &sel, -ImGui::GetFrameHeightWithSpacing() * 2.2f)) {
      name_ = fs::path(activated).filename().string();
      sel = name_;
      if (mode_ == Mode::Open) {
        auto cb = accept_;
        active_ = false;
        ImGui::CloseCurrentPopup();
        if (cb) cb(activated);
        ImGui::EndPopup();
        return;
      }
    }
    if (sel != name_) name_ = sel;
    char buf[260];
    std::snprintf(buf, sizeof buf, "%s", name_.c_str());
    ImGui::SetNextItemWidth(-140);
    if (ImGui::InputText("##name", buf, sizeof buf)) name_ = buf;
    fs::path target = browser_.dir() / name_;
    if (mode_ == Mode::Save && !exts_.empty() && target.extension().empty()) target += exts_.front();
    std::error_code ec;
    const bool exists = fs::exists(target, ec);
    ImGui::SameLine();
    const char* ok = mode_ == Mode::Save ? "Save" : "Open";
    ImGui::BeginDisabled(name_.empty() || (mode_ == Mode::Open && !exists));
    if (ImGui::Button(ok, ImVec2(60, 0))) {
      auto cb = accept_;
      active_ = false;
      ImGui::CloseCurrentPopup();
      if (cb) cb(target.string());
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(60, 0))) {
      active_ = false;
      ImGui::CloseCurrentPopup();
    }
    if (mode_ == Mode::Save && exists) ImGui::TextColored(ImVec4(1.f, 0.75f, 0.3f, 1.f), "%s exists and will be overwritten", name_.c_str());
    ImGui::EndPopup();
  }
  if (!open) active_ = false;
}

}  // namespace ignis::editor
