// Small ImGui file browser: an embeddable directory listing and a modal Open/Save dialog built on it.
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace ignis::editor {

class FileBrowser {
public:
  explicit FileBrowser(std::filesystem::path start = ".");
  void set_dir(const std::filesystem::path& p);
  const std::filesystem::path& dir() const { return dir_; }
  void refresh() { dirty_ = true; }
  // Draws the path bar and the listing (files whose extension is in `exts`, lower-case with the dot, are shown; empty =
  // all). Returns true when a file was double-clicked (path in *activated). *selected tracks the highlighted file.
  bool draw(const char* id, const std::vector<std::string>& exts, std::string* activated, std::string* selected, float height = 0);

private:
  struct Entry {
    std::string name;
    bool is_dir;
  };
  void scan(const std::vector<std::string>& exts);
  std::filesystem::path dir_;
  std::vector<Entry> entries_;
  std::vector<std::string> scanned_exts_;
  bool dirty_ = true;
};

class FileDialog {
public:
  enum class Mode { Open, Save };
  void open(Mode mode, const std::string& title, const std::filesystem::path& dir, std::vector<std::string> exts,
            const std::string& default_name, std::function<void(const std::string&)> accept);
  void draw();  // call every frame
  bool active() const { return active_; }

private:
  Mode mode_ = Mode::Open;
  std::string title_, name_;
  std::vector<std::string> exts_;
  std::function<void(const std::string&)> accept_;
  FileBrowser browser_;
  bool active_ = false, want_open_ = false;
};

}  // namespace ignis::editor
