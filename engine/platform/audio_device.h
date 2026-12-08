// The audio output device: opens the system's default playback device through SDL3 and has it pull audio from an ignis::audio::Engine on the device's
// own thread (the Engine's real-time render path never blocks or allocates). SDL converts between the engine's format and what the hardware wants.
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "audio/engine.h"

namespace ignis {

class AudioDevice {
public:
  struct Info {
    std::string driver;        // SDL audio driver in use (pulseaudio, pipewire, wasapi, coreaudio, dummy, ...)
    std::string device;        // the device's name
    uint32_t engine_rate = 0, engine_channels = 0;
    uint32_t device_rate = 0, device_channels = 0;  // what the hardware runs at (SDL converts)
    uint32_t buffer_frames = 0;
  };
  // Opens the default playback device (following the system default when it changes) and starts it. nullptr + *err when there is no device.
  static std::unique_ptr<AudioDevice> open(audio::Engine& engine, std::string* err = nullptr);
  ~AudioDevice();
  AudioDevice(const AudioDevice&) = delete;
  AudioDevice& operator=(const AudioDevice&) = delete;

  const Info& info() const { return info_; }
  void pause(bool paused);
  uint64_t callbacks() const { return callbacks_.load(); }
  uint64_t frames_rendered() const { return frames_.load(); }
  // Worst time (ms) a callback has needed so far, to compare with the buffer's duration.
  float worst_callback_ms() const { return worst_ms_.load(); }

private:
  AudioDevice() = default;
  struct Impl;
  static void callback(void* user, void* stream, int additional, int total);
  std::unique_ptr<Impl> impl_;
  Info info_;
  audio::Engine* engine_ = nullptr;
  std::atomic<uint64_t> callbacks_{0}, frames_{0};
  std::atomic<float> worst_ms_{0.f};
  std::vector<float> scratch_;
};

}  // namespace ignis
