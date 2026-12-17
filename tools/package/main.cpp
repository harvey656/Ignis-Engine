// ignis_package: packages a project as a game that runs on its own (docs/PACKAGING.md).
//
//   ignis_package PROJECT.ignisproject --out DIR [options]
//     --out DIR          where the package goes: DIR/<name>/ (required)
//     --name NAME        the game's folder and executable name (default: from the project's name)
//     --runtime DIR      the engine folder holding ignis_run (default: the folder of ignis_package)
//     --no-runtime       the game/ folder only (cooked models and project files), no executable
//     --keep-sources     keep the model sources next to their cooked files
//     --zip              also write DIR/<name>-<platform>.zip
//     --exclude PATH     leave out a project-relative file or folder (repeatable)
//     --quiet            no progress lines
//   Exit status: 0 packaged, 1 failed, 2 bad arguments.
#include "editor/package.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {
std::string exe_dir(const char* argv0) {
  std::error_code ec;
#ifdef _WIN32
  wchar_t buf[4096];
  const DWORD n = GetModuleFileNameW(nullptr, buf, 4096);
  if (n > 0 && n < 4096) return std::filesystem::path(buf).parent_path().string();
#else
  const auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) return p.parent_path().string();
#endif
  const auto a = std::filesystem::absolute(argv0, ec);
  return ec ? std::string() : a.parent_path().string();
}

void usage() {
  std::fprintf(stderr,
               "usage: ignis_package PROJECT.ignisproject --out DIR [--name NAME] [--runtime DIR | --no-runtime] [--keep-sources] [--zip]\n"
               "                     [--exclude PATH]... [--quiet]\n");
}
}  // namespace

int main(int argc, char** argv) {
  ignis::PackageOptions opt;
  bool quiet = false, no_runtime = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto value = [&](std::string* out) {
      if (i + 1 >= argc) { std::fprintf(stderr, "%s needs a value\n", a.c_str()); return false; }
      *out = argv[++i];
      return true;
    };
    if (a == "--out") { if (!value(&opt.out_dir)) return 2; }
    else if (a == "--name") { if (!value(&opt.name)) return 2; }
    else if (a == "--runtime") { if (!value(&opt.runtime_dir)) return 2; }
    else if (a == "--exclude") { std::string e; if (!value(&e)) return 2; opt.exclude.push_back(e); }
    else if (a == "--no-runtime") no_runtime = true;
    else if (a == "--keep-sources") opt.strip_sources = false;
    else if (a == "--zip") opt.zip = true;
    else if (a == "--quiet") quiet = true;
    else if (a == "--help" || a == "-h") { usage(); return 0; }
    else if (a == "--version") { std::printf("ignis_package %s\n", IGNIS_VERSION); return 0; }
    else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
    else if (opt.project.empty()) opt.project = a;
    else { std::fprintf(stderr, "one project at a time\n"); return 2; }
  }
  if (opt.project.empty() || opt.out_dir.empty()) { usage(); return 2; }
  if (no_runtime) opt.runtime_dir.clear();
  else if (opt.runtime_dir.empty()) opt.runtime_dir = exe_dir(argv[0]);

  ignis::PackageReport rep;
  std::string err;
  const bool ok = ignis::package_project(opt, &rep, &err, [&](float f, const std::string& what) {
    if (!quiet) std::printf("[%3d%%] %s\n", int(f * 100.0f + 0.5f), what.c_str());
  });
  for (const std::string& w : rep.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
  if (!ok) { std::fprintf(stderr, "ignis_package: %s\n", err.c_str()); return 1; }
  std::printf("packaged %s: %zu files, %zu models cooked, %zu left out, %.1f MiB\n", rep.folder.c_str(), rep.files, rep.models_cooked, rep.left_out,
              double(rep.bytes) / (1024.0 * 1024.0));
  if (!rep.executable.empty()) std::printf("run: %s\n", rep.executable.c_str());
  if (!rep.zip.empty()) std::printf("zip: %s\n", rep.zip.c_str());
  return 0;
}
