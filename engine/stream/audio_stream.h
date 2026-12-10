// Audio clip residency on top of stream::Manager. A short sound is cheapest to play from decoded PCM in memory, but keeping every sound of a big game decoded costs a lot.
// AudioStreamer holds the decoded PCM of the sounds that are about to be needed (level 0, decoded off the main thread by the Source) and lets the rest fall back to the engine's
// disk-streaming path (the baseline, level 1: a clip that decodes from the file into a small ring while it plays), so every registered sound is always playable.
//
//   AudioFileSource src;  Manager mgr(&src);  AudioStreamer as(&mgr, &engine, &src);
//   as.add(id, "sounds/step.wav");
//   as.demand(id, priority);                 // the sound may play soon (e.g. its emitter is within hearing range): get it decoded
//   as.update(frame);                        // once per frame
//   engine.play({.clip = as.clip(id), ...});  // the decoded clip when resident, else the disk-streamed one
// Playing voices keep the clip they were started with alive, so eviction never cuts a sound short.
#pragma once
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "audio/audio_scene.h"
#include "audio/engine.h"
#include "audio/sound.h"
#include "stream/stream.h"

namespace ignis::stream {

// Serves the decoded PCM of audio files: level 0 = { u32 channels, u32 sample rate, u64 frames, float samples[] }. Thread-safe.
class AudioFileSource : public Source {
 public:
  void set_path(ResourceId id, const std::string& path);
  bool load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) override;

 private:
  std::mutex m_;
  std::unordered_map<ResourceId, std::string> paths_;
};

class AudioStreamer {
 public:
  AudioStreamer(Manager* manager, audio::Engine* engine, AudioFileSource* source) : mgr_(manager), engine_(engine), source_(source) {}
  // Registers a sound; false when the file cannot be opened. Starts out disk-streamed.
  bool add(ResourceId id, const std::string& path, std::string* err = nullptr);
  void demand(ResourceId id, float priority) { mgr_->demand(id, 0, priority); }
  // demand() for an emitter `distance` metres from the listener that can be heard up to `max_distance` (no demand beyond it).
  void demand_in_range(ResourceId id, float distance, float max_distance) { if (distance <= max_distance) mgr_->demand(id, 0, 1.f / (1.f + distance)); }
  // Applies finished decodes / evictions; call once per frame. Returns true when any clip changed.
  bool update(uint64_t frame);
  // The clip to play now: the decoded one when resident, else the streaming one. nullptr for an unknown id.
  std::shared_ptr<audio::Clip> clip(ResourceId id) const;
  bool resident(ResourceId id) const;

  // Hooks the streamer into the audio scene: the bank gets its clips from here (disk-streamed until decoded; clips the sound asks to stream always stay on disk), and the system
  // reports the clips of every AudioSource so the ones within hearing range are decoded ahead of the first play. Clips register themselves by path on first sight.
  // The streamer must outlive the bank / system hooks (call unbind() or destroy them first).
  void bind(audio::SoundBank* bank, audio::AudioSystem* system);
  void unbind();
  // The id a clip path is registered under (registering it); 0 = the file cannot be opened.
  ResourceId id_for(const std::string& path, std::string* err = nullptr);

 private:
  struct Entry {
    std::shared_ptr<audio::Clip> streaming, decoded;
  };
  Manager* mgr_;
  audio::Engine* engine_;
  AudioFileSource* source_;
  std::unordered_map<ResourceId, Entry> clips_;
  std::unordered_map<std::string, ResourceId> ids_;   // clip path -> id (0 = failed)
  ResourceId next_id_ = 1;
  audio::SoundBank* bank_ = nullptr;
  audio::AudioSystem* system_ = nullptr;
};

}  // namespace ignis::stream
