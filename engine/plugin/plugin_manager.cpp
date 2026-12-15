#include "plugin/plugin_manager.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#include "scene/json.h"
#include "scene/project_manifest.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifndef IGNIS_VERSION
#define IGNIS_VERSION "0.0.0"
#endif

namespace ignis {
namespace fs = std::filesystem;

namespace {
void* open_library(const std::string& path, std::string* err) {
#if defined(_WIN32)
  const UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);   // no modal "missing DLL" dialog
  void* h = reinterpret_cast<void*>(LoadLibraryA(path.c_str()));
  SetErrorMode(old_mode);
  if (!h) *err = "LoadLibrary failed (error " + std::to_string(GetLastError()) + ")";
  return h;
#else
  void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!h) { const char* m = dlerror(); *err = m ? m : "dlopen failed"; }
  return h;
#endif
}
void* symbol(void* lib, const char* name) {
#if defined(_WIN32)
  return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(lib), name));
#else
  return dlsym(lib, name);
#endif
}
void close_library(void* lib) {
#if defined(_WIN32)
  FreeLibrary(reinterpret_cast<HMODULE>(lib));
#else
  dlclose(lib);
#endif
}

bool read_file(const std::string& path, std::string* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  *out = ss.str();
  return true;
}

std::string text_of(const json::Value& o, const char* key, size_t max, std::string* error, bool required) {
  const json::Value* v = o.find(key);
  if (!v) { if (required) *error = std::string("\"") + key + "\" is missing"; return {}; }
  if (!v->is_string() || v->as_string().size() > max) { *error = std::string("\"") + key + "\" is not a string of at most " + std::to_string(max) + " bytes"; return {}; }
  return v->as_string();
}

std::string abs_norm(const fs::path& p) {
  std::error_code ec;
  const fs::path a = fs::absolute(p, ec);
  return (ec ? p : a).lexically_normal().string();
}
}  // namespace

bool plugin_id_ok(const std::string& id) {
  if (id.empty() || id.size() > 128) return false;
  for (unsigned char c : id)
    if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return false;
  return true;
}

bool parse_plugin_manifest(const std::string& text, PluginManifest* out, std::string* error) {
  std::string err;
  json::Value root;
  try { root = json::Value::parse(text); } catch (const std::exception& e) { if (error) *error = std::string("not JSON: ") + e.what(); return false; }
  if (!root.is_object()) { if (error) *error = "not a JSON object"; return false; }
  const json::Value* fmt = root.find("format");
  if (!fmt || !fmt->is_string() || fmt->as_string() != "ignis-plugin") { if (error) *error = "\"format\" is not \"ignis-plugin\""; return false; }
  const json::Value* ver = root.find("version");
  if (!ver || !ver->is_number() || ver->as_number() != 1) { if (error) *error = "\"version\" is not 1 (a newer format?)"; return false; }
  PluginManifest m;
  m.id = text_of(root, "id", 128, &err, true);
  m.name = text_of(root, "name", 128, &err, true);
  m.plugin_version = text_of(root, "plugin_version", 32, &err, false);
  m.description = text_of(root, "description", 1024, &err, false);
  m.author = text_of(root, "author", 128, &err, false);
  m.engine = text_of(root, "engine", 32, &err, true);
  m.library = text_of(root, "library", 128, &err, true);
  if (err.empty() && !plugin_id_ok(m.id)) err = "\"id\" may only hold letters, digits, '.', '_' and '-'";
  int v[3];
  if (err.empty() && !parse_version(m.engine, v)) err = "\"engine\" is not a version like \"0.1.2\"";
  if (err.empty()) {   // a bare file name in the plugin's own folder
    for (unsigned char c : m.library)
      if (!(std::isalnum(c) || c == '_' || c == '-' || c == '.')) { err = "\"library\" is a base name (letters, digits, '_', '-', '.'), not a path"; break; }
    if (err.empty() && (m.library.empty() || m.library == "." || m.library == "..")) err = "\"library\" is empty";
  }
  if (err.empty()) {
    if (const json::Value* c = root.find("contexts")) {
      if (!c->is_array() || c->as_array().empty()) err = "\"contexts\" is not a list of \"editor\" / \"runtime\"";
      else {
        m.contexts = 0;
        for (const json::Value& x : c->as_array()) {
          if (x.is_string() && x.as_string() == "editor") m.contexts |= IGNIS_PLUGIN_EDITOR;
          else if (x.is_string() && x.as_string() == "runtime") m.contexts |= IGNIS_PLUGIN_RUNTIME;
          else { err = "\"contexts\" holds something other than \"editor\" / \"runtime\""; break; }
        }
      }
    }
  }
  if (err.empty()) {
    if (const json::Value* d = root.find("enabled_by_default")) {
      if (!d->is_bool()) err = "\"enabled_by_default\" is not true / false";
      else m.enabled_by_default = d->as_bool();
    }
  }
  if (!err.empty()) { if (error) *error = err; return false; }
  *out = std::move(m);
  return true;
}

