// Packaging a project as a game that runs on its own.
//
//   <out>/<slug>/
//     <slug>(.exe)        ignis_run, renamed: started with no arguments it runs game/.ignisproject next to it
//     assets/fonts/       the engine's default UI fonts
//     plugins/<id>/       the engine plugins the project has on (config/plugins.json)
//     game/               the project: its files, the built script plugin, and cooked/ (every model cooked, with manifest.json)
//     .ignis-package      what made it (so packaging again may replace the folder)
//   <out>/<slug>-<platform>.zip   with `zip`
//
// Every model file of the project (.gltf .glb .fbx .obj) is cooked with its import settings (asset/asset_cache.h) and the game loads it from
// game/cooked/ through the manifest, so imports cost nothing at run time. With `strip_sources` (the default) the model files, their sidecars,
// buffers and material libraries are left out, and so are their textures unless another project file names them. Left out always: version
// control and cache folders (.git, .cache, target), the editor project file, Rust sources and Cargo files.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ignis {

struct PackageOptions {
  std::string project;         // the project's .ignisproject
  std::string out_dir;         // the package goes to <out_dir>/<slug>/
  std::string runtime_dir;     // the engine folder holding ignis_run (and assets/fonts, plugins/); "" = no runtime, the game folder only
  std::string runtime_exe = "ignis_run";   // its file name (".exe" is added on Windows)
  std::string name;            // the folder and executable name; "" = from the project's name
  bool strip_sources = true;   // leave out the model sources once cooked
  bool zip = false;            // also write <out_dir>/<slug>-<platform>.zip
  std::vector<std::string> exclude;   // more project-relative paths (files or folders) to leave out
};

struct PackageReport {
  std::string folder, zip, executable;
  size_t files = 0;            // copied into game/
  size_t models_cooked = 0;
  size_t left_out = 0;         // sources and other files not copied
  uint64_t bytes = 0;          // size of the package folder
  std::vector<std::string> warnings;
};

// progress(fraction 0..1, what is being done); may be empty. False and *error on failure (a half-written folder is left for inspection).
bool package_project(const PackageOptions& opt, PackageReport* report, std::string* error = nullptr,
                     const std::function<void(float, const std::string&)>& progress = {});

// "Beacon Hunt!" -> "beacon-hunt"
std::string package_slug(const std::string& name);
// The platform name used in archive names: "windows-x64", "linux-x64", ...
std::string package_platform();

// Writes `folder`'s files into a zip (deflated, paths relative to the folder's parent so the archive holds one top folder). Executables keep
// their Unix mode. No Zip64: files and the archive must stay under 4 GiB.
bool write_zip(const std::string& zip_path, const std::string& folder, std::string* error = nullptr);

}  // namespace ignis
