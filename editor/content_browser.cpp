// The Assets panel as a content browser (docs/EDITOR.md#content-browser): a folder tree on the left, a breadcrumb, a search box and type
// filters on top, and a grid of tiles. Double-click opens a file the way its type wants (import a model, open a scene, audition a sound,
// edit an effect or a UI screen, place a prefab); models and prefabs can be dragged into the viewport.
#include "editor_ui.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <system_error>

#include "asset/fbx_obj.h"
#include "editor_icons.h"
#include "theme.h"

namespace fs = std::filesystem;

namespace ignis::editor {

namespace {
std::string lower_ext(const fs::path& p) {
  std::string e = p.extension().string();
  for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
  return e;
}

struct Kind {
  const char* label;
  const char* icon;
  std::initializer_list<const char*> exts;
};
// Filter chips, in order; index 0 = everything.
const Kind kKinds[] = {
    {"All", ICON_LAYOUT_GRID, {}},
    {"Scenes", ICON_MAP, {".ignis", ".ignisproject"}},
    {"Models", ICON_BOX, {".gltf", ".glb", ".fbx", ".obj"}},
    {"Prefabs", ICON_PUZZLE, {".prefab"}},
    {"Audio", ICON_MUSIC, {".wav", ".ogg", ".flac", ".mp3", ".sound"}},
    {"Effects", ICON_SPARKLES, {".vfx"}},
    {"UI", ICON_LAYOUT_TEMPLATE, {".ui"}},
    {"Images", ICON_IMAGE, {".png", ".jpg", ".jpeg", ".tga", ".bmp", ".gif", ".psd", ".hdr", ".exr", ".dds", ".ktx2"}},
    {"AI", ICON_WORKFLOW, {".ignisai"}},
    {"Scripts", ICON_CODE_XML, {".so", ".dll", ".dylib", ".rs", ".c", ".h", ".cpp"}},
};
constexpr int kKindCount = int(sizeof kKinds / sizeof kKinds[0]);

int kind_of(const std::string& ext) {
  for (int k = 1; k < kKindCount; ++k)
    for (const char* e : kKinds[k].exts)
      if (ext == e) return k;
  return -1;
}

bool icontains(const std::string& hay, const char* needle) {
  if (!*needle) return true;
  std::string h = hay, n = needle;
  for (char& c : h) c = char(std::tolower(static_cast<unsigned char>(c)));
  for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
  return h.find(n) != std::string::npos;
}

// Two lines at most, cut with an ellipsis, centred in `w`.
void tile_label(ImDrawList* dl, ImVec2 p, float w, const std::string& name, ImU32 col) {
  const float lh = ImGui::GetTextLineHeight();
  std::string lines[2];
  size_t at = 0;
  for (int l = 0; l < 2 && at < name.size(); ++l) {
    size_t n = 0;
    while (at + n < name.size() && ImGui::CalcTextSize(name.c_str() + at, name.c_str() + at + n + 1).x <= w) ++n;
    if (n == 0) n = 1;
    if (l == 0 && at + n < name.size()) {   // break after a separator in the second half of the line rather than mid-word
      for (size_t k = n; k > n / 2; --k) {
        const char c = name[at + k - 1];
        if (c == '_' || c == '-' || c == '.' || c == ' ') { n = k; break; }
      }
    }
    lines[l] = name.substr(at, n);
    at += n;
  }
  if (at < name.size()) {
    std::string& last = lines[1];
    while (!last.empty() && ImGui::CalcTextSize((last + "...").c_str()).x > w) last.pop_back();
    last += "...";
  }
  for (int l = 0; l < 2; ++l) {
    if (lines[l].empty()) break;
    const float tw = ImGui::CalcTextSize(lines[l].c_str()).x;
    dl->AddText(ImVec2(std::floor(p.x + (w - tw) * 0.5f), p.y + lh * float(l)), col, lines[l].c_str());
  }
}
}  // namespace

void EditorUi::cb_scan(const fs::path& dir) {
  cb_entries_.clear();
  cb_scanned_ = dir;
  cb_scan_age_ = 0.f;
  std::error_code ec;
  for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path& p = it->path();
    const std::string name = p.filename().string();
    if (name.empty() || name[0] == '.') continue;
    CbEntry e;
    e.path = p.string();
    e.name = name;
    std::error_code ec2;
    e.dir = it->is_directory(ec2);
    e.kind = e.dir ? 0 : kind_of(lower_ext(p));
    cb_entries_.push_back(std::move(e));
  }
  std::sort(cb_entries_.begin(), cb_entries_.end(), [](const CbEntry& a, const CbEntry& b) {
    if (a.dir != b.dir) return a.dir;
    return a.name < b.name;
  });
}

