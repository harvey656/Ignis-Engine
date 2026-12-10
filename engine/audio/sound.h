// Sound assets (.sound JSON): what a designer authors instead of a bare file. One sound = a set of clips (variations), randomised volume / pitch,
// loop flag, mixer bus, attenuation, Doppler and reverb-send defaults. A SoundBank loads them (or wraps a raw clip path in an implicit sound),
// picks a variation and turns the result into PlayParams for the Engine.
//
//   { "format": "ignis-sound", "version": 1,
//     "clips": ["steps/a.ogg", "steps/b.ogg"],      // or "clip": "one.wav"; paths are relative to the .sound file
//     "select": "shuffle",                          // random | sequence | shuffle (random without an immediate repeat)
//     "volume": [0.8, 1.0], "pitch": [0.95, 1.05],  // a number, or [min, max] rolled at every play
//     "loop": false, "bus": "sfx", "priority": 50, "stream": "auto",   // auto | always | never
//     "spatial": true, "attenuation": { "model": "inverse", "min_distance": 1, "max_distance": 40, "rolloff": 1 },
//     "doppler": 1, "spread": 0, "air_absorption": 1, "reverb_send": 1, "fade_in": 0 }
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "audio/engine.h"
#include "scene/json.h"

namespace ignis::audio {

enum class Select : uint32_t { Random = 0, Sequence = 1, Shuffle = 2 };

struct SoundDef {
  std::vector<std::string> clips;  // as written (relative to the .sound file's directory unless absolute)
  Select select = Select::Random;
  float volume[2] = {1.f, 1.f};
  float pitch[2] = {1.f, 1.f};
  bool loop = false;
  std::string bus = "sfx";
  int priority = 50;
  StreamMode stream = StreamMode::Auto;
  bool spatial = true;
  Rolloff rolloff = Rolloff::Inverse;
  float min_distance = 1.f, max_distance = 50.f, rolloff_factor = 1.f;
  float doppler = 1.f, spread = 0.f, air_absorption = 1.f;
  float reverb_send = 1.f;  // multiplier of the reverb zone's send level (0 = dry)
  float fade_in_s = 0.f;
};

// Throws json::ParseError / std::runtime_error with a message naming the offending key.
SoundDef sound_from_json(const json::Value& v);
json::Value sound_to_json(const SoundDef& d);

// Per-play overrides applied on top of the sound's own settings (all optional).
struct PlayOverrides {
  float volume = 1.f, pitch = 1.f;     // multipliers
  int loop = -1;                       // -1: from the sound, 0 / 1: force
  const char* bus = nullptr;           // nullptr / "": from the sound
  int spatial = -1;                    // -1: from the sound
  float min_distance = 0.f, max_distance = 0.f;  // 0: from the sound
};

class SoundBank {
public:
  explicit SoundBank(Engine& engine, uint64_t seed = 0x9E3779B97F4A7C15ull) : engine_(engine), rng_(seed ? seed : 1) {}
  void seed(uint64_t s) { rng_ = s ? s : 1; }

  // Loads (cached) a `.sound` file, or - for any other extension - wraps the clip file in an implicit sound with default settings.
  // nullptr + *err when unreadable / invalid.
  std::shared_ptr<const SoundDef> get(const std::string& path, std::string* err = nullptr);
  // Registers a sound under a name without a file (code-defined sounds, tests). Clip paths are used as given.
  void add(const std::string& name, const SoundDef& def);
  // Where clips come from (default: Engine::load_clip). A streaming system can hand out decoded or disk-streamed clips here (stream/audio_stream.h). `path` is the resolved clip path.
  using ClipProvider = std::function<std::shared_ptr<Clip>(const std::string& path, StreamMode mode, std::string* err)>;
  ClipProvider clip_provider;
  // The resolved clip paths of a sound and its default max distance (0 / false when unreadable): for systems that want to know what a sound may play.
  bool clip_paths(const std::string& path, std::vector<std::string>* out, float* max_distance);
  void reload();  // drops the cache so edited .sound files are read again (shuffle / sequence state restarts)

  // Rolls variation, volume and pitch and fills `out` (clip loaded through the engine). Position / velocity are left to the caller.
  bool prepare(const std::string& path, PlayParams* out, const PlayOverrides& ov = {}, std::string* err = nullptr);
  VoiceId play(const std::string& path, const float* pos = nullptr, const PlayOverrides& ov = {}, std::string* err = nullptr);

  float random01();  // the bank's RNG (xorshift64*), deterministic for a given seed

private:
  struct Entry {
    std::shared_ptr<SoundDef> def;
    std::string dir;           // directory the clip paths are relative to
    size_t next = 0;           // sequence position
    std::vector<size_t> bag;   // shuffle: remaining indices
    int last = -1;
  };
  Entry* find(const std::string& path, std::string* err);
  size_t pick(Entry& e);
  Engine& engine_;
  uint64_t rng_;
  std::map<std::string, Entry> cache_;
};

}  // namespace ignis::audio
