// The audio engine: a pool of voices (static or streamed clips, pitch, loop, fades, spatialisation, sends) mixed into the buses of a DSP graph.
//
// Threads. The control thread (game / editor / script) calls play(), update_voice(), set_listener(), ... and update(); the audio thread (an SDL
// callback, or the caller of render() in offline use) only ever calls render(). They talk through two single-producer single-consumer rings of
// small POD messages, atomics and the graph's published plan: the audio thread never locks, allocates or waits. A third, optional thread
// streams long files from disk into per-voice ring buffers.
#pragma once
#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio/decode.h"
#include "audio/graph.h"
#include "audio/spatial.h"

namespace ignis::audio {

enum class SpatialMode : uint32_t { Speakers = 0, Binaural = 1 };  // Binaural needs a stereo output (headphones)
enum class StreamMode : uint32_t { Auto = 0, Always = 1, Never = 2 };

struct Clip {
  std::string path;
  PcmFormat fmt;
  std::vector<float> data;  // interleaved, fully decoded (empty for streamed clips)
  bool streaming = false;
  double duration() const { return fmt.sample_rate ? double(fmt.frames) / double(fmt.sample_rate) : 0.0; }
};

struct EngineConfig {
  float sample_rate = 48000.f;
  uint32_t channels = 2;      // output layout: 1, 2, 4, 6 (5.1) or 8 (7.1)
  uint32_t max_voices = 128;  // simultaneously playing voices (audible or virtual)
  double stream_threshold_s = 8.0;  // clips longer than this are streamed when StreamMode::Auto
  bool stream_thread = true;        // false: streams are refilled by update() (offline / deterministic tests)
  bool default_mixer = true;        // build the default bus graph (see build_default_mixer)
};

using VoiceId = uint32_t;  // 0 = invalid

struct PlayParams {
  std::shared_ptr<Clip> clip;
  std::string bus = "sfx";        // name of an input node of the mixer graph
  float volume = 1.f, pitch = 1.f;
  bool loop = false;
  double start_s = 0.0;           // offset into the clip (static clips only)
  float fade_in_s = 0.f;
  int priority = 50;              // 0..100: when the pool is full a new voice replaces the lowest-priority (then oldest) one if its priority is not lower
  uint32_t user = 0;              // returned in the voice's end event
  // 3D
  bool spatial = false;
  float pos[3] = {0, 0, 0}, vel[3] = {0, 0, 0};
  Rolloff rolloff = Rolloff::Inverse;
  float min_distance = 1.f, max_distance = 50.f, rolloff_factor = 1.f;
  float doppler = 1.f;            // 0 = off
  float spread = 0.f;             // 0..1: 0 = point source, 1 = surrounds the listener
  float air_absorption = 1.f;     // 0 = none, 1 = physical-ish high-frequency loss with distance
  // aux send (e.g. to the reverb bus), an input node of the mixer; level is linear and follows the distance gain only partly (see docs/AUDIO.md)
  std::string send_bus = "reverb";
  float send = 0.f;
};

struct VoiceUpdate {
  enum Mask : uint32_t { Pos = 1, Vel = 2, Volume = 4, Pitch = 8, Occlusion = 16, Send = 32, Paused = 64 };
  uint32_t mask = 0;
  float pos[3] = {0, 0, 0}, vel[3] = {0, 0, 0};
  float volume = 1.f, pitch = 1.f, occlusion = 0.f, send = 0.f;  // occlusion: 0 = clear path, 1 = fully muffled
  bool paused = false;
};

struct EndEvent { VoiceId id; uint32_t user; bool finished; };  // finished: played to the end (false: stopped / replaced)

struct EngineStats {
  uint32_t active_voices = 0, audible_voices = 0;
  uint64_t blocks = 0;
  uint64_t underruns = 0;          // stream rings that ran dry
  uint64_t dropped_commands = 0;   // control messages lost because the ring was full
  float cpu_load = 0.f;            // fraction of real time spent in the last render() call (smoothed)
  float peak[kMaxChannels] = {};   // largest output sample per channel since the previous stats() call (linear)
  float rms = 0.f;                 // RMS of the last mixed block over all channels (linear)
};

class Engine {
public:
  explicit Engine(const EngineConfig& cfg = {});
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  const EngineConfig& config() const { return cfg_; }
  Graph& graph() { return graph_; }  // the mixer; call graph().compile() after changing its structure
  uint32_t channels() const { return cfg_.channels; }
  float sample_rate() const { return cfg_.sample_rate; }

  // ---- control thread ----
  // Decodes (or opens for streaming) a file; cached by path. nullptr + *err on failure.
  std::shared_ptr<Clip> load_clip(const std::string& path, std::string* err = nullptr, StreamMode mode = StreamMode::Auto);
  void unload_unused_clips();  // drops cached clips nobody holds any more
  VoiceId play(const PlayParams& p, std::string* err = nullptr);  // 0 when refused (unknown bus, nothing to play, pool full of higher priorities)
  void stop(VoiceId id, float fade_s = 0.02f);
  void stop_all(float fade_s = 0.05f);
  void update_voice(VoiceId id, const VoiceUpdate& u);
  bool is_playing(VoiceId id) const;   // false once it ended (after the next update() at the latest)
  uint32_t playing_count() const;
  void set_listener(const Listener& l);
  void set_spatial_mode(SpatialMode m) { spatial_mode_.store(uint32_t(m)); }
  SpatialMode spatial_mode() const { return SpatialMode(spatial_mode_.load()); }
  void set_paused(bool p) { paused_.store(p); }  // freezes every voice (the mixer keeps running so tails ring out)
  // Handles audio-thread messages (frees voice slots, collects end events) and, without a stream thread, refills the streams. Call every frame.
  void update();
  std::vector<EndEvent> take_events();
  EngineStats stats() const;
  // Bus conveniences: set the volume (dB) of the gain node `<bus>_bus`, or of any gain node by name.
  bool set_bus_volume_db(const std::string& node, float db);
  bool set_bus_mute(const std::string& node, bool mute);

  // ---- audio thread ----
  // Writes `frames` interleaved frames (channels() per frame). Real-time safe.
  void render(float* interleaved, uint32_t frames);
  // Offline: renders `frames` frames (calling update() between blocks) into a vector.
  std::vector<float> render_offline(uint64_t frames);

private:
  struct Impl;
  EngineConfig cfg_;
  Graph graph_;
  std::atomic<uint32_t> spatial_mode_{0};
  std::atomic<bool> paused_{false};
  std::unique_ptr<Impl> impl_;
};

// The default mixer: inputs sfx / music / voice / ambient (each through a `<name>_bus` gain), a `reverb` send input into a FDN reverb, the music bus
// ducked by a side-chain compressor keyed from the voice bus, and master = limiter -> gain. `channels` is the output layout.
void build_default_mixer(Graph& g, uint32_t channels);

}  // namespace ignis::audio