std::string plugins_config_path(const std::string& project_dir) { return (fs::path(project_dir) / "config" / "plugins.json").string(); }

bool load_plugin_choices(const std::string& path, std::map<std::string, bool>* out, std::string* error) {
  out->clear();
  std::error_code ec;
  if (path.empty() || !fs::exists(path, ec)) return true;
  std::string text;
  if (!read_file(path, &text)) { if (error) *error = "cannot read " + path; return false; }
  try {
    const json::Value root = json::Value::parse(text);
    const json::Value* en = root.is_object() ? root.find("enabled") : nullptr;
    if (!en || !en->is_object()) { if (error) *error = path + ": no \"enabled\" object"; return false; }
    for (const auto& [id, on] : en->as_object())
      if (plugin_id_ok(id) && on.is_bool()) (*out)[id] = on.as_bool();
  } catch (const std::exception& e) {
    if (error) *error = path + ": " + e.what();
    return false;
  }
  return true;
}

bool save_plugin_choices(const std::string& path, const std::map<std::string, bool>& choices, std::string* error) {
  json::Value en = json::Value::object();
  for (const auto& [id, on] : choices) en.set(id, json::Value(on));
  json::Value root = json::Value::object();
  root.set("format", json::Value(std::string("ignis-plugins")));
  root.set("version", json::Value(1.0));
  root.set("enabled", std::move(en));
  std::error_code ec;
  const fs::path p(path);
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) { if (error) *error = "cannot write " + tmp; return false; }
    f << root.dump(2) << "\n";
    if (!f) { if (error) *error = "cannot write " + tmp; return false; }
  }
  fs::rename(tmp, path, ec);
  if (ec) { fs::remove(path, ec); fs::rename(tmp, path, ec); }   // Windows: rename does not replace on every file system
  if (ec) { if (error) *error = "cannot replace " + path + ": " + ec.message(); return false; }
  return true;
}

// ---- manager ------------------------------------------------------------------------------------------------------------------------------

PluginManager::PluginManager(uint32_t context, std::function<void(uint32_t, const std::string&)> log) : context_(context), log_(std::move(log)) {}

PluginManager::~PluginManager() { unload_all(); }

void PluginManager::discover(const std::string& dir, Source source) {
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec)) return;
  std::vector<fs::path> folders;
  for (const auto& e : fs::directory_iterator(dir, ec))
    if (e.is_directory(ec)) folders.push_back(e.path());
  std::sort(folders.begin(), folders.end());   // a stable order on every platform
  for (const fs::path& folder : folders) {
    fs::path manifest;
    for (const auto& f : fs::directory_iterator(folder, ec))
      if (f.is_regular_file(ec) && f.path().extension() == ".ignisplugin") { manifest = f.path(); break; }
    if (manifest.empty()) continue;   // not a plugin folder (build output, notes ...)
    std::string text, err;
    PluginManifest m;
    if (!read_file(manifest.string(), &text) || !parse_plugin_manifest(text, &m, &err)) {
      log_(IGNIS_LOG_WARNING, "plugins: " + manifest.string() + ": " + (err.empty() ? "cannot read" : err));
      continue;
    }
    Plugin p;
    p.manifest = m;
    p.dir = abs_norm(folder);
    p.manifest_path = abs_norm(manifest);
    p.library_path = abs_norm(folder / expand_script_path("{lib:" + m.library + "}"));
    p.source = source;
    auto same = std::find_if(plugins_.begin(), plugins_.end(), [&](const Plugin& x) { return x.manifest.id == m.id; });
    if (same != plugins_.end()) {
      if (source == Source::Project && same->source == Source::Engine) { log_(IGNIS_LOG_INFO, "plugins: the project's " + m.id + " replaces the engine's"); *same = std::move(p); }
      else log_(IGNIS_LOG_WARNING, "plugins: " + m.id + " is in two folders; " + same->dir + " is used");
      continue;
    }
    plugins_.push_back(std::move(p));
  }
}

