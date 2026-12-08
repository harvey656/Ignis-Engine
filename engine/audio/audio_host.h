// Everything a running game needs for sound, in one object: the engine (mixer + voices), the sound bank, the ECS system, and optional capture of the
// rendered audio (the --audio-out bounce). The device layer (engine/platform/audio_device.h) pulls audio from `engine` on its own thread.
#pragma once
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "audio/audio_scene.h"
#include "audio/mixer_file.h"

namespace ignis::audio {

class AudioHost {
public:
  AudioHost(World& world, PhysicsWorld* physics, const EngineConfig& cfg = {})
      : engine(cfg), bank(engine), system(engine, bank, world, physics) {}
  Engine engine;
  SoundBank bank;
  AudioSystem system;

  // Once per frame, after physics and transform propagation.
  void update(float dt) {
    system.update(dt);
    engine.update();
    if (capturing_) {  // offline bounce: advance the audio by exactly the frame's duration (carrying the fraction)
      due_ += double(engine.sample_rate()) * double(dt);
      const uint64_t n = uint64_t(due_);
      due_ -= double(n);
      auto b = engine.render_offline(n);
      captured_.insert(captured_.end(), b.begin(), b.end());
    }
  }
  void start_capture() { capturing_ = true; }
  bool capturing() const { return capturing_; }
  const std::vector<float>& captured() const { return captured_; }
  bool write_capture(const std::string& path, std::string* err = nullptr) const;

private:
  bool capturing_ = false;
  double due_ = 0.0;
  std::vector<float> captured_;
};

inline bool AudioHost::write_capture(const std::string& path, std::string* err) const {
  return write_wav(path, captured_.data(), captured_.size() / engine.channels(), engine.channels(), uint32_t(engine.sample_rate()), true, err);
}

}  // namespace ignis::audio
