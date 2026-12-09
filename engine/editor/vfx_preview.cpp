#include "editor/vfx_preview.h"

#include <cmath>
#include <cstring>

namespace ignis::editor {

VfxPreview::VfxPreview(Document& doc, audio::Engine* engine, audio::SoundBank* bank) : doc_(doc), engine_(engine), bank_(bank) {}

const std::string& VfxPreview::last_error() const {
  static const std::string none;
  return host_ && host_->vfx ? host_->vfx->system.last_error() : none;
}

void VfxPreview::sync() {
  if (started_ && !doc_.locked()) { host_.reset(); started_ = false; }  // the session ended under us (Simulate, animation preview)
}

bool VfxPreview::start() {
  sync();
  if (started_) return true;
  if (!available()) return false;
  doc_.begin_simulation(true);
  host_ = std::make_unique<HostState>();
  host_->assets = &doc_.assets;
  VfxHost& v = host_attach_vfx(*host_, doc_.world);
  v.system.collide_world = false;  // no physics world while previewing
  if (wind_) v.system.wind = [w = wind_](const float p[3], float out[3]) { w->sample(p[0], p[1], p[2], out); };
  if (engine_ && bank_) {
    audio::Engine* e = engine_;
    audio::SoundBank* b = bank_;
    v.sounds.play = [e, b](const std::string& sound, const float pos[3], float volume_db) {
      audio::PlayOverrides ov;
      ov.volume = std::pow(10.f, volume_db / 20.f);
      ov.spatial = 1;
      audio::PlayParams p;
      std::string err;
      if (!b->prepare(sound, &p, ov, &err)) return;
      std::memcpy(p.pos, pos, sizeof p.pos);
      e->play(p, &err);
    };
  }
  meshes_ = doc_.assets.meshes.size();
  materials_ = doc_.assets.materials.size();
  started_ = true;
  paused_ = false;
  doc_.update();
  return true;
}

void VfxPreview::stop() {
  sync();
  if (!started_) return;
  host_.reset();
  started_ = false;
  doc_.end_simulation();
}

void VfxPreview::tick(float dt) {
  sync();
  if (!started_ || paused_) return;
  doc_.update();   // transform propagation (emitters follow their entities)
  host_->vfx->update(std::min(dt, 1.f / 10.f) * speed_);
}

const ParticleFrame* VfxPreview::build(const Mat4& view, float dt) {
  sync();
  if (!started_) return nullptr;
  host_->vfx->build(view, &doc_.assets, paused_ ? 0.f : dt * speed_);
  if (doc_.assets.meshes.size() != meshes_ || doc_.assets.materials.size() != materials_) {  // sprites / particle meshes were loaded
    while (doc_.mesh_names.size() < doc_.assets.meshes.size()) doc_.mesh_names.push_back("(particle) mesh " + std::to_string(doc_.mesh_names.size()));
    meshes_ = doc_.assets.meshes.size();
    materials_ = doc_.assets.materials.size();
    doc_.assets_changed();
  }
  return &host_->vfx->frame;
}

static void for_emitters(Document& d, uint64_t uid, const std::function<void(vfx::ParticleEmitter&)>& fn) {
  if (uid) {
    if (auto* c = d.world.get<vfx::ParticleEmitter>(d.find(uid))) fn(*c);
    return;
  }
  d.world.each<vfx::ParticleEmitter>([&](Entity, vfx::ParticleEmitter& c) { fn(c); });
}

bool VfxPreview::restart(uint64_t uid) {
  sync();
  if (!started_) return false;
  for_emitters(doc_, uid, [](vfx::ParticleEmitter& c) { c.play = 1; c.stop = 0; });
  return true;
}

bool VfxPreview::burst(uint64_t uid, uint32_t count) {
  if (!started_) return false;
  for_emitters(doc_, uid, [count](vfx::ParticleEmitter& c) { c.burst = count; c.burst_emitter[0] = 0; });
  return true;
}

bool VfxPreview::stop_emitting(uint64_t uid) {
  if (!started_) return false;
  for_emitters(doc_, uid, [](vfx::ParticleEmitter& c) { c.stop = 1; });
  return true;
}

void VfxPreview::reload_effects() {
  if (!started_) return;
  host_->vfx->library.reload();
  restart(0);
}

}  // namespace ignis::editor
