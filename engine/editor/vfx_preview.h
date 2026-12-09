// Particle preview for the editor: plays the scene's ParticleEmitter components in the viewport without simulating physics or scripts. Starting it opens a
// Document::begin_simulation(true) session (the document is locked; emitter state fields written by the system would otherwise end up in the saved scene);
// stop() puts the scene back exactly. Sound hooks play through the editor's audio engine. Simulate plays the emitters too (Simulation::vfx()).
#pragma once
#include <memory>
#include <string>

#include "audio/engine.h"
#include "audio/sound.h"
#include "editor/document.h"
#include "script/script_host.h"

namespace ignis::editor {

class VfxPreview {
public:
  // `engine` / `bank`: the editor's shared audio (nullptr: silent).
  explicit VfxPreview(Document& doc, audio::Engine* engine = nullptr, audio::SoundBank* bank = nullptr);
  ~VfxPreview() { stop(); }
  VfxPreview(const VfxPreview&) = delete;
  VfxPreview& operator=(const VfxPreview&) = delete;

  bool available() const { return !doc_.simulating(); }   // not while Simulate runs
  bool active() { sync(); return started_; }   // false once something else ended the document's locked session
  bool start();      // locks the document and starts every emitter of the scene; false when unavailable
  void stop();       // restores the scene
  void set_paused(bool p) { paused_ = p; }
  bool paused() const { return paused_; }
  void set_speed(float s) { speed_ = s; }
  float speed() const { return speed_; }

  // Per-entity controls (start() first). They set the component's flags; the system consumes them on the next tick.
  bool restart(uint64_t uid);                  // 0 = every emitter in the scene
  bool burst(uint64_t uid, uint32_t count);    // from every emitter of the effect
  bool stop_emitting(uint64_t uid);
  uint32_t live_particles() const { return host_ && host_->vfx ? host_->vfx->system.particle_count() : 0; }
  uint32_t effect_count() const { return host_ && host_->vfx ? uint32_t(host_->vfx->system.instance_count()) : 0; }
  uint32_t sounds_played() const { return host_ && host_->vfx ? host_->vfx->sounds.played() : 0; }
  const std::string& last_error() const;

  // Advances the simulation (a no-op while paused / not started); then call build() with the viewport's view matrix.
  void tick(float dt);
  // The renderer data for this frame (nullptr when not started). Sprite textures are loaded into the document's assets on first use; assets_changed() is
  // called when they grew so the renderer syncs.
  const ParticleFrame* build(const Mat4& view, float dt);
  void reload_effects();   // files edited on disk are read again (running emitters restart)

  // The editor's wind system (not owned): emitters with `wind` > 0 follow the scene's Wind entity in the preview.
  void set_wind(terrain::WindSystem* w) { wind_ = w; }

private:
  terrain::WindSystem* wind_ = nullptr;
  void sync();
  Document& doc_;
  audio::Engine* engine_;
  audio::SoundBank* bank_;
  std::unique_ptr<HostState> host_;
  bool started_ = false, paused_ = false;
  float speed_ = 1.f;
  size_t meshes_ = 0, materials_ = 0;
};

}  // namespace ignis::editor
