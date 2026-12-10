// Audio in the ECS: components, and the system that keeps the Engine in step with the World.
//
//   AudioSource   plays a .sound asset (or a raw clip path) from the entity's position
//   AudioListener marks the entity whose transform is the "ears" (without one the first Camera is used)
//   ReverbZone    a sphere / box volume; while the listener is inside, the shared reverb takes the zone's room character
//   ImpactSound   plays a sound when the entity's collider hits something, louder with the contact impulse
//
// AudioSystem::update(dt) runs once per frame after physics and propagate_transforms(): it starts requested sources, moves their voices (position,
// velocity -> Doppler), ray-casts for occlusion, blends reverb zones, and turns new physics contacts into impact sounds.
#pragma once
#include <cstdint>
#include <unordered_map>

#include "audio/sound.h"
#include "core/ecs.h"
#include "physics/physics.h"
#include "scene/scene.h"
#include "scene/transform.h"

namespace ignis::audio {

// Scene files load omitted fields as zero, so every field here is neutral at zero: gains are in dB, pitch in semitones, switches are "turn off" flags.
struct AudioSource {
  char sound[128] = {};      // path of a .sound asset or of a clip file
  char bus[24] = {};         // override of the sound's bus ("" = from the sound)
  float volume_db = 0.f;     // added to the sound's own volume
  float pitch_semitones = 0.f;
  uint32_t loop = 0;         // 0 = from the sound, 1 = force loop, 2 = force one-shot
  uint32_t flat = 0;         // 1: not placed in the world ("in the head": UI, music)
  float min_distance = 0.f, max_distance = 0.f;  // 0 = from the sound
  uint32_t play_on_start = 0;  // starts when the entity is first seen by the system
  uint32_t play = 0;           // set to 1 to (re)start; the system clears it
  uint32_t no_occlusion = 0;   // 1: do not ray-cast for walls between listener and source
  uint32_t stop = 0;           // set to 1 to stop; the system clears it
  uint32_t playing = 0;        // state: written by the system
};

struct AudioListener {
  uint32_t disabled = 0;     // the first enabled listener wins
};

enum class ZoneShape : uint32_t { Sphere = 0, Box = 1 };

struct ReverbZone {
  uint32_t shape = uint32_t(ZoneShape::Sphere);
  float size[3] = {10.f, 10.f, 10.f};  // sphere: size[0] = radius; box: half extents (before the entity's scale)
  float blend_distance = 2.f;          // metres over which the zone fades in as the listener approaches / enters
  float room_size = 0.f, decay_s = 0.f;  // 0 = the reverb's default (1.0 / 1.8 s)
  float damping = 0.4f, predelay_ms = 15.f;  // the reverb node's character
  float send = 0.3f;                   // how much of each source feeds the reverb inside the zone (0..1)
  float wet_db = 0.f;                  // return level of the reverb bus
  int32_t priority = 0;                // overlapping zones blend by weight; higher priority zones displace lower ones
};

struct ImpactSound {
  char sound[128] = {};
  float volume_db = 0.f;
  float min_impulse = 0.f, max_impulse = 0.f;  // N*s: below min nothing plays; at max the sound is at full volume (0 = 1 / 20)
  float cooldown_s = 0.f;                      // 0 = 0.08 s per entity
};

// Registers the components with the world and the scene schema (JSON scenes, editor inspector, ...).
struct AudioComponents { ComponentId source, listener, zone, impact; };
AudioComponents register_audio_components(World& world, SceneSchema& schema);

// How strongly (0..1) a point is inside the zone given its world matrix: 1 inside, falling to 0 over blend_distance outside.
float zone_weight(const ReverbZone& z, const Mat4& world, const float p[3]);

struct AudioSystemConfig {
  float occlusion_speed = 8.f;       // 1/s: how fast the occlusion value follows its target
  float occlusion_interval_s = 0.1f; // each source is ray-cast this often (staggered)
  float default_send = 0.f;          // reverb send outside every zone
  float default_wet = 0.f;           // reverb return level outside every zone (the tail of a zone fades out via the reverb's own decay)
  uint32_t max_impacts_per_frame = 8;
  uint32_t occlusion_mask = ~0u;
  bool use_camera = true;            // without an AudioListener entity, listen from the first Camera (the editor turns this off: its own viewport camera listens)
};

class AudioSystem {
public:
  AudioSystem(Engine& engine, SoundBank& bank, World& world, PhysicsWorld* physics = nullptr, const AudioSystemConfig& cfg = {});
  ~AudioSystem();
  void update(float dt);
  void stop_all();                 // stops every voice the system started (e.g. when the simulation stops)
  float zone_send() const { return send_; }
  float occlusion_of(Entity e) const;
  const std::string& last_error() const { return error_; }  // the most recent play failure (missing file, unknown bus, ...)
  VoiceId voice_of(Entity e) const;
  AudioSystemConfig cfg;
  // Called about four times a second per source with each clip the source's sound may play, the distance from the listener (0 for flat sources) and the range the sound can be
  // heard at: lets a streaming system load what is about to be needed (stream/audio_stream.h).
  std::function<void(const std::string& clip_path, float distance, float range)> clip_demand;

private:
  struct State { VoiceId voice = 0; float reverb_send = 1.f; Entity entity; float pos[3] = {}; bool seen_pos = false; bool started = false, looping = false; float occlusion = 0.f, target = 0.f, timer = 0.f; float send = -1.f; float demand_timer = 1e9f; };
  void update_zones(const Listener& l, float dt);
  Engine& engine_;
  SoundBank& bank_;
  World& world_;
  PhysicsWorld* physics_;
  std::unordered_map<uint64_t, State> states_;
  std::unordered_map<uint64_t, float> pair_impulse_;  // contact pairs of the previous frame (onset detection)
  std::unordered_map<uint64_t, double> impact_last_;
  double time_ = 0.0;
  Listener prev_listener_;
  bool have_prev_ = false;
  float send_ = 0.f;
  std::string error_;
};

}  // namespace ignis::audio
