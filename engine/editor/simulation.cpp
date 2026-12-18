#include "editor/simulation.h"

#include <algorithm>
#include <cmath>

#include "script_graph/graph_component.h"

namespace ignis::editor {

Simulation::Simulation(Document& doc, audio::Engine* audio, audio::SoundBank* bank) : doc_(doc) {
  doc_.begin_simulation();
  if (audio && bank) host_.audio = std::make_unique<audio::AudioHost>(doc_.world, &host_.physics, *audio, *bank);
  host_.assets = &doc_.assets;
  host_attach_vfx(host_, doc_.world);
  meshes_at_start_ = doc_.assets.meshes.size();
  materials_at_start_ = doc_.assets.materials.size();
}

Simulation::~Simulation() {
  if (host_.ai) { host_.ai->set_fallback(ai::ActionFn{}); host_.ai = nullptr; }   // the fallback points into rt_
  if (host_.audio) host_.audio->system.stop_all();
  if (rt_) rt_->shutdown();
  rt_.reset();
  if (cworld_) ignis_world_destroy(cworld_);  // a view: the world belongs to the document
  doc_.end_simulation();
}

bool Simulation::ensure_runtime() {
  if (rt_) return true;
  cworld_ = wrap_world(doc_.world, doc_.schema, doc_.core);
  if (!cworld_) return false;
  host_.cworld = cworld_;
  IgnisHost host{};
  fill_host(host, host_);
  rt_ = std::make_unique<ScriptRuntime>(cworld_, host);
  rt_->graphs().set_base_dir(graph_dir_);
  if (host_.net) host_bridge_net(host_, *host_.net, *rt_);   // before the script's start: it registers RPCs there
  if (host_.p2p) host_bridge_p2p(host_, *host_.p2p, *rt_);
  return true;
}

void Simulation::set_graph_base_dir(const std::string& dir) {
  graph_dir_ = dir;
  if (rt_) rt_->graphs().set_base_dir(dir);
}

bool Simulation::start_script(const std::string& path, std::string* error) {
  if (!ensure_runtime()) { if (error) *error = "cannot create the script world"; return false; }
  std::string err;
  if (!rt_->load(path, &err)) {
    if (error) *error = err;
    return false;   // the runtime stays for the scene's ScriptGraph components
  }
  if (host_.ai) host_bridge_ai(host_, *host_.ai, *rt_);
  finish_tick();  // the script's start may have made entities and meshes
  return true;
}

void Simulation::set_ai(ai::AISystem* a) {
  host_.ai = a;
  if (a && rt_) host_bridge_ai(host_, *a, *rt_);
}

void Simulation::finish_tick() {
  doc_.update();
  if (host_.vfx) host_.vfx->update(last_dt_);
  if (host_.audio) host_.audio->update(last_dt_);
  sync_assets();
  doc_.drop_dead_entities();  // a script may have destroyed some of the document's entities
}

// A script (or a particle effect) may have appended meshes and materials: keep the editor's name list parallel and tell the renderer to sync.
void Simulation::sync_assets() {
  while (doc_.mesh_names.size() < doc_.assets.meshes.size()) doc_.mesh_names.push_back("(script) mesh " + std::to_string(doc_.mesh_names.size()));
  if (doc_.assets.meshes.size() != meshes_at_start_ || doc_.assets.materials.size() != materials_at_start_) {
    meshes_at_start_ = doc_.assets.meshes.size();
    materials_at_start_ = doc_.assets.materials.size();
    doc_.assets_changed();
  }
}

const ParticleFrame* Simulation::build_particles(const Mat4& view, float dt) {
  if (!host_.vfx) return nullptr;
  host_.vfx->build(view, &doc_.assets, dt);
  sync_assets();
  return &host_.vfx->frame;
}

void Simulation::set_timing(const Timing& t) {
  timing_ = t;
  timing_.physics_hz = std::clamp(std::isfinite(t.physics_hz) ? t.physics_hz : 120.f, 10.f, 1000.f);
  timing_.max_physics_steps = std::clamp(t.max_physics_steps, 1, 64);
  timing_.time_scale = std::clamp(std::isfinite(t.time_scale) ? t.time_scale : 1.f, 0.f, 100.f);
  timing_.max_frame_time = std::clamp(std::isfinite(t.max_frame_time) ? t.max_frame_time : 0.05f, 0.005f, 1.f);
  host_.physics.settings.fixed_dt = 1.f / timing_.physics_hz;
  host_.physics.settings.max_steps = timing_.max_physics_steps;
}

void Simulation::tick(float dt, const IgnisInput& input, const IgnisPointer* pointer) {
  run(std::min(std::max(dt, 0.f), timing_.max_frame_time) * timing_.time_scale, input, pointer);
}

void Simulation::run(float dt, const IgnisInput& input, const IgnisPointer* pointer) {
  last_dt_ = dt;
  if (!rt_) {   // visual scripts need the runtime even without a plugin
    bool graphs = false;
    doc_.world.each<ScriptGraph>([&](Entity, ScriptGraph& g) { graphs |= g.enabled && g.file[0]; });
    if (graphs) ensure_runtime();
  }
  if (rt_) rt_->update(dt, input, pointer);
#ifdef IGNIS_WITH_ASSETS
  host_.anims.update(doc_.world, dt);
  for (HostState::Model& m : host_.models) if (m.graph) m.graph->update(doc_.world, dt);
#endif
  host_.ik.apply(doc_.world);
  if (host_.ai) host_.ai->update(doc_.world, dt, ai::AIInputs{host_.nav, &host_.physics});
  if (host_.nav) host_.nav->update(doc_.world, dt, nav::NavInputs{host_.terrain, &host_.physics});   // agents walk before the physics step sees them
  host_.mesh_colliders.update(doc_.world, doc_.assets, host_.physics);
  host_.physics.update(doc_.world, dt);
  characters_.update(doc_.world, host_.physics, dt);   // characters move against the bodies where the step left them
  ++ticks_;
  finish_tick();
}

void Simulation::step(const IgnisInput& input, const IgnisPointer* pointer) {
  run(host_.physics.settings.fixed_dt, input, pointer);
}

void Simulation::set_wind(terrain::WindSystem* w) {
  if (host_.vfx) host_.vfx->system.wind = w ? std::function<void(const float[3], float[3])>([w](const float p[3], float out[3]) { w->sample(p[0], p[1], p[2], out); }) : nullptr;
}

}  // namespace ignis::editor
