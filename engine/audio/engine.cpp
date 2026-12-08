#include "audio/engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace ignis::audio {

namespace {

// ---- single-producer single-consumer ring --------------------------------------------------------------------------------------------------
template <class T, size_t N>
class Spsc {
public:
  bool push(const T& v) {
    const size_t w = w_.load(std::memory_order_relaxed), n = (w + 1) % N;
    if (n == r_.load(std::memory_order_acquire)) return false;
    buf_[w] = v;
    w_.store(n, std::memory_order_release);
    return true;
  }
  bool pop(T& v) {
    const size_t r = r_.load(std::memory_order_relaxed);
    if (r == w_.load(std::memory_order_acquire)) return false;
    v = buf_[r];
    r_.store((r + 1) % N, std::memory_order_release);
    return true;
  }
private:
  T buf_[N];
  std::atomic<size_t> w_{0}, r_{0};
};

// ---- streamed clips: decoder + ring buffer of source-rate frames, filled off the audio thread ------------------------------------------------------
struct StreamSource {
  std::unique_ptr<Decoder> dec;
  uint32_t channels = 0;
  uint64_t capacity = 0;  // frames, power of two
  std::vector<float> ring;
  std::atomic<uint64_t> wr{0}, rd{0};  // absolute frame counters
  std::atomic<bool> eof{false};
  bool loop = false;
  std::mutex fill_mutex;

  void fill() {
    std::lock_guard<std::mutex> lk(fill_mutex);
    if (eof.load()) return;
    std::vector<float> tmp(2048 * channels);
    for (;;) {
      const uint64_t w = wr.load(std::memory_order_relaxed), r = rd.load(std::memory_order_acquire);
      if (capacity - (w - r) < 2048) return;
      uint64_t got = dec->read(tmp.data(), 2048);
      if (got == 0 && loop && dec->seek(0)) got = dec->read(tmp.data(), 2048);  // wrap: the loop is gapless because the ring just keeps going
      if (got == 0) { eof.store(true); return; }
      for (uint64_t i = 0; i < got; ++i) std::memcpy(&ring[((w + i) & (capacity - 1)) * channels], &tmp[i * channels], channels * sizeof(float));
      wr.store(w + got, std::memory_order_release);
    }
  }
  float peek(uint64_t frame, uint32_t ch, bool* missing) const {
    const uint64_t w = wr.load(std::memory_order_acquire), r = rd.load(std::memory_order_relaxed);
    if (frame >= w) { *missing = true; return 0.f; }
    if (frame + 1 < r) return 0.f;
    return ring[(frame & (capacity - 1)) * channels + ch];
  }
};

// ---- messages ----------------------------------------------------------------------------------------------------------------------------------
struct Cmd {
  enum Type : uint8_t { Play, Stop, Update, SetListener, StopAll } type = Play;
  uint32_t slot = 0, gen = 0;
  // Play
  const Clip* clip = nullptr;
  StreamSource* stream = nullptr;
  InputNode* bus = nullptr;
  InputNode* send_bus = nullptr;
  double start_s = 0;
  float volume = 1, pitch = 1, fade_s = 0, send = 0;
  bool loop = false, spatial = false;
  int priority = 50;
  uint32_t user = 0;
  float pos[3] = {}, vel[3] = {};
  uint32_t rolloff = 1;
  float min_d = 1, max_d = 50, factor = 1, doppler = 1, spread = 0, air = 1;
  // Update
  uint32_t mask = 0;
  float occlusion = 0;
  bool paused = false;
  // SetListener
  Listener listener;
};

struct AudioEvent { uint32_t slot, gen, user; bool finished; };

struct Voice {
  bool active = false;
  uint32_t gen = 0, user = 0;
  const Clip* clip = nullptr;
  StreamSource* stream = nullptr;
  InputNode *bus = nullptr, *send_bus = nullptr;
  double pos = 0;
  bool loop = false, paused = false, spatial = false, stopping = false;
  float volume = 1, pitch = 1, send = 0, occlusion = 0;
  float fade = 1.f, fade_step = 0.f;  // fade: current 0..1; fade_step per block (negative while stopping)
  float epos[3] = {}, evel[3] = {};
  Rolloff rolloff = Rolloff::Inverse;
  float min_d = 1, max_d = 50, factor = 1, doppler = 1, spread = 0, air = 1;
  // smoothing / dsp state
  float prev_gain[kMaxChannels] = {};
  float prev_send = 0, prev_ratio = 1.f;
  bool started = false;
  float lp_state = 0, lp_cut = 20000.f;
  float itd[2][96] = {};
  uint32_t itd_pos = 0;
  float bl_state[2] = {};
  float prev_delay[2] = {};
  bool ended_naturally = false;
};

float hermite(float y0, float y1, float y2, float y3, float t) {
  const float c1 = 0.5f * (y2 - y0), c2 = y0 - 2.5f * y1 + 2.f * y2 - 0.5f * y3, c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
  return ((c3 * t + c2) * t + c1) * t + y1;
}
float onepole_alpha(float cutoff, float sr) { return 1.f - std::exp(-2.f * kPi * clampf(cutoff, 20.f, sr * 0.45f) / sr); }

}  // namespace

