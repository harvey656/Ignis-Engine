#include "platform/audio_device.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>

namespace ignis {

struct AudioDevice::Impl {
  SDL_AudioStream* stream = nullptr;
};

void AudioDevice::callback(void* user, void* stream_v, int additional, int) {
  auto* self = static_cast<AudioDevice*>(user);
  auto* stream = static_cast<SDL_AudioStream*>(stream_v);
  const auto t0 = std::chrono::steady_clock::now();
  const uint32_t ch = self->engine_->channels();
  const uint32_t bytes_per_frame = ch * uint32_t(sizeof(float));
  uint32_t frames_left = additional > 0 ? uint32_t(additional) / bytes_per_frame : 0;
  const uint32_t chunk = uint32_t(self->scratch_.size() / ch);
  uint32_t done = 0;
  while (frames_left > 0) {
    const uint32_t n = std::min(frames_left, chunk);
    self->engine_->render(self->scratch_.data(), n);
    SDL_PutAudioStreamData(stream, self->scratch_.data(), int(n * bytes_per_frame));
    frames_left -= n;
    done += n;
  }
  self->callbacks_.fetch_add(1);
  self->frames_.fetch_add(done);
  const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
  float prev = self->worst_ms_.load();
  while (ms > prev && !self->worst_ms_.compare_exchange_weak(prev, ms)) {}
}

std::unique_ptr<AudioDevice> AudioDevice::open(audio::Engine& engine, std::string* err) {
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    if (err) *err = std::string("SDL audio: ") + SDL_GetError();
    return nullptr;
  }
  std::unique_ptr<AudioDevice> d(new AudioDevice());
  d->impl_ = std::make_unique<Impl>();
  d->engine_ = &engine;
  d->scratch_.assign(size_t(2048) * engine.channels(), 0.f);
  SDL_AudioSpec spec{};
  spec.format = SDL_AUDIO_F32;
  spec.channels = int(engine.channels());
  spec.freq = int(engine.sample_rate());
  d->impl_->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec,
                                               [](void* u, SDL_AudioStream* s, int add, int total) { AudioDevice::callback(u, s, add, total); }, d.get());
  if (!d->impl_->stream) {
    if (err) *err = std::string("SDL_OpenAudioDeviceStream: ") + SDL_GetError();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return nullptr;
  }
  const SDL_AudioDeviceID dev = SDL_GetAudioStreamDevice(d->impl_->stream);
  SDL_AudioSpec hw{};
  int frames = 0;
  SDL_GetAudioDeviceFormat(dev, &hw, &frames);
  const char* drv = SDL_GetCurrentAudioDriver();
  const char* name = SDL_GetAudioDeviceName(dev);
  d->info_.driver = drv ? drv : "";
  d->info_.device = name ? name : "";
  d->info_.engine_rate = uint32_t(engine.sample_rate());
  d->info_.engine_channels = engine.channels();
  d->info_.device_rate = uint32_t(hw.freq);
  d->info_.device_channels = uint32_t(hw.channels);
  d->info_.buffer_frames = uint32_t(frames);
  SDL_ResumeAudioStreamDevice(d->impl_->stream);
  return d;
}

AudioDevice::~AudioDevice() {
  if (impl_ && impl_->stream) {
    SDL_DestroyAudioStream(impl_->stream);  // closes the device and stops the callback before returning
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
  }
}

void AudioDevice::pause(bool paused) {
  if (!impl_ || !impl_->stream) return;
  if (paused) SDL_PauseAudioStreamDevice(impl_->stream);
  else SDL_ResumeAudioStreamDevice(impl_->stream);
}

}  // namespace ignis
