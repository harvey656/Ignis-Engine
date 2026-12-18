// Runs the ScriptGraph components of a world (docs/VISUAL_SCRIPTING.md): one sg::Instance per entity, Start on its first frame, then Update
// every frame; trigger overlaps fire TriggerEnter / TriggerExit on the trigger's graph. Graph files are loaded relative to a base folder,
// compiled once per file and reloaded when they change (a file with errors keeps the last good version running).
//
// The engine's nodes (transforms, entities, input, physics, characters, audio, effects, UI, sky) are registered by register_engine_nodes() and
// work through the script ABI (IgnisScriptContext), so they behave the same in ignis_run and in the editor's Play.
#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "ignis/script.h"
#include "script_graph/script_graph.h"

namespace ignis {

// Adds the engine's node types to the script graph library (idempotent). GraphSystem calls it; tools listing nodes call it too.
void register_engine_nodes();

class GraphSystem {
public:
  GraphSystem();
  ~GraphSystem();
  GraphSystem(const GraphSystem&) = delete;
  GraphSystem& operator=(const GraphSystem&) = delete;

  void set_base_dir(const std::string& dir) { base_dir_ = dir; }
  const std::string& base_dir() const { return base_dir_; }
  void set_hot_reload(bool on) { hot_reload_ = on; }

  // Starts new instances, drops those whose entity or component went away, delivers trigger events, advances every graph by ctx.dt.
  void update(IgnisScriptContext& ctx);
  // Fires custom event `name` on every running graph (`target` valid: only that entity's). Returns how many graphs have the event.
  uint32_t send(IgnisScriptContext& ctx, IgnisEntity target, const std::string& name, const std::vector<sg::Value>& args = {});
  void clear();   // drops every instance (no events fire)

  size_t instance_count() const { return instances_.size(); }
  uint32_t reload_count() const { return reloads_; }
  // The instance running on `e` (null if none), for tests and the editor's debugger.
  sg::Instance* instance(IgnisEntity e);
  // The entities running the graph file `path` (compared as files, so relative and absolute spellings match), for the editor's debugger.
  std::vector<IgnisEntity> running(const std::string& path) const;
  // Every line the graphs logged (Print, runtime and compile errors), oldest first; the last 256.
  const std::vector<std::string>& log() const { return log_; }

  // Encoding of entities in sg::Value (Type::Entity): 0 is "none" (graphs read it as their own entity where a node says so).
  static uint64_t pack(IgnisEntity e);
  static IgnisEntity unpack(uint64_t v);

  struct Host;   // what the engine nodes see (sg::Instance::host)

private:
  struct File {
    std::string path;                         // as resolved
    std::shared_ptr<const sg::Program> prog;  // the last good version (null: never compiled)
    long long stamp = 0;
    bool failed = false;                      // the latest load / compile failed
  };
  struct Running {
    std::string file;                         // ScriptGraph.file it was started from
    std::shared_ptr<const sg::Program> prog;
    std::unique_ptr<sg::Instance> inst;
    bool started = false;
  };
  File* file(IgnisScriptContext& ctx, const std::string& name);
  void poll_files(IgnisScriptContext& ctx);
  void add_log(IgnisScriptContext& ctx, const std::string& line);
  std::string resolve(const std::string& name) const;

  std::string base_dir_;
  bool hot_reload_ = true;
  double since_poll_ = 0;
  uint32_t reloads_ = 0;
  std::map<std::string, File> files_;          // by ScriptGraph.file
  std::map<uint64_t, Running> instances_;      // by packed entity
  std::vector<std::string> log_;
  std::unique_ptr<Host> host_;
};

}  // namespace ignis
