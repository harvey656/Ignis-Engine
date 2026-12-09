#include "vfx/vfx_scene.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace ignis::vfx {
namespace {
uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }
uint64_t seed_for(Entity e) {
  uint64_t z = key_of(e) + 0x9E3779B97F4A7C15ull;
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return (z ^ (z >> 31)) | 1ull;
}
}  // namespace

VfxComponents register_vfx_components(World& world, SceneSchema& schema) {
  VfxComponents c{};
  c.emitter = schema.add<ParticleEmitter>(world, "ParticleEmitter",
                                          {{"effect", FieldType::String, offsetof(ParticleEmitter, effect), uint32_t(sizeof(ParticleEmitter::effect))},
                                           {"time_scale", FieldType::F32, offsetof(ParticleEmitter, time_scale)},
                                           {"rate_scale", FieldType::F32, offsetof(ParticleEmitter, rate_scale)},
                                           {"tint", FieldType::F32, offsetof(ParticleEmitter, tint), 4},
                                           {"seed", FieldType::U32, offsetof(ParticleEmitter, seed)},
                                           {"paused", FieldType::U32, offsetof(ParticleEmitter, paused)},
                                           {"no_autoplay", FieldType::U32, offsetof(ParticleEmitter, no_autoplay)},
                                           {"play", FieldType::U32, offsetof(ParticleEmitter, play)},
                                           {"stop", FieldType::U32, offsetof(ParticleEmitter, stop)},
                                           {"burst", FieldType::U32, offsetof(ParticleEmitter, burst)},
                                           {"burst_emitter", FieldType::String, offsetof(ParticleEmitter, burst_emitter), uint32_t(sizeof(ParticleEmitter::burst_emitter))}});
  return c;
}

std::shared_ptr<const EffectDef> VfxLibrary::get(const std::string& path, std::string* err) {
  if (auto it = files_.find(path); it != files_.end()) return it->second;
  try {
    auto def = std::make_shared<EffectDef>(load_effect(path));
    files_[path] = def;
    return def;
  } catch (const std::exception& e) {
    if (err) *err = e.what();
    return nullptr;
  }
}

void VfxLibrary::add(const std::string& name, EffectDef def) {
  def.finalize();
  files_[name] = std::make_shared<EffectDef>(std::move(def));
}

bool PhysicsQuery::raycast(const float origin[3], const float dir[3], float max_distance, uint32_t mask, CollisionHit* hit) const {
  RayHit h;
  if (!physics_.raycast(world_, origin, dir, max_distance, &h, mask)) return false;
  hit->distance = h.distance;
  for (int i = 0; i < 3; ++i) {
    hit->point[i] = h.point[i];
    hit->normal[i] = h.normal[i];
  }
  return true;
}

VfxSystem::VfxSystem(World& world, VfxLibrary& library, PhysicsWorld* physics) : world_(world), lib_(library) {
  if (physics) query_ = std::make_unique<PhysicsQuery>(*physics, world);
}

EffectHandle VfxSystem::spawn(const std::shared_ptr<const EffectDef>& def, const Mat4& world, uint64_t seed) {
  if (!def) return 0;
  const EffectHandle h = next_handle_++;
  OneShot& o = oneshots_[h];
  o.inst = std::make_unique<EffectInstance>(def, seed ? seed : (0x51ED270B0B8Aull * h) | 1ull, world);
  o.target = world;
  return h;
}

EffectHandle VfxSystem::spawn(const std::string& path, const Mat4& world, uint64_t seed) {
  std::string err;
  auto def = lib_.get(path, &err);
  if (!def) {
    error_ = err;
    return 0;
  }
  return spawn(def, world, seed);
}

void VfxSystem::move(EffectHandle h, const Mat4& world) {
  if (auto it = oneshots_.find(h); it != oneshots_.end()) it->second.target = world;
}
void VfxSystem::stop(EffectHandle h) {
  if (auto it = oneshots_.find(h); it != oneshots_.end()) it->second.inst->stop();
}
void VfxSystem::burst(EffectHandle h, const std::string& emitter, uint32_t count) {
  auto it = oneshots_.find(h);
  if (it == oneshots_.end()) return;
  EffectInstance& in = *it->second.inst;
  if (emitter.empty()) {
    for (size_t i = 0; i < in.emitter_count(); ++i) in.burst(i, count);
  } else if (const int i = in.def().find(emitter); i >= 0) in.burst(size_t(i), count);
}

void VfxSystem::clear() {
  states_.clear();
  oneshots_.clear();
}

