// Loads a script plugin (include/ignis/script.h), drives it once per frame and hot-reloads it when the file changes.
// Engine-side only; the plugin sees nothing but the C ABI.
#pragma once
#include <memory>
#include <string>

#include "ignis/script.h"
#include "script/graph_system.h"

namespace ignis {

// One loaded copy of a plugin library (the file is copied first, so the original stays writable while it is loaded).
class ScriptModule {
public:
  static std::unique_ptr<ScriptModule> load(const std::string& path, std::string* error);
  ~ScriptModule();
  ScriptModule(const ScriptModule&) = delete;
  ScriptModule& operator=(const ScriptModule&) = delete;
  int start(IgnisScriptContext* c) const { return start_(c); }
  void update(IgnisScriptContext* c) const { update_(c); }
  void stop(IgnisScriptContext* c) const { if (stop_) stop_(c); }
  bool has_ai_action() const { return ai_action_ != nullptr; }
  uint32_t ai_action(IgnisScriptContext* c, const IgnisAiAction* a) const { return ai_action_ ? ai_action_(c, a) : 0; }
  void net_rpc(IgnisScriptContext* c, const char* name, uint32_t from, const uint8_t* d, uint32_t n) const { if (net_rpc_) net_rpc_(c, name, from, d, n); }
  void net_event(IgnisScriptContext* c, uint32_t kind, uint32_t id, IgnisEntity e) const { if (net_event_) net_event_(c, kind, id, e); }
  void net_step(IgnisScriptContext* c, IgnisEntity e, const uint8_t* in, uint32_t n, float dt) const { if (net_step_) net_step_(c, e, in, n, dt); }
  bool has_p2p_step() const { return p2p_step_ != nullptr; }
  bool has_p2p_checksum() const { return p2p_checksum_ != nullptr; }
  bool has_p2p_state() const { return p2p_save_ && p2p_load_; }
  void p2p_step(IgnisScriptContext* c, uint32_t f, const IgnisP2PInput* in, uint32_t n) const { if (p2p_step_) p2p_step_(c, f, in, n); }
  uint64_t p2p_checksum(IgnisScriptContext* c) const { return p2p_checksum_ ? p2p_checksum_(c) : 0; }
  uint32_t p2p_save(IgnisScriptContext* c, uint8_t* out, uint32_t cap) const { return p2p_save_ ? p2p_save_(c, out, cap) : 0; }
  void p2p_load(IgnisScriptContext* c, const uint8_t* d, uint32_t n) const { if (p2p_load_) p2p_load_(c, d, n); }
  void p2p_event(IgnisScriptContext* c, uint32_t kind, uint32_t slot, uint32_t value) const { if (p2p_event_) p2p_event_(c, kind, slot, value); }

private:
  ScriptModule() = default;
  void* handle_ = nullptr;
  std::string copy_path_;
  int (*start_)(IgnisScriptContext*) = nullptr;
  void (*update_)(IgnisScriptContext*) = nullptr;
  void (*stop_)(IgnisScriptContext*) = nullptr;
  uint32_t (*ai_action_)(IgnisScriptContext*, const IgnisAiAction*) = nullptr;
  void (*net_rpc_)(IgnisScriptContext*, const char*, uint32_t, const uint8_t*, uint32_t) = nullptr;
  void (*net_event_)(IgnisScriptContext*, uint32_t, uint32_t, IgnisEntity) = nullptr;
  void (*net_step_)(IgnisScriptContext*, IgnisEntity, const uint8_t*, uint32_t, float) = nullptr;
  void (*p2p_step_)(IgnisScriptContext*, uint32_t, const IgnisP2PInput*, uint32_t) = nullptr;
  uint64_t (*p2p_checksum_)(IgnisScriptContext*) = nullptr;
  uint32_t (*p2p_save_)(IgnisScriptContext*, uint8_t*, uint32_t) = nullptr;
  void (*p2p_load_)(IgnisScriptContext*, const uint8_t*, uint32_t) = nullptr;
  void (*p2p_event_)(IgnisScriptContext*, uint32_t, uint32_t, uint32_t) = nullptr;
};

class ScriptRuntime {
public:
  // `world` must outlive the runtime. Registers the core components and creates the camera entity (Transform + Camera at
  // (0, 2, 6) looking at the origin).
  ScriptRuntime(IgnisWorld* world, const IgnisHost& host);
  ~ScriptRuntime();
  ScriptRuntime(const ScriptRuntime&) = delete;
  ScriptRuntime& operator=(const ScriptRuntime&) = delete;

