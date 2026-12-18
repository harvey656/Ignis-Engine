#include "editor/package.h"

#include "asset/asset_cache.h"
#include "asset/import_settings.h"
#include "plugin/plugin_manager.h"
#include "scene/json.h"
#include "scene/project_manifest.h"

#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <filesystem>

namespace fs = std::filesystem;

namespace ignis {

namespace {

constexpr const char* kMarker = ".ignis-package";

bool read_all(const fs::path& p, std::vector<uint8_t>* out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const std::streamoff n = f.tellg();
  if (n < 0) return false;
  f.seekg(0);
  out->resize(static_cast<size_t>(n));
  return n == 0 || bool(f.read(reinterpret_cast<char*>(out->data()), n));
}

bool write_all(const fs::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  return f && bool(f.write(text.data(), std::streamsize(text.size())));
}

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool is_model(const fs::path& p) {
  const std::string e = lower(p.extension().string());
  return e == ".gltf" || e == ".glb" || e == ".fbx" || e == ".obj";
}

bool is_image(const fs::path& p) {
  static const std::set<std::string> k = {".png", ".jpg", ".jpeg", ".tga", ".bmp", ".dds", ".ktx2", ".exr", ".hdr", ".psd", ".gif", ".webp"};
  return k.count(lower(p.extension().string())) != 0;
}

// Files that may name a texture by its file name (scenes, materials, UI, scripts ...); binary formats are skipped.
bool may_name_files(const fs::path& p) {
  static const std::set<std::string> binary = {".png", ".jpg", ".jpeg", ".tga", ".bmp", ".dds", ".ktx2", ".exr", ".hdr", ".psd", ".gif", ".webp",
                                               ".glb", ".bin", ".fbx", ".ogg", ".mp3", ".wav", ".flac", ".ttf", ".otf", ".icm", ".so", ".dll",
                                               ".dylib", ".exe", ".ihtl", ".vox", ".zip"};
  return binary.count(lower(p.extension().string())) == 0;
}

bool inside(const fs::path& child, const fs::path& parent) {
  const fs::path rel = child.lexically_relative(parent);
  return !rel.empty() && *rel.begin() != "..";
}

fs::path absolute_norm(const fs::path& p) {
  std::error_code ec;
  fs::path a = fs::weakly_canonical(fs::absolute(p, ec), ec);
  return (ec ? fs::absolute(p) : a).lexically_normal();
}

std::string hex64(uint64_t v) {
  char b[17];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(v));
  return b;
}

std::string json_escape(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o;
}

bool copy_one(const fs::path& from, const fs::path& to, std::string* error) {
  std::error_code ec;
  fs::create_directories(to.parent_path(), ec);
  fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
  if (ec) { if (error) *error = "cannot copy " + from.string() + " to " + to.string() + ": " + ec.message(); return false; }
  return true;
}

bool copy_tree(const fs::path& from, const fs::path& to, std::string* error) {
  std::error_code ec;
  for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec))
    if (it->is_regular_file(ec) && !copy_one(it->path(), to / it->path().lexically_relative(from), error)) return false;
  if (ec) { if (error) *error = "cannot read " + from.string() + ": " + ec.message(); return false; }
  return true;
}

uint64_t tree_size(const fs::path& dir) {
  uint64_t n = 0;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    if (it->is_regular_file(ec)) n += it->file_size(ec);
  return n;
}

bool is_windows_target() {
#ifdef _WIN32
  return true;
#else
  return false;
#endif
}

}  // namespace

std::string package_slug(const std::string& name) {
  std::string s;
  for (char c : name) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (std::isalnum(u)) s += char(std::tolower(u));
    else if (!s.empty() && s.back() != '-') s += '-';
  }
  while (!s.empty() && s.back() == '-') s.pop_back();
  return s.empty() ? std::string("game") : s.substr(0, 64);
}

