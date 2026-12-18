#include "script/script_runtime.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace ignis {
namespace fs = std::filesystem;

namespace {
void* open_library(const std::string& path, std::string* err) {
#if defined(_WIN32)
  // a file that is not a loadable library must fail quietly, not raise a modal system dialog (which blocks headless runs)
  const UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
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
long long file_stamp(const std::string& path) {
  std::error_code ec;
  const auto t = fs::last_write_time(path, ec);
  if (ec) return 0;
  // size is part of the stamp: a rebuild that lands within the timestamp resolution still changes it
  const auto sz = fs::file_size(path, ec);
  return static_cast<long long>(t.time_since_epoch().count()) ^ (static_cast<long long>(ec ? 0 : sz) << 1);
}
unsigned g_copy_counter = 0;
}  // namespace

std::unique_ptr<ScriptModule> ScriptModule::load(const std::string& path, std::string* error) {
  std::string scratch;
  std::string& err = error ? *error : scratch;
  std::error_code ec;
  if (!fs::exists(path, ec)) { err = "script not found: " + path; return nullptr; }
  fs::path copy = fs::temp_directory_path(ec) / ("ignis_script_" + std::to_string(unsigned(std::chrono::steady_clock::now().time_since_epoch().count() & 0xffffff)) +
                                                  "_" + std::to_string(++g_copy_counter) + fs::path(path).extension().string());
  fs::copy_file(path, copy, fs::copy_options::overwrite_existing, ec);
  if (ec) { err = "cannot copy " + path + ": " + ec.message(); return nullptr; }
  std::unique_ptr<ScriptModule> m(new ScriptModule());
  m->copy_path_ = copy.string();
  m->handle_ = open_library(m->copy_path_, &err);
  if (!m->handle_) { err = path + ": " + err; return nullptr; }
  auto abi = reinterpret_cast<uint32_t (*)()>(symbol(m->handle_, "ignis_script_abi"));
  m->start_ = reinterpret_cast<int (*)(IgnisScriptContext*)>(symbol(m->handle_, "ignis_script_start"));
  m->update_ = reinterpret_cast<void (*)(IgnisScriptContext*)>(symbol(m->handle_, "ignis_script_update"));
  m->stop_ = reinterpret_cast<void (*)(IgnisScriptContext*)>(symbol(m->handle_, "ignis_script_stop"));
  m->ai_action_ = reinterpret_cast<uint32_t (*)(IgnisScriptContext*, const IgnisAiAction*)>(symbol(m->handle_, "ignis_script_ai_action"));
  m->net_rpc_ = reinterpret_cast<void (*)(IgnisScriptContext*, const char*, uint32_t, const uint8_t*, uint32_t)>(symbol(m->handle_, "ignis_script_net_rpc"));
  m->net_event_ = reinterpret_cast<void (*)(IgnisScriptContext*, uint32_t, uint32_t, IgnisEntity)>(symbol(m->handle_, "ignis_script_net_event"));
  m->net_step_ = reinterpret_cast<void (*)(IgnisScriptContext*, IgnisEntity, const uint8_t*, uint32_t, float)>(symbol(m->handle_, "ignis_script_net_step"));
  m->p2p_step_ = reinterpret_cast<void (*)(IgnisScriptContext*, uint32_t, const IgnisP2PInput*, uint32_t)>(symbol(m->handle_, "ignis_script_p2p_step"));
  m->p2p_checksum_ = reinterpret_cast<uint64_t (*)(IgnisScriptContext*)>(symbol(m->handle_, "ignis_script_p2p_checksum"));
  m->p2p_save_ = reinterpret_cast<uint32_t (*)(IgnisScriptContext*, uint8_t*, uint32_t)>(symbol(m->handle_, "ignis_script_p2p_save"));
  m->p2p_load_ = reinterpret_cast<void (*)(IgnisScriptContext*, const uint8_t*, uint32_t)>(symbol(m->handle_, "ignis_script_p2p_load"));
  m->p2p_event_ = reinterpret_cast<void (*)(IgnisScriptContext*, uint32_t, uint32_t, uint32_t)>(symbol(m->handle_, "ignis_script_p2p_event"));
  if (!abi || !m->start_ || !m->update_) { err = path + ": missing ignis_script_abi / ignis_script_start / ignis_script_update"; return nullptr; }
  if (abi() != IGNIS_SCRIPT_ABI_VERSION) {
    err = path + ": script ABI " + std::to_string(abi()) + ", host expects " + std::to_string(IGNIS_SCRIPT_ABI_VERSION);
    return nullptr;
  }
  return m;
}

ScriptModule::~ScriptModule() {
  if (handle_) close_library(handle_);
  if (!copy_path_.empty()) { std::error_code ec; fs::remove(copy_path_, ec); }
}

ScriptRuntime::ScriptRuntime(IgnisWorld* world, const IgnisHost& host) : host_(host) {
  api_.size = sizeof(IgnisApi);
  api_.abi_version = ignis_abi_version();
  api_.register_component = ignis_register_component;
  api_.entity_create = ignis_entity_create;
  api_.entity_destroy = ignis_entity_destroy;
  api_.entity_alive = ignis_entity_alive;
  api_.entity_count = ignis_entity_count;
  api_.component_add = ignis_component_add;
  api_.component_remove = ignis_component_remove;
  api_.component_get = ignis_component_get;
  api_.scene_register = ignis_scene_register;
  api_.scene_to_json = ignis_scene_to_json;
  api_.scene_from_json = ignis_scene_from_json;
  api_.scene_save_file = ignis_scene_save_file;
  api_.scene_load_file = ignis_scene_load_file;
  api_.world_register_core = ignis_world_register_core;
  api_.propagate_transforms = ignis_propagate_transforms;
  api_.last_error = ignis_last_error;
  api_.scene_save_file_ex = ignis_scene_save_file_ex;
  api_.scene_load_file_ex = ignis_scene_load_file_ex;
  host_.size = sizeof(IgnisHost);

  ctx_.abi_version = IGNIS_SCRIPT_ABI_VERSION;
  ctx_.size = sizeof(IgnisScriptContext);
  ctx_.api = &api_;
  ctx_.host = &host_;
  ctx_.world = world;
  ignis_world_register_core(world, &ctx_.core);

  IgnisRenderSettings& r = ctx_.render;
  r.shadows = 1;
  r.shadow_softness = 0.f;
  r.ssao = 0;
  r.ssao_radius = 0.6f;
  r.ssao_strength = 1.f;
  r.bloom = 0;
  r.bloom_threshold = 1.f;
  r.bloom_intensity = 0.35f;
  r.taa = 0;
  r.taa_blend = 0.1f;
  const float top[3] = {0.30f, 0.45f, 0.75f}, hor[3] = {0.75f, 0.80f, 0.90f}, gnd[3] = {0.25f, 0.25f, 0.27f};
  std::memcpy(r.sky_top, top, sizeof top);
  std::memcpy(r.sky_horizon, hor, sizeof hor);
  std::memcpy(r.ground, gnd, sizeof gnd);
  r.env_intensity = 1.f;
  r.implicit_sun = 1;
  r.draw_background = 0;
  IgnisPostSettings& po = ctx_.post;
  po.exposure = 1.f; po.contrast = 1.f; po.saturation = 1.f; po.vignette = 0.f;
  po.dof = 0; po.dof_focus = 10.f; po.dof_range = 2.f; po.dof_blur = 8.f;

  IgnisTransform t{};
  t.position[1] = 2.f; t.position[2] = 6.f;
  t.rotation[3] = 1.f;
  t.scale[0] = t.scale[1] = t.scale[2] = 1.f;
  // look at the origin: pitch down by atan(2/6)
  const float pitch = -0.32175055f, s = std::sin(pitch * 0.5f), c = std::cos(pitch * 0.5f);
  t.rotation[0] = s; t.rotation[1] = 0.f; t.rotation[2] = 0.f; t.rotation[3] = c;
  IgnisCamera cam{IGNIS_PROJECTION_PERSPECTIVE, 1.0471976f, 10.f, 0.1f, 1000.f};
  ignis_entity_create(world, &ctx_.camera);
  ignis_component_add(world, ctx_.camera, ctx_.core.transform, &t);
  ignis_component_add(world, ctx_.camera, ctx_.core.camera, &cam);
}

ScriptRuntime::~ScriptRuntime() { shutdown(); }

bool ScriptRuntime::load(const std::string& path, std::string* error) {
  std::string scratch;
  std::string& err = error ? *error : scratch;
  if (module_) { module_->stop(&ctx_); module_.reset(); }
  path_ = path;
  auto m = ScriptModule::load(path, &err);
  if (!m) return false;
  stamp_ = file_stamp(path);
  ctx_.dt = 0.f;
  if (int rc = m->start(&ctx_)) {
    err = path + ": ignis_script_start returned " + std::to_string(rc);
    return false;
  }
  module_ = std::move(m);
  return true;
}

bool ScriptRuntime::try_reload() {
  std::string err;
  auto m = ScriptModule::load(path_, &err);
  if (!m) { last_error_ = "hot reload: " + err; std::fprintf(stderr, "%s\n", last_error_.c_str()); return false; }
  if (module_) { module_->stop(&ctx_); module_.reset(); }
  ctx_.dt = 0.f;
  if (int rc = m->start(&ctx_)) {
    last_error_ = "hot reload: ignis_script_start returned " + std::to_string(rc);
    std::fprintf(stderr, "%s\n", last_error_.c_str());
    return false;  // no script until the next change
  }
  module_ = std::move(m);
  ++reloads_;
  std::printf("script reloaded (%u)\n", reloads_);
  return true;
}

void ScriptRuntime::update(float dt, const IgnisInput& input, const IgnisPointer* pointer) {
  ctx_.dt = dt;
  ctx_.input = input;
  ctx_.pointer = pointer ? *pointer : IgnisPointer{};
  ctx_.pointer.pressed = ctx_.pointer.buttons & ~prev_buttons_;
  ctx_.pointer.released = prev_buttons_ & ~ctx_.pointer.buttons;
  prev_buttons_ = ctx_.pointer.buttons;
  ctx_.time += double(dt);
  if (hot_reload_ && !path_.empty()) {
    since_poll_ += double(dt);
    if (since_poll_ >= 0.25) {
      since_poll_ = 0;
      const long long st = file_stamp(path_);
      if (st != 0 && st != stamp_) {
        stamp_ = st;
        try_reload();
      }
    }
  }
  if (module_) module_->update(&ctx_);
  graphs_.set_hot_reload(hot_reload_);
  graphs_.update(ctx_);   // ScriptGraph components (visual scripts)
  ++ctx_.frame;
}

void ScriptRuntime::shutdown() {
  graphs_.clear();
  if (module_) {
    module_->stop(&ctx_);
    module_.reset();
  }
}

}  // namespace ignis