// ---- Impl ---------------------------------------------------------------------------------------------------------------------------------------
struct Engine::Impl {
  struct CVoice {  // control-side bookkeeping for a pool slot
    bool used = false;
    uint32_t gen = 0, user = 0;
    int priority = 0;
    uint64_t age = 0;
    std::shared_ptr<Clip> clip;
    std::shared_ptr<StreamSource> stream;
    std::shared_ptr<Node> bus, send;
  };
  std::vector<CVoice> cvoices;
  uint64_t age_counter = 0;
  std::map<std::string, std::weak_ptr<Clip>> clips;
  Spsc<Cmd, 2048> cmds;
  Spsc<AudioEvent, 1024> events;
  std::vector<EndEvent> pending_events;
  std::atomic<uint64_t> dropped{0}, underruns{0}, blocks{0};
  std::atomic<uint32_t> active{0}, audible{0};
  std::atomic<float> cpu{0.f};
  mutable std::atomic<float> peak[kMaxChannels] = {};  // largest sample per output channel since stats() last read it
  std::atomic<float> rms{0.f};
  // streaming thread
  std::mutex streams_mutex;
  std::vector<std::shared_ptr<StreamSource>> streams;
  std::thread stream_thread;
  std::atomic<bool> running{true};

  // audio thread state
  std::vector<Voice> voices;
  Listener listener;
  Block staged;
  uint32_t staged_pos = kBlock;  // frames of `staged` already handed out (kBlock = empty)
  SpeakerLayout layout;