std::string package_platform() {
#if defined(_WIN32)
  const char* os = "windows";
#elif defined(__APPLE__)
  const char* os = "macos";
#else
  const char* os = "linux";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
  const char* cpu = "arm64";
#else
  const char* cpu = "x64";
#endif
  return std::string(os) + "-" + cpu;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------
// zip (store / raw deflate, Unix modes in the external attributes)

namespace {
void put16(std::vector<uint8_t>& b, uint32_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); }
void put32(std::vector<uint8_t>& b, uint32_t v) { put16(b, v & 0xffff); put16(b, v >> 16); }
}  // namespace

bool write_zip(const std::string& zip_path, const std::string& folder, std::string* error) {
  const fs::path root = absolute_norm(folder);
  std::error_code ec;
  if (!fs::is_directory(root, ec)) { if (error) *error = folder + " is not a folder"; return false; }
  std::vector<fs::path> files;
  for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
    if (it->is_regular_file(ec)) files.push_back(it->path());
  std::sort(files.begin(), files.end());

  const std::string tmp = zip_path + ".tmp";
  std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
  if (!out) { if (error) *error = "cannot write " + zip_path; return false; }

  // DOS date and time of now
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
#ifdef _WIN32
  localtime_s(&tm, &now);
#else
  localtime_r(&now, &tm);
#endif
  const uint32_t dos_time = uint32_t((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
  const uint32_t dos_date = uint32_t(((std::max(tm.tm_year, 80) - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);

  std::vector<uint8_t> central;
  uint64_t offset = 0;
  const std::string top = root.filename().string();
  const int flags = int(tdefl_create_comp_flags_from_zip_params(6, -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY));
  for (const fs::path& f : files) {
    std::vector<uint8_t> data;
    if (!read_all(f, &data)) { if (error) *error = "cannot read " + f.string(); return false; }
    if (data.size() >= 0xffffffffull || offset >= 0xffffffffull) { if (error) *error = "the package is too large for a zip (4 GiB)"; return false; }
    const std::string name = top + "/" + f.lexically_relative(root).generic_string();
    const uint32_t crc = uint32_t(mz_crc32(MZ_CRC32_INIT, data.data(), data.size()));
    size_t clen = 0;
    void* comp = data.empty() ? nullptr : tdefl_compress_mem_to_heap(data.data(), data.size(), &clen, flags);
    const bool deflated = comp && clen < data.size();
    const uint8_t* body = deflated ? static_cast<const uint8_t*>(comp) : data.data();
    const size_t body_size = deflated ? clen : data.size();
    const uint16_t method = deflated ? 8 : 0;

    bool exec = false;
#ifndef _WIN32
    exec = (fs::status(f, ec).permissions() & fs::perms::owner_exec) != fs::perms::none;
#endif
    if (!exec) {
      const std::string e = lower(f.extension().string());
      exec = e == ".exe" || e == ".so" || e == ".dylib" || e == ".dll";
    }
    const uint32_t mode = 0100000u | (exec ? 0755u : 0644u);

    std::vector<uint8_t> local;
    put32(local, 0x04034b50); put16(local, 20); put16(local, 0x0800); put16(local, method); put16(local, dos_time); put16(local, dos_date);
    put32(local, crc); put32(local, uint32_t(body_size)); put32(local, uint32_t(data.size())); put16(local, uint32_t(name.size())); put16(local, 0);
    local.insert(local.end(), name.begin(), name.end());
    out.write(reinterpret_cast<const char*>(local.data()), std::streamsize(local.size()));
    if (body_size) out.write(reinterpret_cast<const char*>(body), std::streamsize(body_size));
    if (comp) mz_free(comp);

    put32(central, 0x02014b50); put16(central, (3u << 8) | 20); put16(central, 20); put16(central, 0x0800); put16(central, method);
    put16(central, dos_time); put16(central, dos_date); put32(central, crc); put32(central, uint32_t(body_size)); put32(central, uint32_t(data.size()));
    put16(central, uint32_t(name.size())); put16(central, 0); put16(central, 0); put16(central, 0); put16(central, 0); put32(central, mode << 16);
    put32(central, uint32_t(offset));
    central.insert(central.end(), name.begin(), name.end());
    offset += local.size() + body_size;
  }
  if (files.size() > 0xffff || offset + central.size() >= 0xffffffffull) { if (error) *error = "the package is too large for a zip"; return false; }
  std::vector<uint8_t> end;
  put32(end, 0x06054b50); put16(end, 0); put16(end, 0); put16(end, uint32_t(files.size())); put16(end, uint32_t(files.size()));
  put32(end, uint32_t(central.size())); put32(end, uint32_t(offset)); put16(end, 0);
  out.write(reinterpret_cast<const char*>(central.data()), std::streamsize(central.size()));
  out.write(reinterpret_cast<const char*>(end.data()), std::streamsize(end.size()));
  out.close();
  if (!out) { if (error) *error = "cannot write " + zip_path; fs::remove(tmp, ec); return false; }
  fs::remove(zip_path, ec);
  fs::rename(tmp, zip_path, ec);
  if (ec) { if (error) *error = "cannot write " + zip_path + ": " + ec.message(); return false; }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------------------

bool package_project(const PackageOptions& opt, PackageReport* report, std::string* error,
                     const std::function<void(float, const std::string&)>& progress) {
  PackageReport local_report;
  PackageReport& rep = report ? *report : local_report;
  rep = PackageReport{};
  auto fail = [&](const std::string& msg) { if (error) *error = msg; return false; };
  auto step = [&](float f, const std::string& what) { if (progress) progress(f, what); };
  std::error_code ec;

  ProjectManifest pm;
  std::string err;
  if (!load_project_manifest(opt.project, &pm, &err)) return fail(err);
  const fs::path project_file = absolute_norm(opt.project);
  const fs::path proj = project_file.parent_path();
  if (opt.out_dir.empty()) return fail("no output folder");

  const std::string slug = package_slug(opt.name.empty() ? pm.name : opt.name);
  const fs::path out_root = absolute_norm(opt.out_dir);
  const fs::path pkg = out_root / slug;
  const fs::path game = pkg / "game";
  if (inside(proj, pkg) || proj == pkg) return fail("the output folder holds the project");

  // a folder left by an earlier packaging is replaced; anything else is not touched
  if (fs::exists(pkg, ec)) {
    if (!fs::is_directory(pkg, ec) || (!fs::is_empty(pkg, ec) && !fs::exists(pkg / kMarker, ec)))
      return fail(pkg.string() + " exists and was not made by packaging; choose another output folder");
    fs::remove_all(pkg, ec);
    if (ec) return fail("cannot replace " + pkg.string() + ": " + ec.message());
  }
  fs::create_directories(game, ec);
  if (ec) return fail("cannot create " + game.string() + ": " + ec.message());
  rep.folder = pkg.string();

  // --- what the project holds
  step(0.02f, "Reading the project");
  std::set<std::string> excluded_dirs = {".git", ".cache", "target", ".svn", ".hg"};
  std::set<std::string> excluded_names;
  for (const std::string& e : opt.exclude) excluded_names.insert(fs::path(e).lexically_normal().generic_string());
  excluded_names.insert(pm.editor_project.empty() ? std::string("project.ignis") : pm.editor_project);
  std::string script_rel;
  if (!pm.script.empty()) script_rel = fs::path(expand_script_path(pm.script)).lexically_normal().generic_string();

  std::vector<std::string> files;   // project-relative, '/' separated
  for (fs::recursive_directory_iterator it(proj, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path rel = it->path().lexically_relative(proj);
    const std::string r = rel.generic_string();
    if (it->is_directory(ec)) {
      const std::string n = it->path().filename().string();
      // version control, caches, build output, an earlier cooked/ and the output folder (it may sit inside the project) are not walked
      if (excluded_dirs.count(n) || excluded_names.count(r) || r == "cooked" || it->path() == out_root)
        it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file(ec)) continue;
    files.push_back(r);
  }
  if (ec) return fail("cannot read the project: " + ec.message());
  std::sort(files.begin(), files.end());

  auto left_out_always = [&](const std::string& r) {
    if (r == script_rel) return false;
    if (excluded_names.count(r)) return true;
    for (const std::string& d : excluded_names) if (r.size() > d.size() && r.compare(0, d.size(), d) == 0 && r[d.size()] == '/') return true;
    const std::string e = lower(fs::path(r).extension().string());
    return e == ".rs" || e == ".toml" || e == ".lock";
  };

  // --- cook every model
  std::vector<std::string> models;
  for (const std::string& r : files) if (!left_out_always(r) && is_model(r)) models.push_back(r);
  std::set<std::string> strip;            // project-relative files not copied
  std::set<std::string> strip_images;     // textures of cooked models: left out unless something else names them
  std::map<std::string, std::string> manifest;
  fs::create_directories(game / "cooked", ec);
  for (size_t i = 0; i < models.size(); ++i) {
    const std::string& r = models[i];
    step(0.05f + 0.6f * float(i) / float(std::max<size_t>(models.size(), 1)), "Cooking " + r);
    const fs::path src = proj / r;
    ImportSettings s;
    std::string serr;
    load_import_settings(src.string(), &s, &serr);
    if (!serr.empty()) rep.warnings.push_back(r + ": the import settings are malformed; the defaults were used (" + serr + ")");
    CookedModel m;
    try {
      m.asset = cook_model(src.string(), s);
    } catch (const std::exception& e) {
      rep.warnings.push_back(r + ": not cooked, the source is kept (" + e.what() + ")");
      continue;
    }
    m.settings_json = import_settings_to_json(s);
    m.engine_version = IGNIS_VERSION;
    // the package's cooked files are not checked against sources (they are gone), so no dependency list: it would only name this machine's paths
    const std::vector<std::string> deps = m.asset.files_read;
    m.asset.files_read.clear();
    const std::string name = hex64(fnv1a64(r.data(), r.size(), fnv1a64(m.settings_json.data(), m.settings_json.size()))) + ".icm";
    if (!write_cooked_model_file((game / "cooked" / name).string(), m, &serr)) return fail(serr);
    manifest[r] = name;
    ++rep.models_cooked;
    if (!opt.strip_sources) continue;
    strip.insert(r);
    strip.insert(r + ".import.json");
    for (const std::string& d : deps) {
      const fs::path dp = absolute_norm(d);
      if (!inside(dp, proj)) continue;
      const std::string dr = dp.lexically_relative(proj).generic_string();
      if (is_image(dp)) strip_images.insert(dr);
      else if (!is_model(dp) || dr == r) strip.insert(dr);
    }
  }
  if (!manifest.empty()) {
    std::string text = "{\n  \"format\": \"ignis-cooked\",\n  \"version\": 1,\n  \"engine\": \"" IGNIS_VERSION "\",\n  \"models\": {";
    bool first = true;
    for (const auto& [k, v] : manifest) { text += std::string(first ? "\n" : ",\n") + "    \"" + json_escape(k) + "\": \"" + json_escape(v) + "\""; first = false; }
    text += "\n  }\n}\n";
    if (!write_all(game / "cooked" / "manifest.json", text)) return fail("cannot write the cooked manifest");
  } else {
    fs::remove(game / "cooked", ec);
  }

  // a texture of a cooked model stays when any other kept file names it (a material, a scene, UI, a script ...)
  if (!strip_images.empty()) {
    step(0.68f, "Checking textures");
    std::map<std::string, std::string> by_name;   // file name -> project path
    for (const std::string& img : strip_images) by_name[fs::path(img).filename().string()] = img;
    std::set<std::string> named;
    for (const std::string& r : files) {
      if (strip.count(r) || strip_images.count(r) || !may_name_files(r)) continue;
      // Rust sources are left out but compiled into the script library: what they name is loaded at run time
      std::vector<uint8_t> data;
      if (fs::file_size(proj / r, ec) > (16u << 20) || !read_all(proj / r, &data)) continue;
      const std::string text(data.begin(), data.end());
      for (const auto& [fname, img] : by_name) if (!named.count(img) && text.find(fname) != std::string::npos) named.insert(img);
    }
    for (const std::string& img : strip_images) if (!named.count(img)) strip.insert(img);
  }

  // --- copy the project
  step(0.7f, "Copying the project");
  for (const std::string& r : files) {
    if (left_out_always(r) || strip.count(r)) { ++rep.left_out; continue; }
    if (!copy_one(proj / r, game / r, error)) return false;
    ++rep.files;
  }
  if (!script_rel.empty() && !fs::exists(game / script_rel, ec)) {
    if (fs::exists(proj / script_rel, ec)) { if (!copy_one(proj / script_rel, game / script_rel, error)) return false; ++rep.files; }
    else rep.warnings.push_back("the script library " + script_rel + " is not built; build it (cargo build --release) and package again");
  }

  // --- the runtime
  if (!opt.runtime_dir.empty()) {
    step(0.8f, "Copying the runtime");
    const fs::path rt = absolute_norm(opt.runtime_dir);
    const std::string ext = is_windows_target() ? ".exe" : "";
    fs::path exe = rt / (opt.runtime_exe + ext);
    if (!fs::exists(exe, ec) && ext.empty() && fs::exists(rt / (opt.runtime_exe + ".exe"), ec)) exe = rt / (opt.runtime_exe + ".exe");
    if (!fs::exists(exe, ec)) return fail("no " + exe.filename().string() + " in " + rt.string());
    const fs::path dst = pkg / (slug + exe.extension().string());
    if (!copy_one(exe, dst, error)) return false;
#ifndef _WIN32
    fs::permissions(dst, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
#endif
    rep.executable = dst.string();
    if (exe.extension() == ".exe")   // the libraries it was built with (SDL3, compiler runtimes ...)
      for (const auto& e : fs::directory_iterator(rt, ec))
        if (e.is_regular_file() && lower(e.path().extension().string()) == ".dll" && !copy_one(e.path(), pkg / e.path().filename(), error)) return false;
    for (const char* lib : {"libdxcompiler.so", "libdxil.so", "libdxcompiler.dylib"})   // DXC: material graphs and shader overrides compile at run time
      if (fs::exists(rt / lib, ec) && !copy_one(rt / lib, pkg / lib, error)) return false;

    // fonts: an installed engine has assets/fonts; a build tree takes them from the source tree's samples
    fs::path fonts = rt / "assets" / "fonts";
    if (!fs::is_directory(fonts, ec)) fonts = rt.parent_path() / "samples" / "assets" / "fonts";
    if (fs::is_directory(fonts, ec)) { if (!copy_tree(fonts, pkg / "assets" / "fonts", error)) return false; }
    else rep.warnings.push_back("no engine fonts found next to " + rt.string() + "; the game's UI needs fonts of its own");

    // the engine plugins the project has on
    const fs::path plug = rt / "plugins";
    if (fs::is_directory(plug, ec)) {
      std::map<std::string, bool> choices;
      if (!load_plugin_choices(plugins_config_path(proj.string()), &choices, &err)) rep.warnings.push_back(err);
      for (const auto& e : fs::directory_iterator(plug, ec)) {
        if (!e.is_directory()) continue;
        for (const auto& f : fs::directory_iterator(e.path(), ec)) {
          if (f.path().extension() != ".ignisplugin") continue;
          std::vector<uint8_t> data;
          PluginManifest m;
          if (!read_all(f.path(), &data) || !parse_plugin_manifest(std::string(data.begin(), data.end()), &m, &err)) break;
          const auto c = choices.find(m.id);
          const bool on = c != choices.end() ? c->second : m.enabled_by_default;
          if (on && (m.contexts & IGNIS_PLUGIN_RUNTIME) && !fs::exists(proj / "plugins" / e.path().filename(), ec)) {
            if (!copy_tree(e.path(), pkg / "plugins" / e.path().filename(), error)) return false;
          }
          break;
        }
      }
    }
  }

  if (!write_all(pkg / kMarker, std::string("{ \"format\": \"ignis-package\", \"version\": 1, \"engine\": \"" IGNIS_VERSION "\", \"project\": \"") +
                                    json_escape(pm.name) + "\", \"platform\": \"" + package_platform() + "\" }\n"))
    return fail("cannot write " + (pkg / kMarker).string());
  rep.bytes = tree_size(pkg);

  if (opt.zip) {
    step(0.9f, "Writing the zip");
    const fs::path z = out_root / (slug + "-" + package_platform() + ".zip");
    if (!write_zip(z.string(), pkg.string(), error)) return false;
    rep.zip = z.string();
  }
  step(1.0f, "Done");
  return true;
}

}  // namespace ignis