void PluginManager::scan(const std::string& engine_plugins_dir, const std::string& project_dir) {
  unload_all();
  plugins_.clear();
  project_dir_ = project_dir.empty() ? std::string() : abs_norm(project_dir);
  choices_.clear();
  if (!project_dir_.empty()) {
    std::string err;
    if (!load_plugin_choices(plugins_config_path(project_dir_), &choices_, &err)) log_(IGNIS_LOG_WARNING, "plugins: " + err);
  }
  discover(engine_plugins_dir, Source::Engine);
  if (!project_dir_.empty()) discover((fs::path(project_dir_) / "plugins").string(), Source::Project);
  for (Plugin& p : plugins_) {
    const auto it = choices_.find(p.manifest.id);
    p.enabled = it != choices_.end() ? it->second : (p.source == Source::Project || p.manifest.enabled_by_default);
    if (p.enabled) load(p);
  }
}

bool PluginManager::load(Plugin& p) {
  if (p.lib) return true;
  p.error.clear();
  if (!(p.manifest.contexts & context_)) { p.state = State::OtherContext; return false; }
  auto fail = [&](const std::string& why) {
    p.state = State::Failed;
    p.error = why;
    log_(IGNIS_LOG_ERROR, "plugins: " + p.manifest.name + ": " + why);
    return false;
  };
  int pv[3], ev[3];
  if (parse_version(p.manifest.engine, pv) && parse_version(IGNIS_VERSION, ev) && (pv[0] != ev[0] || pv[1] != ev[1]))
    return fail("made for Ignis " + p.manifest.engine + ", this is " + IGNIS_VERSION + " (rebuild it against this version)");
  std::error_code ec;
  if (!fs::exists(p.library_path, ec)) return fail("its library " + fs::path(p.library_path).filename().string() + " is not in " + p.dir + " (build it first)");
  std::string err;
  void* lib = open_library(p.library_path, &err);
  if (!lib) return fail(err);
  using AbiFn = uint32_t (*)();
  using LoadFn = int (*)(const IgnisPluginHost*, void**);
  const auto abi = reinterpret_cast<AbiFn>(symbol(lib, "ignis_plugin_abi"));
  const auto loadf = reinterpret_cast<LoadFn>(symbol(lib, "ignis_plugin_load"));
  if (!abi || !loadf) { close_library(lib); return fail("it does not export ignis_plugin_abi and ignis_plugin_load"); }
  const uint32_t v = abi();
  if (v != IGNIS_PLUGIN_ABI_VERSION) { close_library(lib); return fail("plugin ABI " + std::to_string(v) + ", the engine speaks " + std::to_string(IGNIS_PLUGIN_ABI_VERSION)); }
  p.fn_unload = reinterpret_cast<void (*)(void*)>(symbol(lib, "ignis_plugin_unload"));
  p.fn_frame = reinterpret_cast<void (*)(void*, const IgnisPluginFrame*)>(symbol(lib, "ignis_plugin_frame"));
  p.fn_panel = reinterpret_cast<void (*)(void*, const IgnisPluginUi*)>(symbol(lib, "ignis_plugin_editor_panel"));
  p.has_frame = p.fn_frame != nullptr;
  p.has_panel = p.fn_panel != nullptr && context_ == IGNIS_PLUGIN_EDITOR;
  p.host = IgnisPluginHost{};
  p.host.size = sizeof(IgnisPluginHost);
  p.host.abi_version = IGNIS_PLUGIN_ABI_VERSION;
  p.host.engine_version = IGNIS_VERSION;
  p.host.plugin_id = p.manifest.id.c_str();
  p.host.plugin_dir = p.dir.c_str();
  p.host.project_dir = project_dir_.c_str();
  p.host.context = context_;
  p.host.user = this;
  p.host.log = [](void* user, uint32_t level, const char* message) {
    auto* self = static_cast<PluginManager*>(user);
    // the plugin being called is current_: every hook goes through the manager, on the main thread
    self->log_(level > IGNIS_LOG_ERROR ? IGNIS_LOG_ERROR : level, std::string(self->current_ ? self->current_->manifest.name + ": " : "") + (message ? message : ""));
  };
  current_ = &p;
  void* state = nullptr;
  const int rc = loadf(&p.host, &state);
  current_ = nullptr;
  if (rc != 0) { close_library(lib); p.fn_unload = nullptr; p.fn_frame = nullptr; p.fn_panel = nullptr; p.has_frame = p.has_panel = false; return fail("its load function refused (" + std::to_string(rc) + ")"); }
  p.lib = lib;
  p.state_ptr = state;
  p.state = State::Loaded;
  p.frames = 0;
  p.time = 0;
  log_(IGNIS_LOG_INFO, "plugins: loaded " + p.manifest.name + (p.manifest.plugin_version.empty() ? "" : " " + p.manifest.plugin_version) +
                           (p.source == Source::Project ? " (project)" : " (engine)"));
  return true;
}