void VfxSystem::update(float dt) {
  // ---- component-driven instances ----
  std::unordered_map<uint64_t, bool> seen;
  world_.each<ParticleEmitter, WorldMatrix>([&](Entity e, ParticleEmitter& c, WorldMatrix& wm) {
    const uint64_t key = key_of(e);
    seen[key] = true;
    if (c.effect[0] == 0) {
      states_.erase(key);
      c.playing = c.alive = 0;
      return;
    }
    State& st = states_[key];
    if (!st.inst || st.path != c.effect) {
      std::string err;
      auto def = lib_.get(c.effect, &err);
      if (!def) {
        error_ = err;
        states_.erase(key);
        c.playing = c.alive = 0;
        return;
      }
      st.inst = std::make_unique<EffectInstance>(def, c.seed ? c.seed : seed_for(e), wm.m);
      st.path = c.effect;
      st.entity = e;
      st.active = !c.no_autoplay;
    }
    EffectInstance& in = *st.inst;
    if (c.play) {
      in.play();
      in.teleport(wm.m);
      st.active = true;
      c.play = 0;
    }
    if (c.stop) {
      in.stop();
      c.stop = 0;
    }
    if (c.burst) {
      const int idx = c.burst_emitter[0] ? in.def().find(c.burst_emitter) : -1;
      if (idx >= 0) in.burst(size_t(idx), c.burst);
      else if (!c.burst_emitter[0])
        for (size_t i = 0; i < in.emitter_count(); ++i) in.burst(i, c.burst);
      c.burst = 0;
    }
    if (wind) wind(&wm.m.m[12], in.wind);
    in.rate_scale = c.rate_scale;
    std::memcpy(in.tint, c.tint, sizeof(in.tint));
    if (st.active && !c.paused) in.update(dt * c.time_scale, wm.m, collide_world ? query_.get() : nullptr);
    else in.teleport(wm.m);
    c.playing = st.active && !in.finished() ? 1u : 0u;
    c.alive = in.alive();
  });
  for (auto it = states_.begin(); it != states_.end();) {
    if (!seen.count(it->first)) it = states_.erase(it);
    else ++it;
  }
  // ---- spawned effects ----
  for (auto it = oneshots_.begin(); it != oneshots_.end();) {
    if (wind) wind(&it->second.target.m[12], it->second.inst->wind);
    it->second.inst->update(dt, it->second.target, collide_world ? query_.get() : nullptr);
    if (it->second.inst->finished() && it->second.inst->events().empty()) it = oneshots_.erase(it);
    else ++it;
  }
  // ---- events ----
  auto drain = [&](EffectInstance& in, const Item& item) {
    if (on_event)
      for (const Event& ev : in.events()) on_event(item, ev);
    in.clear_events();
  };
  world_.each<ParticleEmitter, WorldMatrix>([&](Entity e, ParticleEmitter& c, WorldMatrix&) {
    auto it = states_.find(key_of(e));
    if (it != states_.end() && it->second.inst) drain(*it->second.inst, Item{it->second.inst.get(), e, 0, &c});
  });
  for (auto& [h, o] : oneshots_) drain(*o.inst, Item{o.inst.get(), Entity{}, h, nullptr});
  // a finished one-shot whose events were just delivered can go now
  for (auto it = oneshots_.begin(); it != oneshots_.end();) {
    if (it->second.inst->finished()) it = oneshots_.erase(it);
    else ++it;
  }
}

void VfxSystem::each(const std::function<void(const Item&)>& fn) const {
  world_.each<ParticleEmitter, WorldMatrix>([&](Entity e, ParticleEmitter& c, WorldMatrix&) {
    auto it = states_.find(key_of(e));
    if (it != states_.end() && it->second.inst) fn(Item{it->second.inst.get(), e, 0, &c});
  });
  for (const auto& [h, o] : oneshots_) fn(Item{o.inst.get(), Entity{}, h, nullptr});
}

EffectInstance* VfxSystem::instance_of(Entity e) const {
  auto it = states_.find(key_of(e));
  return it == states_.end() ? nullptr : it->second.inst.get();
}

uint32_t VfxSystem::particle_count() const {
  uint32_t n = 0;
  for (const auto& [k, s] : states_) n += s.inst ? s.inst->alive() : 0;
  for (const auto& [h, o] : oneshots_) n += o.inst->alive();
  return n;
}

void SoundHooks::handle(const VfxSystem::Item& item, const Event& ev) {
  if (!play || !item.instance) return;
  const EffectDef& def = item.instance->def();
  if (ev.emitter >= def.emitters.size()) return;
  const auto& hooks = def.emitters[ev.emitter].sounds;
  for (size_t h = 0; h < hooks.size(); ++h) {
    const SoundHook& k = hooks[h];
    if (k.on != ev.kind || k.sound.empty() || started_ >= max_per_tick) continue;
    if (ev.kind == EventKind::Collision && ev.speed < k.min_speed) continue;
    const uint64_t key = (uint64_t(reinterpret_cast<uintptr_t>(item.instance)) * 0x9E3779B97F4A7C15ull) ^ (uint64_t(ev.emitter) << 8) ^ uint64_t(h);
    auto it = last_.find(key);
    if (it != last_.end() && clock_ - it->second < double(k.min_interval)) continue;
    if (k.probability < 1.f) {  // deterministic roll from the particle's identity and the clock
      uint64_t x = key ^ (uint64_t(ev.id) * 0xD6E8FEB86659FD93ull) ^ uint64_t(clock_ * 1000.0);
      x ^= x >> 32; x *= 0x9E3779B97F4A7C15ull; x ^= x >> 29;
      if (float(double(x >> 40) / double(1u << 24)) >= k.probability) continue;
    }
    last_[key] = clock_;
    ++started_;
    ++total_;
    play(k.sound, ev.pos, k.volume_db);
  }
}

void SoundHooks::prune() {
  for (auto it = last_.begin(); it != last_.end();) {
    if (clock_ - it->second > 10.0) it = last_.erase(it);
    else ++it;
  }
  prune_at_ = clock_ + 30.0;
}

}  // namespace ignis::vfx
