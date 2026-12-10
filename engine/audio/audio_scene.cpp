#include "audio/audio_scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ignis::audio {
namespace {

uint64_t key_of(Entity e) { return (uint64_t(e.generation) << 32) | e.index; }
float len3(const float v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
void norm3(float v[3]) { const float l = len3(v); if (l > 1e-9f) { v[0] /= l; v[1] /= l; v[2] /= l; } }

}  // namespace

AudioComponents register_audio_components(World& world, SceneSchema& schema) {
  AudioComponents c{};
  c.source = schema.add<AudioSource>(world, "AudioSource",
                                     {{"sound", FieldType::String, offsetof(AudioSource, sound), uint32_t(sizeof(AudioSource::sound))},
                                      {"bus", FieldType::String, offsetof(AudioSource, bus), uint32_t(sizeof(AudioSource::bus))},
                                      {"volume_db", FieldType::F32, offsetof(AudioSource, volume_db)},
                                      {"pitch_semitones", FieldType::F32, offsetof(AudioSource, pitch_semitones)},
                                      {"loop", FieldType::U32, offsetof(AudioSource, loop)},
                                      {"flat", FieldType::U32, offsetof(AudioSource, flat)},
                                      {"min_distance", FieldType::F32, offsetof(AudioSource, min_distance)},
                                      {"max_distance", FieldType::F32, offsetof(AudioSource, max_distance)},
                                      {"play_on_start", FieldType::U32, offsetof(AudioSource, play_on_start)},
                                      {"play", FieldType::U32, offsetof(AudioSource, play)},
                                      {"no_occlusion", FieldType::U32, offsetof(AudioSource, no_occlusion)},
                                      {"stop", FieldType::U32, offsetof(AudioSource, stop)}});
  c.listener = schema.add<AudioListener>(world, "AudioListener", {{"disabled", FieldType::U32, offsetof(AudioListener, disabled)}});
  c.zone = schema.add<ReverbZone>(world, "ReverbZone",
                                  {{"shape", FieldType::U32, offsetof(ReverbZone, shape)},
                                   {"size", FieldType::F32, offsetof(ReverbZone, size), 3},
                                   {"blend_distance", FieldType::F32, offsetof(ReverbZone, blend_distance)},
                                   {"room_size", FieldType::F32, offsetof(ReverbZone, room_size)},
                                   {"decay_s", FieldType::F32, offsetof(ReverbZone, decay_s)},
                                   {"damping", FieldType::F32, offsetof(ReverbZone, damping)},
                                   {"predelay_ms", FieldType::F32, offsetof(ReverbZone, predelay_ms)},
                                   {"send", FieldType::F32, offsetof(ReverbZone, send)},
                                   {"wet_db", FieldType::F32, offsetof(ReverbZone, wet_db)},
                                   {"priority", FieldType::I32, offsetof(ReverbZone, priority)}});
  c.impact = schema.add<ImpactSound>(world, "ImpactSound",
                                     {{"sound", FieldType::String, offsetof(ImpactSound, sound), uint32_t(sizeof(ImpactSound::sound))},
                                      {"volume_db", FieldType::F32, offsetof(ImpactSound, volume_db)},
                                      {"min_impulse", FieldType::F32, offsetof(ImpactSound, min_impulse)},
                                      {"max_impulse", FieldType::F32, offsetof(ImpactSound, max_impulse)},
                                      {"cooldown_s", FieldType::F32, offsetof(ImpactSound, cooldown_s)}});
  return c;
}

float zone_weight(const ReverbZone& z, const Mat4& w, const float p[3]) {
  Mat4 inv = affine_inverse(w);
  const float lx = inv.m[0] * p[0] + inv.m[4] * p[1] + inv.m[8] * p[2] + inv.m[12];
  const float ly = inv.m[1] * p[0] + inv.m[5] * p[1] + inv.m[9] * p[2] + inv.m[13];
  const float lz = inv.m[2] * p[0] + inv.m[6] * p[1] + inv.m[10] * p[2] + inv.m[14];
  // distance to the zone's surface in world units (negative inside); the entity's uniform-ish scale is applied to the shape
  const float sx = len3(&w.m[0]), sy = len3(&w.m[4]), sz = len3(&w.m[8]);
  float outside;
  if (z.shape == uint32_t(ZoneShape::Sphere)) {
    const float r = z.size[0] * std::max({sx, sy, sz});
    const float d = std::sqrt(lx * lx * sx * sx + ly * ly * sy * sy + lz * lz * sz * sz);
    outside = d - r;
  } else {
    const float dx = std::fabs(lx) * sx - z.size[0] * sx, dy = std::fabs(ly) * sy - z.size[1] * sy, dz = std::fabs(lz) * sz - z.size[2] * sz;
    const float ox = std::max(dx, 0.f), oy = std::max(dy, 0.f), oz = std::max(dz, 0.f);
    const float out_d = std::sqrt(ox * ox + oy * oy + oz * oz);
    outside = out_d > 0.f ? out_d : std::max({dx, dy, dz});
  }
  if (outside <= 0.f) return 1.f;
  if (z.blend_distance <= 1e-4f || outside >= z.blend_distance) return 0.f;
  const float t = 1.f - outside / z.blend_distance;
  return t * t * (3.f - 2.f * t);  // smoothstep
}

AudioSystem::AudioSystem(Engine& engine, SoundBank& bank, World& world, PhysicsWorld* physics, const AudioSystemConfig& c)
    : cfg(c), engine_(engine), bank_(bank), world_(world), physics_(physics) {}

AudioSystem::~AudioSystem() { stop_all(); }

void AudioSystem::stop_all() {
  for (auto& [k, st] : states_)
    if (st.voice) engine_.stop(st.voice, 0.03f);
  states_.clear();
}

float AudioSystem::occlusion_of(Entity e) const {
  auto it = states_.find(key_of(e));
  return it == states_.end() ? 0.f : it->second.occlusion;
}
VoiceId AudioSystem::voice_of(Entity e) const {
  auto it = states_.find(key_of(e));
  return it == states_.end() ? 0 : it->second.voice;
}

void AudioSystem::update_zones(const Listener& l, float) {
  struct Z { float w; const ReverbZone* z; int prio; };
  std::vector<Z> zs;
  world_.each<ReverbZone, WorldMatrix>([&](Entity, ReverbZone& z, WorldMatrix& wm) {
    const float w = zone_weight(z, wm.m, l.pos);
    if (w > 0.f) zs.push_back({w, &z, z.priority});
  });
  std::stable_sort(zs.begin(), zs.end(), [](const Z& a, const Z& b) { return a.prio > b.prio; });
  float remaining = 1.f, size = 0, decay = 0, damp = 0, pre = 0, send = 0, wet = 0;
  for (const auto& z : zs) {  // priority order: each zone takes its weight out of what is left for the lower ones
    const float eff = z.w * remaining;
    remaining *= 1.f - z.w;
    size += eff * (z.z->room_size > 0.f ? z.z->room_size : 1.f); decay += eff * (z.z->decay_s > 0.f ? z.z->decay_s : 1.8f); damp += eff * z.z->damping; pre += eff * z.z->predelay_ms;
    send += eff * z.z->send; wet += eff * db_to_gain(z.z->wet_db);
  }
  // the rest belongs to "no zone": keep the reverb's current character (so a tail does not change shape while leaving) but no feed
  Graph& g = engine_.graph();
  const int fx = g.find("reverb_fx");
  if (fx >= 0 && !zs.empty()) {
    const float inside = 1.f - remaining;
    if (inside > 1e-3f) {
      Node* n = g.node(fx);
      n->set_param("size", size / inside);
      n->set_param("decay_s", decay / inside);
      n->set_param("damping", damp / inside);
      n->set_param("predelay_ms", pre / inside);
    }
  }
  const int bus = g.find("reverb_bus");
  if (bus >= 0) {
    const float w = wet + remaining * cfg.default_wet;
    g.node(bus)->set_param("gain_db", w > 1e-4f ? 20.f * std::log10(w) : -96.f);
  }
  send_ = send + remaining * cfg.default_send;
}

void AudioSystem::update(float dt) {
  time_ += double(dt);
  dt = std::max(dt, 1e-4f);

  // ---- listener ----
  Listener l = prev_listener_;
  bool found = false;
  world_.each<AudioListener, WorldMatrix>([&](Entity, AudioListener& a, WorldMatrix& wm) {
    if (found || a.disabled) return;
    found = true;
    const float* m = wm.m.m;
    l.pos[0] = m[12]; l.pos[1] = m[13]; l.pos[2] = m[14];
    l.fwd[0] = -m[8]; l.fwd[1] = -m[9]; l.fwd[2] = -m[10];
    l.up[0] = m[4]; l.up[1] = m[5]; l.up[2] = m[6];
  });
  if (!found && cfg.use_camera) {
    world_.each<Camera, WorldMatrix>([&](Entity, Camera&, WorldMatrix& wm) {
      if (found) return;
      found = true;
      const float* m = wm.m.m;
      l.pos[0] = m[12]; l.pos[1] = m[13]; l.pos[2] = m[14];
      l.fwd[0] = -m[8]; l.fwd[1] = -m[9]; l.fwd[2] = -m[10];
      l.up[0] = m[4]; l.up[1] = m[5]; l.up[2] = m[6];
    });
  }
  if (found) {
    norm3(l.fwd);
    norm3(l.up);
    if (have_prev_) {
      for (int i = 0; i < 3; ++i) l.vel[i] = (l.pos[i] - prev_listener_.pos[i]) / dt;
      if (len3(l.vel) > 200.f) l.vel[0] = l.vel[1] = l.vel[2] = 0.f;  // a teleport is not a speed
    }
    prev_listener_ = l;
    have_prev_ = true;
    engine_.set_listener(l);
  }

  update_zones(l, dt);

  // ---- sources ----
  std::vector<uint64_t> seen;
  world_.each<AudioSource, WorldMatrix>([&](Entity e, AudioSource& a, WorldMatrix& wm) {
    const uint64_t k = key_of(e);
    seen.push_back(k);
    State& st = states_[k];
    st.entity = e;
    const float pos[3] = {wm.m.m[12], wm.m.m[13], wm.m.m[14]};
    float vel[3] = {0, 0, 0};
    if (st.seen_pos) {
      for (int i = 0; i < 3; ++i) vel[i] = (pos[i] - st.pos[i]) / dt;
      if (len3(vel) > 200.f) vel[0] = vel[1] = vel[2] = 0.f;
    }
    std::memcpy(st.pos, pos, sizeof pos);
    st.seen_pos = true;

    if (clip_demand && a.sound[0]) {
      st.demand_timer += dt;
      if (st.demand_timer >= 0.25f) {
        st.demand_timer = 0.f;
        std::vector<std::string> clips;
        float range = 0.f;
        if (bank_.clip_paths(a.sound, &clips, &range)) {
          if (a.max_distance > 0.f) range = a.max_distance;
          const float d[3] = {pos[0] - l.pos[0], pos[1] - l.pos[1], pos[2] - l.pos[2]};
          const float dist = a.flat ? 0.f : len3(d);
          for (const std::string& c : clips) clip_demand(c, dist, range * 1.25f + 2.f);   // a little ahead of the hearing range
        }
      }
    }
    if (st.voice && !engine_.is_playing(st.voice)) st.voice = 0;
    if (a.stop) {
      a.stop = 0;
      if (st.voice) engine_.stop(st.voice, 0.05f);
      st.voice = 0;
    }
    bool want = false;
    if (a.play) { want = true; a.play = 0; }
    if (a.play_on_start && !st.started) want = true;
    st.started = true;
    if (want && a.sound[0]) {
      if (st.voice) engine_.stop(st.voice, 0.01f);
      PlayOverrides ov;
      ov.volume = db_to_gain(a.volume_db);
      ov.pitch = std::pow(2.f, a.pitch_semitones / 12.f);
      ov.loop = a.loop == 1 ? 1 : a.loop == 2 ? 0 : -1;
      ov.bus = a.bus[0] ? a.bus : nullptr;
      ov.spatial = a.flat ? 0 : 1;
      ov.min_distance = a.min_distance;
      ov.max_distance = a.max_distance;
      PlayParams p;
      std::string err;
      if (bank_.prepare(a.sound, &p, ov, &err)) {
        std::memcpy(p.pos, pos, sizeof pos);
        std::memcpy(p.vel, vel, sizeof vel);
        const auto def = bank_.get(a.sound);
        st.reverb_send = def ? def->reverb_send : 1.f;
        p.send = !a.flat ? send_ * st.reverb_send : 0.f;
        if (!a.flat && st.reverb_send > 0.f) p.send = std::max(p.send, 1e-4f);  // attach the send now so a later zone can raise it
        st.send = p.send;
        st.looping = p.loop;
        st.occlusion = st.target = 0.f;
        st.voice = engine_.play(p, &err);
        if (!st.voice) error_ = err;
      } else {
        error_ = err;
      }
    }
    a.playing = st.voice ? 1u : 0u;
    if (!st.voice || a.flat) return;

    VoiceUpdate u;
    u.mask = VoiceUpdate::Pos | VoiceUpdate::Vel;
    std::memcpy(u.pos, pos, sizeof pos);
    std::memcpy(u.vel, vel, sizeof vel);
    // occlusion: one ray from the listener to the emitter, staggered per source
    if (!a.no_occlusion && physics_ && found) {
      st.timer += dt;
      if (st.timer >= cfg.occlusion_interval_s) {
        st.timer = std::fmod(st.timer, std::max(cfg.occlusion_interval_s, 1e-3f));
        float dir[3] = {pos[0] - l.pos[0], pos[1] - l.pos[1], pos[2] - l.pos[2]};
        const float dist = len3(dir);
        bool blocked = false;
        if (dist > 0.25f) {
          RayHit h;
          if (physics_->raycast(world_, l.pos, dir, dist, &h, cfg.occlusion_mask)) blocked = h.entity != e && h.distance < dist - 0.05f;
        }
        st.target = blocked ? 1.f : 0.f;
      }
      const float k2 = 1.f - std::exp(-cfg.occlusion_speed * dt);
      const float next = st.occlusion + (st.target - st.occlusion) * k2;
      if (std::fabs(next - st.occlusion) > 1e-3f) {
        st.occlusion = next;
        u.mask |= VoiceUpdate::Occlusion;
        u.occlusion = next;
      }
    }
    const float send = send_ * st.reverb_send;
    if (st.reverb_send > 0.f && std::fabs(send - st.send) > 0.01f) {
      st.send = send;
      u.mask |= VoiceUpdate::Send;
      u.send = std::max(send, 1e-4f);
    }
    engine_.update_voice(st.voice, u);
  });
  // sources that vanished: loops stop with the entity, one-shots are left to finish where they were
  for (auto it = states_.begin(); it != states_.end();) {
    if (std::find(seen.begin(), seen.end(), it->first) != seen.end()) { ++it; continue; }
    State& st = it->second;
    if (st.voice && st.looping && engine_.is_playing(st.voice)) engine_.stop(st.voice, 0.05f);
    it = states_.erase(it);
  }

  // ---- impact sounds from physics contacts ----
  if (physics_) {
    std::unordered_map<uint64_t, float> now;
    uint32_t played = 0;
    for (const ContactEvent& c : physics_->contacts()) {
      const uint64_t a = key_of(c.a), b = key_of(c.b);
      const uint64_t pk = a < b ? (a * 0x9E3779B97F4A7C15ull) ^ b : (b * 0x9E3779B97F4A7C15ull) ^ a;
      now[pk] = c.impulse;
      float prev = -1.f;
      if (auto it = pair_impulse_.find(pk); it != pair_impulse_.end()) prev = it->second;
      for (Entity e : {c.a, c.b}) {
        if (!world_.alive(e)) continue;
        ImpactSound* im = world_.get<ImpactSound>(e);
        if (!im || !im->sound[0]) continue;
        const float min_imp = im->min_impulse > 0.f ? im->min_impulse : 1.f, max_imp = im->max_impulse > 0.f ? im->max_impulse : 20.f;
        if (c.impulse < min_imp) continue;
        if (prev >= 0.f && c.impulse < prev * 3.f) continue;  // a continuing contact: only a fresh hit makes noise
        if (played >= cfg.max_impacts_per_frame) break;
        auto& last = impact_last_[key_of(e)];
        if (last > 0.0 && time_ - last < double(im->cooldown_s > 0.f ? im->cooldown_s : 0.08f)) continue;
        last = time_ + 1e-9;
        const float t = std::clamp((c.impulse - min_imp) / std::max(max_imp - min_imp, 1e-3f), 0.f, 1.f);
        PlayOverrides ov;
        ov.volume = db_to_gain(im->volume_db) * (0.1f + 0.9f * std::sqrt(t));
        PlayParams p;
        std::string err;
        if (!bank_.prepare(im->sound, &p, ov, &err)) { error_ = err; continue; }
        std::memcpy(p.pos, c.point, sizeof p.pos);
        const auto def = bank_.get(im->sound);
        const float rs = def ? def->reverb_send : 1.f;
        p.send = rs > 0.f ? std::max(send_ * rs, 1e-4f) : 0.f;
        if (!engine_.play(p, &err)) error_ = err;
        else ++played;
      }
    }
    pair_impulse_ = std::move(now);
    if (impact_last_.size() > 4096) impact_last_.clear();
  }
}

}  // namespace ignis::audio
