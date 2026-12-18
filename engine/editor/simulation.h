// Play-in-editor: runs physics, animation and (optionally) a script plugin on the document's live World. Constructing it locks the document and
// remembers the scene; destroying it shuts the script down and restores the scene exactly (Document::begin_simulation / end_simulation).
#pragma once
#include <memory>
#include <string>

#include "editor/document.h"
#include "ignis/script.h"
#include "physics/character.h"
#include "script/script_host.h"
#include "script/script_runtime.h"

namespace ignis::editor {

class Simulation {
public:
  // `audio`: the editor's shared engine (and sound bank): sources in the scene sound while the simulation runs and the script's audio calls work. nullptr: silent.
  explicit Simulation(Document& doc, audio::Engine* audio = nullptr, audio::SoundBank* bank = nullptr);
  ~Simulation();
  Simulation(const Simulation&) = delete;
  Simulation& operator=(const Simulation&) = delete;

  // Loads a script plugin (include/ignis/script.h) that then runs every tick on the document's world. The plugin may create entities, meshes,
  // materials, load glTF files and add physics bodies; all of that disappears (the entities) or stays harmlessly in the asset tables (the meshes) at Stop.
  bool start_script(const std::string& path, std::string* error);
  // Where ScriptGraph.file is looked up (the project folder). The scene's ScriptGraph components run while the simulation plays, with or
  // without a plugin (call before the first tick).
  void set_graph_base_dir(const std::string& dir);
  GraphSystem* graphs() { return rt_ ? &rt_->graphs() : nullptr; }
  // Script update, animation, physics (fixed sub-steps), transform propagation. dt is clamped to the longest frame, then scaled by the time scale.
  void tick(float dt, const IgnisInput& input, const IgnisPointer* pointer = nullptr);
  // The project's timing (Project Settings > Engine); takes effect at the next tick.
  struct Timing {
    float physics_hz = 120.f;
    int max_physics_steps = 8;
    float time_scale = 1.f;
    float max_frame_time = 0.05f;
  };
  void set_timing(const Timing& t);
  const Timing& timing() const { return timing_; }
  // Exactly one fixed physics step (the script runs once, too).
  void step(const IgnisInput& input, const IgnisPointer* pointer = nullptr);

  PhysicsWorld& physics() { return host_.physics; }
  // The editor's terrain system, for the script's terrain_height / terrain_raycast queries (not owned).
  void set_terrain(terrain::TerrainSystem* t) { host_.terrain = t; }
  void set_sky(sky::SkySystem* s) { host_.sky = s; }
  void set_gi(GiSystem* g) { host_.gi = g; }
  // The project's input actions with the viewport's key states (not owned): the script's input_action / input_key.
  void set_input(InputActionMap* m) { host_.input = m; }
  // The editor's wind system (not owned): emitters with `wind` > 0 in the scene follow the scene's Wind entity while the simulation runs.
  void set_wind(terrain::WindSystem* w);
  // The editor's navigation system (not owned): NavAgent components walk while the simulation runs; scripts get the nav_* queries.
  void set_nav(nav::NavSystem* n) { host_.nav = n; }
  // The editor's AI system (not owned): AIAgent trees run while the simulation plays (before the nav update, so destinations apply the same frame); scripts get the ai_* functions
  // and their `ignis_script_ai_action` runs the tree's custom action nodes.
  void set_ai(ai::AISystem* a);
  // A multiplayer session on the document's world (not owned; it must be destroyed before the simulation): scripts get the net_* functions and its events / RPCs.
  // Call before start_script so a script's `start` can register RPCs and enable prediction.
  void set_net(net::NetSession* s) { host_.net = s; }
  // A peer-to-peer lockstep session (not owned; it must be destroyed before the simulation): scripts get the p2p_* functions and the match drives their ignis_script_p2p_*.
  // Call before start_script.
  void set_p2p(net::P2PSession* s) { host_.p2p = s; }
  bool has_script() const { return rt_ && rt_->running(); }   // a plugin is loaded
  bool quit_requested() const { return host_.quit; }  // the script asked to quit
  audio::AudioHost* audio() { return host_.audio.get(); }
  // Renderer data for the scene's particles, from the camera's view matrix (sprite textures load into the document's assets: the renderer is told to sync).
  const ParticleFrame* build_particles(const Mat4& view, float dt);
  VfxHost* vfx() { return host_.vfx.get(); }   // plays the scene's ParticleEmitter components while the simulation runs
  uint64_t ticks() const { return ticks_; }
  uint32_t script_reloads() const { return rt_ ? rt_->reload_count() : 0; }

private:
  void finish_tick();
  bool ensure_runtime();
  void run(float dt, const IgnisInput& input, const IgnisPointer* pointer);
  Timing timing_;
  void sync_assets();
  Document& doc_;
  HostState host_;
  CharacterSystem characters_;
  IgnisWorld* cworld_ = nullptr;
  std::unique_ptr<ScriptRuntime> rt_;
  std::string graph_dir_;
  size_t meshes_at_start_ = 0, materials_at_start_ = 0;
  uint64_t ticks_ = 0;
  float last_dt_ = 1.f / 60.f;
};

}  // namespace ignis::editor