void EditorUi::cb_activate(const std::string& path) {
  const std::string ext = lower_ext(path);
  if (ext == ".ignis") guard_unsaved([this, path] { open_project(path); });
  else if (is_model_file(path)) import_gltf(path);
  else if (AudioPreview::is_audio_file(path)) { std::string e; if (!audio_->audition(path, &e)) error("audio: " + e); }
  else if (ext == ".prefab") instantiate_prefab(path);
  else if (ext == ".vfx") { load_effect_file(path); focus_panel("Particles"); }
  else if (ext == ".ui") { open_ui_file(path); focus_panel("UI Designer"); }
  else log("no action for " + fs::path(path).filename().string());
}

void EditorUi::cb_tree(const fs::path& dir, int depth) {
  if (depth > 12) return;
  std::vector<fs::path> subs;
  std::error_code ec;
  for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code ec2;
    const std::string n = it->path().filename().string();
    if (!n.empty() && n[0] != '.' && it->is_directory(ec2)) subs.push_back(it->path());
  }
  std::sort(subs.begin(), subs.end());
  for (const fs::path& s : subs) {
    const bool current = s == files_.dir();
    ImGuiTreeNodeFlags f = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth | (current ? ImGuiTreeNodeFlags_Selected : 0);
    // keep the branch down to the open folder expanded
    const std::string cur = files_.dir().string(), sp = s.string();
    if (cur.size() > sp.size() && cur.compare(0, sp.size(), sp) == 0 && (cur[sp.size()] == '/' || cur[sp.size()] == '\\')) ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);
    const bool open = ImGui::TreeNodeEx(sp.c_str(), f, "%s  %s", ICON_FOLDER, s.filename().string().c_str());
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) files_.set_dir(s);
    if (open) {
      cb_tree(s, depth + 1);
      ImGui::TreePop();
    }
  }
}