  void run_stream_thread() {
    while (running.load()) {
      {
        std::lock_guard<std::mutex> lk(streams_mutex);
        for (auto& s : streams) s->fill();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
  }
};

Engine::Engine(const EngineConfig& cfg) : cfg_(cfg), graph_(cfg.sample_rate), impl_(std::make_unique<Impl>()) {
  cfg_.max_voices = std::min<uint32_t>(std::max<uint32_t>(cfg_.max_voices, 1), 255);
  if (cfg_.channels != 1 && cfg_.channels != 2 && cfg_.channels != 4 && cfg_.channels != 6 && cfg_.channels != 8) cfg_.channels = 2;
  impl_->cvoices.resize(cfg_.max_voices);
  impl_->voices.resize(cfg_.max_voices);
  impl_->layout = speaker_layout(cfg_.channels);
  impl_->staged.channels = cfg_.channels;
  impl_->staged.clear();
  if (cfg_.default_mixer) {
    build_default_mixer(graph_, cfg_.channels);
    graph_.compile();
  }
  if (cfg_.stream_thread) impl_->stream_thread = std::thread([this] { impl_->run_stream_thread(); });
}

Engine::~Engine() {
  impl_->running.store(false);
  if (impl_->stream_thread.joinable()) impl_->stream_thread.join();
}

// ---- control thread ----------------------------------------------------------------------------------------------------------------------------
std::shared_ptr<Clip> Engine::load_clip(const std::string& path, std::string* err, StreamMode mode) {
  const std::string key = path + (mode == StreamMode::Always ? "|s" : mode == StreamMode::Never ? "|m" : "");
  if (auto it = impl_->clips.find(key); it != impl_->clips.end())
    if (auto c = it->second.lock()) return c;
  auto clip = std::make_shared<Clip>();
  clip->path = path;
  auto dec = open_decoder_file(path, err);
  if (!dec) return nullptr;
  clip->fmt = dec->format();
  const double len = clip->duration();
  clip->streaming = mode == StreamMode::Always || (mode == StreamMode::Auto && len > cfg_.stream_threshold_s);
  if (!clip->streaming) {
    DecodedAudio a;
    if (!decode_file(path, &a, err)) return nullptr;
    clip->fmt = a.fmt;
    clip->data = std::move(a.samples);
    if (clip->fmt.frames == 0) { if (err) *err = path + ": empty audio"; return nullptr; }
  }
  impl_->clips[key] = clip;
  return clip;
}

void Engine::unload_unused_clips() {
  for (auto it = impl_->clips.begin(); it != impl_->clips.end();) {
    if (it->second.expired()) it = impl_->clips.erase(it);
    else ++it;
  }
}

VoiceId Engine::play(const PlayParams& p, std::string* err) {
  auto fail = [&](const std::string& m) { if (err) *err = m; return VoiceId(0); };
  if (!p.clip || p.clip->fmt.frames == 0) return fail("no clip to play");
  const int bus_id = graph_.find(p.bus);
  std::shared_ptr<Node> bus = bus_id >= 0 ? graph_.node_shared(bus_id) : nullptr;
  if (!bus || bus->type() != "input") return fail("'" + p.bus + "' is not an input node of the mixer");
  std::shared_ptr<Node> send;
  if (p.send > 0.f) {
    const int sid = graph_.find(p.send_bus);
    send = sid >= 0 ? graph_.node_shared(sid) : nullptr;
    if (send && send->type() != "input") send = nullptr;  // an unknown send bus is ignored (the dry signal still plays)
  }
  // pick a slot: a free one, else steal the lowest priority (oldest first) unless everything outranks the request
  Impl& im = *impl_;
  int slot = -1;
  for (uint32_t i = 0; i < im.cvoices.size(); ++i) if (!im.cvoices[i].used) { slot = int(i); break; }
  if (slot < 0) {
    int victim = -1;
    for (uint32_t i = 0; i < im.cvoices.size(); ++i) {
      const auto& c = im.cvoices[i];
      if (victim < 0 || c.priority < im.cvoices[size_t(victim)].priority || (c.priority == im.cvoices[size_t(victim)].priority && c.age < im.cvoices[size_t(victim)].age)) victim = int(i);
    }
    if (victim < 0 || im.cvoices[size_t(victim)].priority > p.priority) return fail("all voices are busy with higher-priority sounds");
    slot = victim;  // the audio thread ends the old voice when the Play message for the same slot arrives
  }
  Impl::CVoice& cv = im.cvoices[size_t(slot)];
  std::shared_ptr<StreamSource> stream;
  if (p.clip->streaming) {
    stream = std::make_shared<StreamSource>();
    stream->dec = open_decoder_file(p.clip->path, err);
    if (!stream->dec) return 0;
    stream->channels = p.clip->fmt.channels;
    uint64_t cap = 1;
    while (cap < uint64_t(p.clip->fmt.sample_rate) * 3 / 2) cap <<= 1;  // about a second and a half of source frames
    stream->capacity = cap;
    stream->ring.assign(size_t(cap * stream->channels), 0.f);
    stream->loop = p.loop;
    if (p.start_s > 0.0) stream->dec->seek(uint64_t(p.start_s * p.clip->fmt.sample_rate));
    stream->fill();  // pre-roll before the voice starts
  }
  cv.used = true;
  cv.gen = (cv.gen + 1) & 0xFFFFFF;
  if (cv.gen == 0) cv.gen = 1;
  cv.priority = p.priority;
  cv.age = ++im.age_counter;
  cv.user = p.user;
  cv.clip = p.clip;
  cv.stream = stream;
  cv.bus = bus;
  cv.send = send;
  if (stream && cfg_.stream_thread) {
    std::lock_guard<std::mutex> lk(im.streams_mutex);
    im.streams.push_back(stream);
  } else if (stream) {
    im.streams.push_back(stream);
  }
  Cmd c;
  c.type = Cmd::Play;
  c.slot = uint32_t(slot);
  c.gen = cv.gen;
  c.clip = p.clip.get();
  c.stream = stream.get();
  c.bus = static_cast<InputNode*>(bus.get());
  c.send_bus = static_cast<InputNode*>(send.get());
  c.start_s = p.start_s;
  c.volume = std::max(p.volume, 0.f);
  c.pitch = clampf(p.pitch, 0.05f, 8.f);
  c.fade_s = std::max(p.fade_in_s, 0.f);
  c.send = std::max(p.send, 0.f);
  c.loop = p.loop;
  c.spatial = p.spatial;
  c.priority = p.priority;
  c.user = p.user;
  std::memcpy(c.pos, p.pos, sizeof c.pos);
  std::memcpy(c.vel, p.vel, sizeof c.vel);
  c.rolloff = uint32_t(p.rolloff);
  c.min_d = p.min_distance; c.max_d = p.max_distance; c.factor = p.rolloff_factor; c.doppler = p.doppler; c.spread = p.spread; c.air = p.air_absorption;
  if (!im.cmds.push(c)) {  // the ring is full: refuse rather than half-start
    im.dropped.fetch_add(1);
    cv.used = false;
    cv.clip.reset(); cv.stream.reset(); cv.bus.reset(); cv.send.reset();
    return fail("the audio command queue is full");
  }
  return (cv.gen << 8) | (uint32_t(slot) + 1);
}

namespace {
bool decode_id(VoiceId id, uint32_t* slot, uint32_t* gen) {
  if (!id || (id & 0xFF) == 0) return false;
  *slot = (id & 0xFF) - 1;
  *gen = id >> 8;
  return true;
}
}  // namespace

void Engine::stop(VoiceId id, float fade_s) {
  uint32_t slot, gen;
  if (!decode_id(id, &slot, &gen) || slot >= impl_->cvoices.size() || !impl_->cvoices[slot].used || impl_->cvoices[slot].gen != gen) return;
  Cmd c;
  c.type = Cmd::Stop; c.slot = slot; c.gen = gen; c.fade_s = std::max(fade_s, 0.f);
  if (!impl_->cmds.push(c)) impl_->dropped.fetch_add(1);
}

void Engine::stop_all(float fade_s) {
  Cmd c;
  c.type = Cmd::StopAll; c.fade_s = std::max(fade_s, 0.f);
  if (!impl_->cmds.push(c)) impl_->dropped.fetch_add(1);
}

void Engine::update_voice(VoiceId id, const VoiceUpdate& u) {
  uint32_t slot, gen;
  if (!decode_id(id, &slot, &gen) || slot >= impl_->cvoices.size() || !impl_->cvoices[slot].used || impl_->cvoices[slot].gen != gen) return;
  Cmd c;
  c.type = Cmd::Update; c.slot = slot; c.gen = gen; c.mask = u.mask;
  std::memcpy(c.pos, u.pos, sizeof c.pos);
  std::memcpy(c.vel, u.vel, sizeof c.vel);
  c.volume = u.volume; c.pitch = u.pitch; c.occlusion = u.occlusion; c.send = u.send; c.paused = u.paused;
  if (!impl_->cmds.push(c)) impl_->dropped.fetch_add(1);
}

bool Engine::is_playing(VoiceId id) const {
  uint32_t slot, gen;
  return decode_id(id, &slot, &gen) && slot < impl_->cvoices.size() && impl_->cvoices[slot].used && impl_->cvoices[slot].gen == gen;
}

uint32_t Engine::playing_count() const {
  uint32_t n = 0;
  for (const auto& c : impl_->cvoices) n += c.used;
  return n;
}

void Engine::set_listener(const Listener& l) {
  Cmd c;
  c.type = Cmd::SetListener;
  c.listener = l;
  if (!impl_->cmds.push(c)) impl_->dropped.fetch_add(1);
}

void Engine::update() {
  Impl& im = *impl_;
  AudioEvent e;
  while (im.events.pop(e)) {
    if (e.slot >= im.cvoices.size()) continue;
    Impl::CVoice& cv = im.cvoices[e.slot];
    if (cv.used && cv.gen == e.gen) {
      std::shared_ptr<StreamSource> st = cv.stream;
      cv.used = false;
      cv.clip.reset(); cv.stream.reset(); cv.bus.reset(); cv.send.reset();
      if (st) {
        if (cfg_.stream_thread) { std::lock_guard<std::mutex> lk(im.streams_mutex); im.streams.erase(std::remove(im.streams.begin(), im.streams.end(), st), im.streams.end()); }
        else im.streams.erase(std::remove(im.streams.begin(), im.streams.end(), st), im.streams.end());
      }
    }
    im.pending_events.push_back({(e.gen << 8) | (e.slot + 1), e.user, e.finished});
  }
  if (!cfg_.stream_thread)
    for (auto& s : im.streams) s->fill();
}

std::vector<EndEvent> Engine::take_events() {
  std::vector<EndEvent> v;
  v.swap(impl_->pending_events);
  return v;
}

EngineStats Engine::stats() const {
  EngineStats s;
  s.active_voices = impl_->active.load();
  s.audible_voices = impl_->audible.load();
  s.blocks = impl_->blocks.load();
  s.underruns = impl_->underruns.load();
  s.dropped_commands = impl_->dropped.load();
  s.cpu_load = impl_->cpu.load();
  for (uint32_t c = 0; c < kMaxChannels; ++c) s.peak[c] = impl_->peak[c].exchange(0.f, std::memory_order_relaxed);
  s.rms = impl_->rms.load();
  return s;
}

bool Engine::set_bus_volume_db(const std::string& node, float db) {
  int id = graph_.find(node + "_bus");  // "sfx" means the sfx bus; any node name works too
  if (id < 0) id = graph_.find(node);
  Node* n = id >= 0 ? graph_.node(id) : nullptr;
  return n && (n->type() == "gain" || n->type() == "input") && n->set_param("gain_db", db);
}
bool Engine::set_bus_mute(const std::string& node, bool mute) {
  int id = graph_.find(node + "_bus");
  if (id < 0) id = graph_.find(node);
  Node* n = id >= 0 ? graph_.node(id) : nullptr;
  return n && n->type() == "gain" && n->set_param("mute", mute ? 1.f : 0.f);
}

// ---- audio thread -------------------------------------------------------------------------------------------------------------------------------
namespace {

struct MixCtx {
  const SpeakerLayout* layout;
  uint32_t channels;
  float sr;
  bool binaural;
  const Listener* listener;
};

// Reads `n` output samples from the voice's source at its position with a per-block pitch ramp; returns the number of source channels written to `src`.
// `ended` is set when a non-looping source ran out.
void read_source(Voice& v, float step0, float step1, float src[kMaxChannels][kBlock], uint32_t sc, bool* ended, uint64_t* underruns) {
  const bool stream = v.stream != nullptr;
  const uint64_t frames = stream ? ~0ull : v.clip->fmt.frames;
  bool missing = false;
  double pos = v.pos;
  for (uint32_t i = 0; i < kBlock; ++i) {
    const float step = step0 + (step1 - step0) * (float(i) / float(kBlock - 1));
    const int64_t i1 = int64_t(std::floor(pos));
    const float t = float(pos - double(i1));
    for (uint32_t c = 0; c < sc; ++c) {
      float y[4];
      for (int k = 0; k < 4; ++k) {
        int64_t idx = i1 - 1 + k;
        if (stream) {
          y[k] = idx < 0 ? 0.f : v.stream->peek(uint64_t(idx), c, &missing);
        } else if (v.loop) {
          idx %= int64_t(frames);
          if (idx < 0) idx += int64_t(frames);
          y[k] = v.clip->data[size_t(idx) * sc + c];
        } else {
          y[k] = (idx < 0 || uint64_t(idx) >= frames) ? 0.f : v.clip->data[size_t(idx) * sc + c];
        }
      }
      src[c][i] = hermite(y[0], y[1], y[2], y[3], t);
    }
    pos += step;
    if (!v.loop && !stream && pos >= double(frames)) {
      for (uint32_t j = i + 1; j < kBlock; ++j) for (uint32_t c = 0; c < sc; ++c) src[c][j] = 0.f;
      *ended = true;
      pos = double(frames);
      break;
    }
  }
  if (v.loop && !stream) { const double f = double(frames); if (pos >= f) pos = std::fmod(pos, f); }
  if (stream) {
    const uint64_t ip = uint64_t(std::max<double>(pos, 1.0)) - 1;  // keep one frame of history for the interpolator
    if (ip > v.stream->rd.load(std::memory_order_relaxed)) v.stream->rd.store(ip, std::memory_order_release);
    if (missing) {
      if (v.stream->eof.load() && pos >= double(v.stream->wr.load())) *ended = true;
      else ++*underruns;
    }
  }
  v.pos = pos;
}

void add_gains(Block& dst, const float* mono, const float* g0, const float* g1, uint32_t channels) {
  for (uint32_t c = 0; c < channels; ++c) {
    if (g0[c] == 0.f && g1[c] == 0.f) continue;
    const float step = (g1[c] - g0[c]) / float(kBlock - 1);
    float g = g0[c];
    for (uint32_t i = 0; i < kBlock; ++i, g += step) dst.ch[c][i] += mono[i] * g;
  }
}

}  // namespace

void Engine::render(float* out, uint32_t frames) {
  const auto t0 = std::chrono::steady_clock::now();
  Impl& im = *impl_;
  const uint32_t C = cfg_.channels;
  uint32_t done = 0;
  while (done < frames) {
    if (im.staged_pos >= kBlock) {
      // ---- one block ----
      Cmd cmd;
      while (im.cmds.pop(cmd)) {
        switch (cmd.type) {
          case Cmd::SetListener: im.listener = cmd.listener; break;
          case Cmd::Play: {
            Voice& v = im.voices[cmd.slot];
            if (v.active) im.events.push({cmd.slot, v.gen, v.user, false});  // replaced
            v = Voice{};
            v.active = true; v.gen = cmd.gen; v.user = cmd.user;
            v.clip = cmd.clip; v.stream = cmd.stream; v.bus = cmd.bus; v.send_bus = cmd.send_bus;
            v.pos = cmd.stream ? 0.0 : cmd.start_s * cmd.clip->fmt.sample_rate;
            if (!cmd.stream && v.pos >= double(cmd.clip->fmt.frames)) v.pos = 0.0;
            v.loop = cmd.loop; v.spatial = cmd.spatial; v.volume = cmd.volume; v.pitch = cmd.pitch; v.send = cmd.send;
            std::memcpy(v.epos, cmd.pos, sizeof v.epos);
            std::memcpy(v.evel, cmd.vel, sizeof v.evel);
            v.rolloff = Rolloff(cmd.rolloff); v.min_d = cmd.min_d; v.max_d = cmd.max_d; v.factor = cmd.factor; v.doppler = cmd.doppler; v.spread = cmd.spread; v.air = cmd.air;
            if (cmd.fade_s > 0.f) { v.fade = 0.f; v.fade_step = float(kBlock) / (cfg_.sample_rate * cmd.fade_s); }
            break;
          }
          case Cmd::Stop: {
            Voice& v = im.voices[cmd.slot];
            if (v.active && v.gen == cmd.gen) {
              v.stopping = true;
              v.fade_step = -(cmd.fade_s > 0.f ? float(kBlock) / (cfg_.sample_rate * cmd.fade_s) : 1.f);
            }
            break;
          }
          case Cmd::StopAll:
            for (Voice& v : im.voices)
              if (v.active) { v.stopping = true; v.fade_step = -(cmd.fade_s > 0.f ? float(kBlock) / (cfg_.sample_rate * cmd.fade_s) : 1.f); }
            break;
          case Cmd::Update: {
            Voice& v = im.voices[cmd.slot];
            if (!v.active || v.gen != cmd.gen) break;
            if (cmd.mask & VoiceUpdate::Pos) std::memcpy(v.epos, cmd.pos, sizeof v.epos);
            if (cmd.mask & VoiceUpdate::Vel) std::memcpy(v.evel, cmd.vel, sizeof v.evel);
            if (cmd.mask & VoiceUpdate::Volume) v.volume = std::max(cmd.volume, 0.f);
            if (cmd.mask & VoiceUpdate::Pitch) v.pitch = clampf(cmd.pitch, 0.05f, 8.f);
            if (cmd.mask & VoiceUpdate::Occlusion) v.occlusion = clampf(cmd.occlusion, 0.f, 1.f);
            if (cmd.mask & VoiceUpdate::Send) v.send = std::max(cmd.send, 0.f);
            if (cmd.mask & VoiceUpdate::Paused) v.paused = cmd.paused;
            break;
          }
        }
      }
      graph_.begin_block();
      const bool all_paused = paused_.load();
      const bool binaural = SpatialMode(spatial_mode_.load()) == SpatialMode::Binaural && C == 2;
      uint32_t active = 0, audible = 0;
      uint64_t underruns = 0;
      for (uint32_t si = 0; si < im.voices.size(); ++si) {
        Voice& v = im.voices[si];
        if (!v.active) continue;
        ++active;
        if (v.stopping && v.fade <= 0.f) {  // faded out
          im.events.push({si, v.gen, v.user, false});
          v.active = false;
          continue;
        }
        if (all_paused || v.paused) continue;
        const uint32_t sc = v.clip->fmt.channels;
        // spatial parameters
        float dgain = 1.f, ratio = 1.f, occl = v.occlusion;
        Direction dir{};
        if (v.spatial) {
          dir = listener_direction(im.listener, v.epos);
          dgain = distance_gain(v.rolloff, dir.distance, v.min_d, v.max_d, v.factor);
          ratio = doppler_ratio(im.listener.vel, v.evel, dir.to_emitter, v.doppler);
        }
        // fade
        float f0 = v.fade;
        v.fade = clampf(v.fade + v.fade_step, 0.f, 1.f);
        float f1 = v.fade;
        if (v.stopping) { f0 = f0 * 1.f; }
        const float occ_gain = 1.f - 0.5f * occl;  // -6 dB when fully occluded (the rest of the muffling is the low-pass below)
        const float total = v.volume * dgain * occ_gain;
        const float step_base = v.pitch * float(v.clip->fmt.sample_rate) / cfg_.sample_rate;
        const float step1 = step_base * ratio, step0 = v.started ? step_base * v.prev_ratio : step1;
        const bool silent = total * std::max(f0, f1) < 1e-5f && v.prev_gain[0] + v.prev_gain[C > 1 ? 1 : 0] < 1e-5f && v.prev_send < 1e-5f;
        bool ended = false;
        float src[kMaxChannels][kBlock];
        if (silent && !v.stream) {  // virtual voice: keep time, skip the work
          v.pos += double(step1) * kBlock;
          if (v.loop) { const double fr = double(v.clip->fmt.frames); if (v.pos >= fr) v.pos = std::fmod(v.pos, fr); }
          else if (v.pos >= double(v.clip->fmt.frames)) ended = true;
          v.prev_ratio = ratio; v.started = true;
        } else {
          read_source(v, step0, step1, src, sc, &ended, &underruns);
          v.prev_ratio = ratio;
          ++audible;
          if (v.spatial) {
            float mono[kBlock];
            for (uint32_t i = 0; i < kBlock; ++i) { float s = 0; for (uint32_t c = 0; c < sc; ++c) s += src[c][i]; mono[i] = s / float(sc); }
            // air absorption and occlusion: one low-pass, smoothed
            float cut = 20000.f / (1.f + v.air * dir.distance * 0.04f);
            cut = std::min(cut, 20000.f * std::pow(500.f / 20000.f, occl));
            v.lp_cut += (cut - v.lp_cut) * 0.4f;
            if (v.lp_cut < 19000.f) {
              const float a = onepole_alpha(v.lp_cut, cfg_.sample_rate);
              float st = v.lp_state;
              for (uint32_t i = 0; i < kBlock; ++i) { st += (mono[i] - st) * a; mono[i] = st; }
              v.lp_state = flush_denormal(st);
            } else {
              v.lp_state = mono[kBlock - 1];
            }
            Block pb;
            pb.channels = C;
            pb.clear();
            float g1[kMaxChannels] = {};
            if (binaural) {
              const BinauralParams bp = binaural_params(dir.azimuth, dir.elevation);
              const float dl = clampf(bp.delay_left * cfg_.sample_rate, 0.f, 90.f), dr = clampf(bp.delay_right * cfg_.sample_rate, 0.f, 90.f);
              const float al = onepole_alpha(bp.lp_left_hz, cfg_.sample_rate), ar = onepole_alpha(bp.lp_right_hz, cfg_.sample_rate);
              const float dls = v.started ? v.prev_delay[0] : dl, drs = v.started ? v.prev_delay[1] : dr;
              for (uint32_t i = 0; i < kBlock; ++i) {
                v.itd[0][v.itd_pos] = mono[i];
                const float t = float(i) / float(kBlock - 1);
                float out2[2];
                const float dd[2] = {dls + (dl - dls) * t, drs + (dr - drs) * t};
                for (int e = 0; e < 2; ++e) {
                  float rp = float(v.itd_pos) - dd[e];
                  if (rp < 0) rp += 96.f;
                  const uint32_t i0 = uint32_t(rp) % 96, i1b = (i0 + 1) % 96;
                  const float fr = rp - std::floor(rp);
                  const float s = v.itd[0][i0] * (1.f - fr) + v.itd[0][i1b] * fr;
                  const float a = e == 0 ? al : ar;
                  v.bl_state[e] += (s - v.bl_state[e]) * a;
                  out2[e] = v.bl_state[e];
                }
                pb.ch[0][i] = out2[0] * bp.gain_left;
                pb.ch[1][i] = out2[1] * bp.gain_right;
                v.itd_pos = (v.itd_pos + 1) % 96;
              }
              v.prev_delay[0] = dl; v.prev_delay[1] = dr;
              v.bl_state[0] = flush_denormal(v.bl_state[0]); v.bl_state[1] = flush_denormal(v.bl_state[1]);
              const float gt1 = total * f1, gt0 = v.started ? v.prev_gain[0] : gt1;
              mix_add_ramp(*static_cast<Block*>(&v.bus->ext), pb, gt0, gt1);
              v.prev_gain[0] = gt1;
            } else {
              float pg[kMaxChannels];
              const float close = 1.f - clampf(dir.distance / std::max(v.min_d, 1e-3f), 0.f, 1.f);  // a source inside the min distance smears over the room
              pan_gains(im.layout, dir.azimuth, dir.elevation, std::max(v.spread, close), pg);
              for (uint32_t c = 0; c < C; ++c) g1[c] = pg[c] * total * f1;
              float g0v[kMaxChannels];
              for (uint32_t c = 0; c < C; ++c) g0v[c] = v.started ? v.prev_gain[c] : g1[c];
              Block tmp;
              tmp.channels = C;
              tmp.clear();
              add_gains(tmp, mono, g0v, g1, C);
              mix_add(v.bus->ext, tmp, 1.f);
              for (uint32_t c = 0; c < C; ++c) v.prev_gain[c] = g1[c];
            }
            if (v.send_bus && v.send > 0.f) {
              const float s1 = v.send * v.volume * f1 * std::sqrt(dgain), s0 = v.started ? v.prev_send : s1;
              Block sb; sb.channels = 1; sb.clear();
              std::memcpy(sb.ch[0], mono, sizeof mono);
              mix_add_ramp(v.send_bus->ext, sb, s0, s1);
              v.prev_send = s1;
            } else v.prev_send = 0.f;
          } else {
            Block sb;
            sb.channels = sc;
            for (uint32_t c = 0; c < sc; ++c) std::memcpy(sb.ch[c], src[c], sizeof sb.ch[c]);
            const float g1 = total * f1, g0 = v.started ? v.prev_gain[0] : g1;
            mix_add_ramp(v.bus->ext, sb, g0, g1);
            v.prev_gain[0] = g1;
            if (v.send_bus && v.send > 0.f) {
              float mono[kBlock];
              for (uint32_t i = 0; i < kBlock; ++i) { float s = 0; for (uint32_t c = 0; c < sc; ++c) s += src[c][i]; mono[i] = s / float(sc); }
              const float s1 = v.send * v.volume * f1, s0 = v.started ? v.prev_send : s1;
              Block sb2; sb2.channels = 1; sb2.clear();
              std::memcpy(sb2.ch[0], mono, sizeof mono);
              mix_add_ramp(v.send_bus->ext, sb2, s0, s1);
              v.prev_send = s1;
            } else v.prev_send = 0.f;
          }
          v.started = true;
        }
        if (ended) {
          im.events.push({si, v.gen, v.user, true});
          v.active = false;
        }
      }
      Block master;
      graph_.process_block(master);
      im.staged.channels = C;
      im.staged.clear();
      mix_add(im.staged, master, 1.f);
      {
        double sq = 0;
        for (uint32_t c = 0; c < C; ++c) {
          float pk = 0.f;
          for (uint32_t i = 0; i < kBlock; ++i) { const float a = std::fabs(im.staged.ch[c][i]); pk = a > pk ? a : pk; sq += double(a) * a; }
          float old = im.peak[c].load(std::memory_order_relaxed);
          while (pk > old && !im.peak[c].compare_exchange_weak(old, pk, std::memory_order_relaxed)) {}
        }
        im.rms.store(float(std::sqrt(sq / double(kBlock * C))), std::memory_order_relaxed);
      }
      im.staged_pos = 0;
      im.active.store(active);
      im.audible.store(audible);
      im.underruns.fetch_add(underruns);
      im.blocks.fetch_add(1);
    }
    const uint32_t n = std::min(frames - done, kBlock - im.staged_pos);
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t c = 0; c < C; ++c) out[size_t(done + i) * C + c] = im.staged.ch[c][im.staged_pos + i];
    im.staged_pos += n;
    done += n;
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const float load = float(secs / (double(frames) / double(cfg_.sample_rate)));
  im.cpu.store(im.cpu.load() * 0.9f + load * 0.1f);
}

std::vector<float> Engine::render_offline(uint64_t frames) {
  std::vector<float> out(size_t(frames) * cfg_.channels);
  uint64_t done = 0;
  while (done < frames) {
    const uint32_t n = uint32_t(std::min<uint64_t>(frames - done, kBlock));
    update();
    render(out.data() + size_t(done) * cfg_.channels, n);
    done += n;
  }
  update();
  return out;
}

// ---- default mixer ------------------------------------------------------------------------------------------------------------------------------
void build_default_mixer(Graph& g, uint32_t C) {
  const int mix = g.add_node("mix", "gain", C);
  int voice_in = -1;
  for (const char* name : {"sfx", "music", "voice", "ambient"}) {
    const int in = g.add_node(name, "input", C);
    const int bus = g.add_node(std::string(name) + "_bus", "gain", C);
    if (std::string(name) == "voice") voice_in = in;
    if (std::string(name) == "music") {
      const int duck = g.add_node("duck", "compressor", C);  // dialogue ducks music: the voice input keys the compressor
      g.node(duck)->set_param("threshold_db", -34.f);
      g.node(duck)->set_param("ratio", 3.f);
      g.node(duck)->set_param("attack_ms", 25.f);
      g.node(duck)->set_param("release_ms", 450.f);
      g.node(duck)->set_param("knee_db", 6.f);
      g.connect(in, duck);
      g.connect(duck, bus);
    } else {
      g.connect(in, bus);
    }
    g.connect(bus, mix);
  }
  g.connect(voice_in, g.find("duck"), 1.f, true);
  const int rin = g.add_node("reverb", "input", C);
  const int rfx = g.add_node("reverb_fx", "reverb", C);
  g.node(rfx)->set_param("mix", 1.f);
  const int rbus = g.add_node("reverb_bus", "gain", C);
  g.connect(rin, rfx);
  g.connect(rfx, rbus);
  g.connect(rbus, mix);
  const int lim = g.add_node("limiter", "limiter", C);
  const int master = g.add_node("master", "gain", C);
  g.connect(mix, lim);
  g.connect(lim, master);
}

}  // namespace ignis::audio