void PluginManager::unload(Plugin& p) {
  if (p.lib) {
    current_ = &p;
    if (p.fn_unload) p.fn_unload(p.state_ptr);
    current_ = nullptr;
    close_library(p.lib);
    log_(IGNIS_LOG_INFO, "plugins: unloaded " + p.manifest.name);
  }
  p.lib = nullptr;
  p.state_ptr = nullptr;
  p.fn_unload = nullptr;
  p.fn_frame = nullptr;
  p.fn_panel = nullptr;
  p.has_frame = p.has_panel = false;
  if (p.state == State::Loaded) p.state = State::Off;
}

void PluginManager::unload_all() {
  for (auto it = plugins_.rbegin(); it != plugins_.rend(); ++it) unload(*it);   // the reverse of the load order
}

bool PluginManager::set_enabled(const std::string& id, bool on, bool remember) {
  Plugin* p = find(id);
  if (!p) return false;
  p->enabled = on;
  if (on) { if (p->state != State::Loaded) load(*p); }
  else { unload(*p); p->state = State::Off; p->error.clear(); }
  if (!remember) return !on || p->state == State::Loaded;
  choices_[id] = on;
  if (!project_dir_.empty()) {
    std::string err;
    if (!save_plugin_choices(plugins_config_path(project_dir_), choices_, &err)) log_(IGNIS_LOG_WARNING, "plugins: " + err);
  }
  return !on || p->state == State::Loaded;
}

void PluginManager::frame(float dt, bool simulating) {
  for (Plugin& p : plugins_) {
    if (!p.lib) continue;
    p.time += double(dt);
    if (p.fn_frame) {
      IgnisPluginFrame f{};
      f.size = sizeof f;
      f.context = context_;
      f.frame = p.frames;
      f.time = p.time;
      f.dt = dt;
      f.simulating = simulating ? 1u : 0u;
      current_ = &p;
      p.fn_frame(p.state_ptr, &f);
      current_ = nullptr;
    }
    ++p.frames;
  }
}

void PluginManager::draw_panel(Plugin& p, const IgnisPluginUi& ui) {
  if (!p.lib || !p.fn_panel) return;
  current_ = &p;
  p.fn_panel(p.state_ptr, &ui);
  current_ = nullptr;
}

PluginManager::Plugin* PluginManager::find(const std::string& id) {
  for (Plugin& p : plugins_)
    if (p.manifest.id == id) return &p;
  return nullptr;
}

size_t PluginManager::loaded_count() const {
  size_t n = 0;
  for (const Plugin& p : plugins_) n += p.lib != nullptr;
  return n;
}

}  // namespace ignis