void EditorUi::assets_panel() {
  if (!ImGui::Begin(panel_id("Assets").c_str())) { ImGui::End(); return; }
  const ImGuiStyle& st = ImGui::GetStyle();
  const fs::path root = !doc_.project_path().empty() ? fs::absolute(fs::path(doc_.project_path())).parent_path() : !cb_root_.empty() ? cb_root_ : fs::current_path();
  const fs::path dir = files_.dir();
  cb_scan_age_ += ImGui::GetIO().DeltaTime;
  if (cb_scanned_ != dir || cb_scan_age_ > 3.f) cb_scan(dir);   // a cheap re-scan every few seconds picks up files written outside

  // ---- top bar: up, breadcrumb, search, size ----
  ImGui::BeginDisabled(!dir.has_parent_path() || dir.parent_path() == dir);
  if (theme::icon_button(ICON_CHEVRON_UP, "Up one folder")) files_.set_dir(dir.parent_path());
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (theme::icon_button(ICON_REFRESH_CW, "Refresh")) cb_scan(dir);
  ImGui::SameLine();
  {  // breadcrumb: the last few folders, each clickable
    std::vector<fs::path> parts;
    for (fs::path p = dir; !p.empty(); p = p.parent_path()) {
      parts.push_back(p);
      if (p == p.parent_path() || parts.size() >= 5) break;
    }
    const float search_w = std::min(220.f, ImGui::GetContentRegionAvail().x * 0.3f);
    const float limit = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - search_w - 140.f;
    for (size_t i = parts.size(); i-- > 0;) {
      std::string n = parts[i].filename().string();
      if (n.empty()) n = parts[i].string();
      if (ImGui::GetCursorScreenPos().x + ImGui::CalcTextSize(n.c_str()).x > limit) { ImGui::TextDisabled("..."); ImGui::SameLine(); break; }
      ImGui::PushID(int(i));
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
      if (ImGui::Button(n.c_str())) files_.set_dir(parts[i]);
      ImGui::PopStyleColor();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", parts[i].string().c_str());
      ImGui::PopID();
      ImGui::SameLine(0, 0);
      if (i) { ImGui::TextDisabled("%s", ICON_CHEVRON_RIGHT); ImGui::SameLine(0, 0); }
    }
    ImGui::SameLine();
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorScreenPos(ImVec2(right - search_w - 120.f - st.ItemSpacing.x, ImGui::GetCursorScreenPos().y));
    ImGui::SetNextItemWidth(search_w);
    ImGui::InputTextWithHint("##cb_search", ICON_SEARCH "  Search this folder", cb_search_, sizeof cb_search_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.f);
    ImGui::SliderFloat("##cb_size", &cb_tile_, 56.f, 160.f, ICON_LAYOUT_GRID " %.0f");
  }
  // ---- filter chips ----
  for (int k = 0; k < kKindCount; ++k) {
    if (k) ImGui::SameLine(0, 4);
    const bool on = cb_kind_ == k;
    ImGui::PushStyleColor(ImGuiCol_Button, on ? theme::accent(0.3f) : theme::frame_bg());
    ImGui::PushStyleColor(ImGuiCol_Text, on ? theme::accent() : theme::text_dim());
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.f);
    char b[64];
    std::snprintf(b, sizeof b, "%s %s", kKinds[k].icon, kKinds[k].label);
    if (ImGui::SmallButton(b)) cb_kind_ = k;
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
  }

  // ---- folder tree | tiles ----
  const float tree_w = std::clamp(ImGui::GetContentRegionAvail().x * 0.22f, 160.f, 280.f);
  const float bottom_h = (!files_selected_.empty() && AudioPreview::is_audio_file(files_selected_)) ? ImGui::GetFrameHeightWithSpacing() : 0.f;
  if (ImGui::BeginChild("cb_tree", ImVec2(tree_w, -bottom_h), ImGuiChildFlags_ResizeX)) {
    const std::string rname = root.filename().empty() ? root.string() : root.filename().string();
    ImGui::SetNextItemOpen(true, ImGuiCond_Appearing);
    const bool open = ImGui::TreeNodeEx("##root", ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanFullWidth | (dir == root ? ImGuiTreeNodeFlags_Selected : 0), "%s  %s",
                                        ICON_HARD_DRIVE, rname.c_str());
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) files_.set_dir(root);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ImGui::SetTooltip("%s", root.string().c_str());
    if (open) {
      cb_tree(root, 0);
      ImGui::TreePop();
    }
  }
  ImGui::EndChild();
  ImGui::SameLine();
  if (ImGui::BeginChild("cb_tiles", ImVec2(0, -bottom_h))) {
    const float tile = std::round(cb_tile_), lh = ImGui::GetTextLineHeight();
    const float cell_w = tile + 12.f, cell_h = tile + lh * 2.f + 14.f;
    const int cols = std::max(1, int((ImGui::GetContentRegionAvail().x + 4.f) / (cell_w + 4.f)));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    int i = 0, shown = 0;
    for (const CbEntry& e : cb_entries_) {
      if (!e.dir && cb_kind_ != 0 && e.kind != cb_kind_) continue;
      if (!icontains(e.name, cb_search_)) continue;
      ++shown;
      if (i % cols) ImGui::SameLine(0, 4.f);
      ++i;
      ImGui::PushID(e.path.c_str());
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const bool selected = files_selected_ == e.path;
      if (ImGui::InvisibleButton("##tile", ImVec2(cell_w, cell_h))) files_selected_ = e.path;
      const bool hovered = ImGui::IsItemHovered();
      if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        if (e.dir) files_.set_dir(e.path);
        else cb_activate(e.path);
      }
      if (hovered) ImGui::SetItemTooltip("%s", e.name.c_str());
      if (!e.dir && (e.kind == 2 || e.kind == 3) && ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(e.kind == 2 ? "ASSET_GLTF" : "ASSET_PREFAB", e.path.c_str(), e.path.size() + 1);
        ImGui::Text("%s  %s", kKinds[e.kind].icon, e.name.c_str());
        ImGui::EndDragDropSource();
      }
      if (ImGui::BeginPopupContextItem("tile_ctx")) {
        if (ImGui::MenuItem(e.dir ? "Open folder" : "Open")) { if (e.dir) files_.set_dir(e.path); else cb_activate(e.path); }
        if (ImGui::MenuItem("Copy path")) ImGui::SetClipboardText(e.path.c_str());
        if (!e.dir && e.kind == 2) {   // models: how they are imported
          ImGui::Separator();
          const int idx = doc_.find_import(e.path);
          if (ImGui::MenuItem("Reimport", nullptr, false, idx >= 0)) reimport(size_t(idx));
          if (ImGui::MenuItem("Import settings...")) open_import_settings(e.path);
        }
        ImGui::EndPopup();
      }
      // tile
      if (selected || hovered) dl->AddRectFilled(p, ImVec2(p.x + cell_w, p.y + cell_h), selected ? theme::accent(0.22f) : theme::col(1, 1, 1, 0.05f), 5.f);
      const ImVec2 t0(p.x + 6.f, p.y + 6.f), t1(t0.x + tile, t0.y + tile);
      ImTextureRef thumb;
      if (!e.dir && thumbnail(e.path, &thumb)) {
        dl->AddRectFilled(t0, t1, theme::frame_bg(), 4.f);
        dl->AddImageRounded(thumb, t0, t1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 4.f);
      } else {
        dl->AddRectFilled(t0, t1, e.dir ? theme::col(0.13f, 0.145f, 0.17f) : theme::frame_bg(), 4.f);
        const char* icon = e.dir ? ICON_FOLDER : e.kind > 0 ? kKinds[e.kind].icon : ICON_FILE;
        const float isz = tile * 0.42f;
        const ImVec2 is = ImGui::GetFont()->CalcTextSizeA(isz, 1e9f, 0.f, icon);
        const ImU32 ic = e.dir ? theme::accent(0.9f) : e.kind > 0 ? theme::text() : theme::text_dim();
        dl->AddText(nullptr, isz, ImVec2(std::floor(t0.x + (tile - is.x) * 0.5f), std::floor(t0.y + (tile - is.y) * 0.5f)), ic, icon);
      }
      if (!e.dir && e.kind > 0) {   // a type stripe under the picture
        dl->AddRectFilled(ImVec2(t0.x, t1.y - 3.f), ImVec2(t1.x, t1.y), e.kind == 2 ? theme::col(0.25f, 0.6f, 0.95f) : e.kind == 1 ? theme::accent() :
                                                                        e.kind == 4 ? theme::col(0.3f, 0.8f, 0.5f) : e.kind == 5 ? theme::col(0.95f, 0.45f, 0.75f) : theme::col(0.6f, 0.6f, 0.7f));
      }
      tile_label(dl, ImVec2(p.x + 4.f, t1.y + 4.f), cell_w - 8.f, e.name, theme::text());
      ImGui::PopID();
    }
    if (!shown) ImGui::TextDisabled(cb_search_[0] || cb_kind_ ? "Nothing here matches." : "This folder is empty.");
  }
  ImGui::EndChild();

  // ---- audition bar for a selected sound ----
  if (bottom_h > 0.f) {
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s  %s", ICON_MUSIC, fs::path(files_selected_).filename().string().c_str());
    ImGui::SameLine();
    const bool playing = audio_->auditioning() && audio_->audition_path() == files_selected_;
    if (theme::icon_button(playing ? ICON_ROTATE_CCW : ICON_PLAY, playing ? "Restart" : "Play")) {
      std::string e;
      if (!audio_->audition(files_selected_, &e)) error("audio: " + e);
    }
    ImGui::SameLine();
    if (theme::icon_button(ICON_SQUARE, "Stop")) audio_->stop_audition();
    ImGui::SameLine();
    if (audition_info_.empty() || audition_info_.rfind(files_selected_, 0) != 0) {
      const ClipInfo ci = AudioPreview::describe(files_selected_);
      char b[256];
      if (ci.ok) std::snprintf(b, sizeof b, "%s|%.2f s, %s, %u Hz%s", files_selected_.c_str(), ci.seconds, ci.channels == 1 ? "mono" : ci.channels == 2 ? "stereo" : "multichannel",
                               ci.sample_rate, ci.is_sound ? (", " + std::to_string(ci.variations) + " variation(s)").c_str() : "");
      else std::snprintf(b, sizeof b, "%s|%s", files_selected_.c_str(), ci.error.c_str());
      audition_info_ = b;
    }
    ImGui::TextDisabled("%s", audition_info_.substr(audition_info_.find('|') + 1).c_str());
  }
  ImGui::End();
}

}  // namespace ignis::editor
