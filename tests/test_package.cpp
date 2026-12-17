// Packaging a project (editor/package.h): what is copied, cooked, left out and refused, and the zip. With an argument, leaves a package of the
// crate project in that folder for the run test (ignis_run on the packaged game).
#include "asset/asset_cache.h"
#include "asset/import_settings.h"
#include "editor/package.h"

#include <miniz.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

namespace fs = std::filesystem;
using namespace ignis;

static int g_fail = 0;
#define CHECK(c)                                                       \
  do {                                                                 \
    if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } \
  } while (0)

static void write(const fs::path& p, const std::string& text) {
  fs::create_directories(p.parent_path());
  std::ofstream(p, std::ios::binary) << text;
}
static std::string read(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// a small project: a crate model (OBJ + MTL + two textures + sidecar), a scene naming one of the textures, a script crate, an editor project and
// folders that must not travel
static fs::path make_project(const fs::path& dir) {
  fs::remove_all(dir);
  const fs::path src = fs::path(IGNIS_SAMPLE_ASSETS) / "import";
  fs::create_directories(dir / "assets");
  for (const char* f : {"crate_bc.obj", "crate_bc.mtl", "crate_bc.obj.import.json", "crate_wood.png", "crate_normal.png"})
    fs::copy_file(src / f, dir / "assets" / f);
  write(dir / ".ignisproject", "{ \"format\": \"ignis-project\", \"version\": 1, \"name\": \"Crate Test!\", \"engine\": \"" IGNIS_VERSION "\", "
                                "\"script\": \"target/release/{lib:crate_game}\" }\n");
  write(dir / "data/decals.json", "{ \"note\": \"the decal uses crate_wood.png\" }\n");
  write(dir / "project.ignis", "{}\n");
  write(dir / "src/lib.rs", "// fn main\n");
  write(dir / "Cargo.toml", "[package]\n");
  write(dir / "Cargo.lock", "\n");
  write(dir / "target/debug/junk.o", "junk");
  write(dir / ".git/HEAD", "ref\n");
  write(dir / ".cache/cooked/old.icm", "old");
  write(dir / "notes/todo.txt", "nothing\n");
  write(dir / "secret/key.txt", "no\n");
  return dir;
}

int main(int argc, char** argv) {
  // canonical: Windows runners name the temp folder with 8.3 short names (RUNNER~1), which the packager expands
  const fs::path tmp = fs::canonical(fs::temp_directory_path()) / ("ignis_package_test_" + std::to_string(std::rand()));
  fs::remove_all(tmp);
  const fs::path proj = make_project(tmp / "proj");

  CHECK(package_slug("Crate Test!") == "crate-test");
  CHECK(package_slug("  --  ") == "game");
  CHECK(package_slug("Ünïcode Game 2") == "n-code-game-2");

  // --- no runtime: the game folder alone
  {
    PackageOptions o;
    o.project = (proj / ".ignisproject").string();
    o.out_dir = (tmp / "out").string();
    o.exclude = {"secret"};
    PackageReport rep;
    std::string err;
    int steps = 0;
    const bool ok = package_project(o, &rep, &err, [&](float, const std::string&) { ++steps; });
    if (!ok) std::printf("package: %s\n", err.c_str());
    CHECK(ok);
    CHECK(steps > 3);
    const fs::path pkg = tmp / "out" / "crate-test";
    const fs::path game = pkg / "game";
    CHECK(fs::equivalent(rep.folder, pkg));   // the same folder (Windows may spell a path differently)
    CHECK(rep.models_cooked == 1);
    CHECK(rep.executable.empty());
    CHECK(fs::exists(pkg / ".ignis-package"));
    CHECK(fs::exists(game / ".ignisproject"));
    CHECK(fs::exists(game / "data/decals.json"));
    CHECK(fs::exists(game / "notes/todo.txt"));
    CHECK(fs::exists(game / "cooked/manifest.json"));
    // left out
    for (const char* f : {"assets/crate_bc.obj", "assets/crate_bc.mtl", "assets/crate_bc.obj.import.json", "assets/crate_normal.png", "project.ignis",
                          "src/lib.rs", "Cargo.toml", "Cargo.lock", "target", ".git", ".cache", "secret"})
      if (fs::exists(game / f)) { std::printf("not left out: %s\n", f); ++g_fail; }
    // named by the scene: kept
    CHECK(fs::exists(game / "assets/crate_wood.png"));
    // the script library is not built: a warning
    bool warned = false;
    for (const std::string& w : rep.warnings) warned |= w.find("crate_game") != std::string::npos;
    CHECK(warned);

    // the manifest loads the model with no source
    std::string merr;
    CHECK(set_cooked_manifest((game / "cooked/manifest.json").string(), game.string(), &merr));
    const std::string cooked = manifest_cooked_file((game / "assets/crate_bc.obj").string());
    CHECK(!cooked.empty());
    CookedModel m;
    CHECK(read_cooked_model_file(cooked, &m, &merr));
    CHECK(m.dependencies.empty());                       // no paths of the packaging machine
    CHECK(m.settings_json.find("\"high\"") != std::string::npos);   // the sidecar's settings were used
    CHECK(m.asset.prepared_textures.size() == 2);
    reset_asset_cache_stats();
    ImportSettings s;
    const gltf::Asset a = load_model_cached((game / "assets/crate_bc.obj").string(), s);
    CHECK(!a.meshes.empty());
    CHECK(asset_cache_stats().manifest_hits == 1);
    set_cooked_manifest("");
    CHECK(read(game / "cooked/manifest.json").find(IGNIS_VERSION) != std::string::npos);

    // packaging again replaces it
    write(pkg / "stale.txt", "x");
    CHECK(package_project(o, &rep, &err));
    CHECK(!fs::exists(pkg / "stale.txt"));
  }

  // --- keep sources
  {
    PackageOptions o;
    o.project = (proj / ".ignisproject").string();
    o.out_dir = (tmp / "keep").string();
    o.strip_sources = false;
    PackageReport rep;
    std::string err;
    CHECK(package_project(o, &rep, &err));
    const fs::path game = tmp / "keep/crate-test/game";
    for (const char* f : {"assets/crate_bc.obj", "assets/crate_bc.mtl", "assets/crate_bc.obj.import.json", "assets/crate_normal.png"})
      CHECK(fs::exists(game / f));
    CHECK(!fs::exists(game / "src/lib.rs"));
  }

  // --- refused: a folder that is not a package, an output that holds the project, no manifest
  {
    write(tmp / "busy/crate-test/mine.txt", "user data");
    PackageOptions o;
    o.project = (proj / ".ignisproject").string();
    o.out_dir = (tmp / "busy").string();
    std::string err;
    CHECK(!package_project(o, nullptr, &err));
    CHECK(fs::exists(tmp / "busy/crate-test/mine.txt"));
    o.out_dir = tmp.string();
    o.name = "proj";
    CHECK(!package_project(o, nullptr, &err));
    CHECK(fs::exists(proj / "assets/crate_bc.obj"));
    o.project = (tmp / "nothing/.ignisproject").string();
    CHECK(!package_project(o, nullptr, &err));
  }

  // --- the output folder inside the project, with a runtime and a zip
  {
    const fs::path rt = tmp / "runtime";
    write(rt / "ignis_run", "#!/bin/sh\necho runtime\n");
    write(rt / "ignis_run.exe", "MZ");
    write(rt / "assets/fonts/DejaVuSans.ttf", "font");
    write(rt / "plugins/hello/hello.ignisplugin",
          "{ \"format\": \"ignis-plugin\", \"version\": 1, \"id\": \"hello\", \"name\": \"Hello\", \"plugin_version\": \"1.0.0\", \"engine\": \"" IGNIS_VERSION
          "\", \"library\": \"hello\" }\n");
    write(rt / "plugins/off/off.ignisplugin",
          "{ \"format\": \"ignis-plugin\", \"version\": 1, \"id\": \"off\", \"name\": \"Off\", \"plugin_version\": \"1.0.0\", \"engine\": \"" IGNIS_VERSION
          "\", \"library\": \"off\" }\n");
    write(proj / "config/plugins.json", "{ \"format\": \"ignis-plugins\", \"version\": 1, \"enabled\": { \"hello\": true } }\n");
    PackageOptions o;
    o.project = (proj / ".ignisproject").string();
    o.out_dir = (proj / "build").string();
    o.runtime_dir = rt.string();
    o.zip = true;
    PackageReport rep;
    std::string err;
    for (int pass = 0; pass < 2; ++pass) {   // the second pass must not pick up the first package or its zip
      const bool ok = package_project(o, &rep, &err);
      if (!ok) std::printf("package: %s\n", err.c_str());
      CHECK(ok);
    }
    const fs::path pkg = proj / "build/crate-test";
    CHECK(!fs::exists(pkg / "game/build"));
    CHECK(fs::exists(rep.executable));
    CHECK(fs::exists(pkg / "assets/fonts/DejaVuSans.ttf"));
    CHECK(fs::exists(pkg / "plugins/hello/hello.ignisplugin"));
    CHECK(!fs::exists(pkg / "plugins/off"));
    CHECK(fs::exists(pkg / "game/config/plugins.json"));
#ifndef _WIN32
    CHECK((fs::status(rep.executable).permissions() & fs::perms::owner_exec) != fs::perms::none);
#endif

    // the zip: every file, the same bytes, one top folder, the executable's mode
    CHECK(!rep.zip.empty() && fs::equivalent(rep.zip, proj / "build" / ("crate-test-" + package_platform() + ".zip")));
    mz_zip_archive zip{};
    CHECK(mz_zip_reader_init_file(&zip, rep.zip.c_str(), 0));
    std::set<std::string> names;
    bool exec_mode = false;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); ++i) {
      mz_zip_archive_file_stat st;
      CHECK(mz_zip_reader_file_stat(&zip, i, &st));
      names.insert(st.m_filename);
      CHECK(std::string(st.m_filename).rfind("crate-test/", 0) == 0);
      size_t n = 0;
      void* p = mz_zip_reader_extract_to_heap(&zip, i, &n, 0);
      CHECK(p != nullptr);
      const std::string disk = read(proj / "build" / st.m_filename);
      CHECK(p && disk == std::string(static_cast<const char*>(p), n));
      mz_free(p);
      if (std::string(st.m_filename) == "crate-test/" + fs::path(rep.executable).filename().string()) exec_mode = ((st.m_external_attr >> 16) & 0111) != 0;
    }
    mz_zip_reader_end(&zip);
    size_t on_disk = 0;
    for (const auto& e : fs::recursive_directory_iterator(pkg)) on_disk += e.is_regular_file() ? 1 : 0;
    CHECK(names.size() == on_disk);
    CHECK(names.count("crate-test/game/cooked/manifest.json") == 1);
    CHECK(exec_mode);
    fs::remove(proj / "config/plugins.json");
  }

  // --- for the run test: a package of the crate project, no runtime (the test runs the build tree's ignis_run on it)
  if (argc > 1) {
    PackageOptions o;
    o.project = (proj / ".ignisproject").string();
    o.out_dir = argv[1];
    std::string err;
    const bool ok = package_project(o, nullptr, &err);
    if (!ok) std::printf("package: %s\n", err.c_str());
    CHECK(ok);
  }

  fs::remove_all(tmp);
  if (g_fail) { std::printf("%d failures\n", g_fail); return 1; }
  std::printf("package: all passed\n");
  return 0;
}