  // Loads `path` and calls its start. False (with *error) if it cannot be loaded or start returned nonzero.
  bool load(const std::string& path, std::string* error);
  // Calls update with the given frame data; with hot reload on it first checks the file (about every quarter second).
  // `pointer` (optional; x, y, wheel, buttons, viewport size, inside): the runtime fills pressed / released from the previous update's buttons.
  void update(float dt, const IgnisInput& input, const IgnisPointer* pointer = nullptr);
  // Runs an AI `action` node in the plugin (ignis_script_ai_action); 0 (failure) when there is no plugin or it has no such export. Safe to call from the host's own update.
  uint32_t ai_action(const IgnisAiAction& a) { return module_ ? module_->ai_action(&ctx_, &a) : 0; }
  // Multiplayer callbacks into the plugin (ignis_script_net_*); no-ops without a plugin or when it lacks the export.
  void net_rpc(const char* name, uint32_t from, const uint8_t* d, uint32_t n) { if (module_) module_->net_rpc(&ctx_, name, from, d, n); }
  void net_event(uint32_t kind, uint32_t id, IgnisEntity e) { if (module_) module_->net_event(&ctx_, kind, id, e); }
  void net_step(IgnisEntity e, const uint8_t* in, uint32_t n, float dt) { if (module_) module_->net_step(&ctx_, e, in, n, dt); }
  // Lockstep callbacks into the plugin (ignis_script_p2p_*); no-ops without a plugin or when it lacks the export.
  bool has_p2p_state() const { return module_ && module_->has_p2p_state(); }
  bool has_p2p_checksum() const { return module_ && module_->has_p2p_checksum(); }
  void p2p_step(uint32_t f, const IgnisP2PInput* in, uint32_t n) { if (module_) module_->p2p_step(&ctx_, f, in, n); }
  uint64_t p2p_checksum() { return module_ ? module_->p2p_checksum(&ctx_) : 0; }
  uint32_t p2p_save(uint8_t* out, uint32_t cap) { return module_ ? module_->p2p_save(&ctx_, out, cap) : 0; }
  void p2p_load(const uint8_t* d, uint32_t n) { if (module_) module_->p2p_load(&ctx_, d, n); }
  void p2p_event(uint32_t kind, uint32_t slot, uint32_t value) { if (module_) module_->p2p_event(&ctx_, kind, slot, value); }
  // Calls stop and unloads; stops the visual scripts.
  void shutdown();
  // The world's ScriptGraph components, run after the plugin's update every frame (with or without a plugin). Set its base folder
  // (where ScriptGraph.file is looked up) before the first update.
  GraphSystem& graphs() { return graphs_; }

  bool running() const { return module_ != nullptr; }
  IgnisScriptContext& context() { return ctx_; }
  const IgnisScriptContext& context() const { return ctx_; }
  void set_hot_reload(bool on) { hot_reload_ = on; }
  uint32_t reload_count() const { return reloads_; }
  const std::string& last_error() const { return last_error_; }

private:
  bool try_reload();
  GraphSystem graphs_;
  IgnisApi api_{};
  IgnisHost host_{};
  IgnisScriptContext ctx_{};
  std::unique_ptr<ScriptModule> module_;
  std::string path_, last_error_;
  long long stamp_ = 0;
  double since_poll_ = 0;
  bool hot_reload_ = true;
  uint32_t reloads_ = 0;
  uint32_t prev_buttons_ = 0;
};

}  // namespace ignis
