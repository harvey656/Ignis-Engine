#include "stream/audio_stream.h"

#include <cstring>

#include "audio/decode.h"

namespace ignis::stream {

void AudioFileSource::set_path(ResourceId id, const std::string& path) {
  std::lock_guard<std::mutex> l(m_);
  paths_[id] = path;
}

bool AudioFileSource::load(ResourceId id, uint32_t level, std::vector<uint8_t>* out) {
  if (level != 0) return false;
  std::string path;
  {
    std::lock_guard<std::mutex> l(m_);
    auto it = paths_.find(id);
    if (it == paths_.end()) return false;
    path = it->second;
  }
  audio::DecodedAudio a;
  if (!audio::decode_file(path, &a) || a.fmt.frames == 0) return false;
  out->resize(16 + a.samples.size() * sizeof(float));
  std::memcpy(out->data(), &a.fmt.channels, 4);
  std::memcpy(out->data() + 4, &a.fmt.sample_rate, 4);
  std::memcpy(out->data() + 8, &a.fmt.frames, 8);
  std::memcpy(out->data() + 16, a.samples.data(), a.samples.size() * sizeof(float));
  return true;
}

bool AudioStreamer::add(ResourceId id, const std::string& path, std::string* err) {
  if (clips_.count(id)) return false;
  auto dec = audio::open_decoder_file(path, err);
  if (!dec) return false;
  const audio::PcmFormat f = dec->format();
  Entry e;
  e.streaming = engine_->load_clip(path, err, audio::StreamMode::Always);
  if (!e.streaming) return false;
  source_->set_path(id, path);
  ResourceDesc d;
  d.id = id;
  d.baseline = 1;
  d.level_bytes = {16 + f.frames * f.channels * sizeof(float), 1};
  mgr_->add(d);
  clips_[id] = std::move(e);
  return true;
}

ResourceId AudioStreamer::id_for(const std::string& path, std::string* err) {
  auto it = ids_.find(path);
  if (it != ids_.end()) return it->second;
  const ResourceId id = next_id_++;
  const bool ok = add(id, path, err);
  ids_[path] = ok ? id : 0;
  return ok ? id : 0;
}

void AudioStreamer::bind(audio::SoundBank* bank, audio::AudioSystem* system) {
  bank_ = bank;
  system_ = system;
  if (bank) bank->clip_provider = [this](const std::string& path, audio::StreamMode mode, std::string* err) -> std::shared_ptr<audio::Clip> {
    if (mode == audio::StreamMode::Always) return engine_->load_clip(path, err, mode);   // music and the like: the asset says it lives on disk
    const ResourceId id = id_for(path, err);
    if (!id) return engine_->load_clip(path, err, mode);                                 // unreadable: let the engine report it
    mgr_->demand(id, 0, 1.f);                                                            // about to play: decode it now
    return clip(id);
  };
  if (system) system->clip_demand = [this](const std::string& path, float distance, float range) {
    if (const ResourceId id = id_for(path)) demand_in_range(id, distance, range);
  };
}

void AudioStreamer::unbind() {
  if (bank_) bank_->clip_provider = nullptr;
  if (system_) system_->clip_demand = nullptr;
  bank_ = nullptr;
  system_ = nullptr;
}

bool AudioStreamer::update(uint64_t frame) {
  mgr_->update(frame);
  bool changed = false;
  StreamEvent ev;
  while (mgr_->poll(&ev)) {
    auto it = clips_.find(ev.id);
    if (it == clips_.end()) continue;
    if (ev.kind == StreamEvent::Loaded && ev.level == 0 && ev.data.size() >= 16) {
      auto c = std::make_shared<audio::Clip>();
      c->path = it->second.streaming->path;
      std::memcpy(&c->fmt.channels, ev.data.data(), 4);
      std::memcpy(&c->fmt.sample_rate, ev.data.data() + 4, 4);
      std::memcpy(&c->fmt.frames, ev.data.data() + 8, 8);
      // the audio thread indexes `data` by these: they must describe exactly the samples that came
      if (c->fmt.channels == 0 || c->fmt.channels > 16 || c->fmt.sample_rate == 0 || c->fmt.frames == 0 ||
          uint64_t(ev.data.size() - 16) != c->fmt.frames * c->fmt.channels * sizeof(float)) continue;
      c->streaming = false;
      c->data.resize((ev.data.size() - 16) / sizeof(float));
      std::memcpy(c->data.data(), ev.data.data() + 16, c->data.size() * sizeof(float));
      it->second.decoded = std::move(c);
      changed = true;
    } else if (ev.kind == StreamEvent::Evicted) {
      it->second.decoded.reset();   // voices that already play it keep their own reference
      changed = true;
    }
  }
  return changed;
}

std::shared_ptr<audio::Clip> AudioStreamer::clip(ResourceId id) const {
  auto it = clips_.find(id);
  if (it == clips_.end()) return nullptr;
  return it->second.decoded ? it->second.decoded : it->second.streaming;
}

bool AudioStreamer::resident(ResourceId id) const {
  auto it = clips_.find(id);
  return it != clips_.end() && it->second.decoded;
}

}  // namespace ignis::stream
