#include "audio/sound.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace ignis::audio {
namespace {

const char* const kSelectNames[] = {"random", "sequence", "shuffle"};
const char* const kRolloffNames[] = {"none", "inverse", "linear", "exponential"};
const char* const kStreamNames[] = {"auto", "always", "never"};

[[noreturn]] void bad(const std::string& key, const std::string& what) { throw std::runtime_error("sound: '" + key + "' " + what); }

double num(const json::Value& v, const std::string& key) {
  if (!v.is_number()) bad(key, "must be a number");
  return v.as_number();
}
void range(const json::Value& v, const std::string& key, float out[2], float lo, float hi) {
  if (v.is_number()) out[0] = out[1] = float(v.as_number());
  else if (v.is_array() && v.as_array().size() == 2 && v.as_array()[0].is_number() && v.as_array()[1].is_number()) {
    out[0] = float(v.as_array()[0].as_number());
    out[1] = float(v.as_array()[1].as_number());
  } else bad(key, "must be a number or [min, max]");
  if (out[0] > out[1]) std::swap(out[0], out[1]);
  if (out[0] < lo || out[1] > hi) bad(key, "is out of range (" + std::to_string(lo) + " .. " + std::to_string(hi) + ")");
}
template <size_t N>
uint32_t choice(const json::Value& v, const std::string& key, const char* const (&names)[N]) {
  if (!v.is_string()) bad(key, "must be a string");
  for (size_t i = 0; i < N; ++i)
    if (v.as_string() == names[i]) return uint32_t(i);
  std::string all;
  for (size_t i = 0; i < N; ++i) all += (i ? ", " : "") + std::string(names[i]);
  bad(key, "must be one of: " + all);
}

}  // namespace

SoundDef sound_from_json(const json::Value& v) {
  if (!v.is_object()) throw std::runtime_error("sound: the document must be an object");
  SoundDef d;
  static const char* const known[] = {"format", "version", "clip", "clips", "select", "volume", "pitch", "loop", "bus", "priority", "stream", "spatial",
                                       "attenuation", "doppler", "spread", "air_absorption", "reverb_send", "fade_in"};
  for (const auto& [k, val] : v.as_object()) {
    (void)val;
    if (std::find_if(std::begin(known), std::end(known), [&](const char* n) { return k == n; }) == std::end(known)) bad(k, "is not a known key");
  }
  if (const auto* f = v.find("format"); f && (!f->is_string() || f->as_string() != "ignis-sound")) bad("format", "must be \"ignis-sound\"");
  if (const auto* c = v.find("clip")) {
    if (!c->is_string()) bad("clip", "must be a string");
    d.clips.push_back(c->as_string());
  }
  if (const auto* c = v.find("clips")) {
    if (!c->is_array()) bad("clips", "must be an array of strings");
    for (const auto& e : c->as_array()) {
      if (!e.is_string()) bad("clips", "must be an array of strings");
      d.clips.push_back(e.as_string());
    }
  }
  if (d.clips.empty()) bad("clips", "needs at least one clip");
  if (const auto* x = v.find("select")) d.select = Select(choice(*x, "select", kSelectNames));
  if (const auto* x = v.find("volume")) range(*x, "volume", d.volume, 0.f, 16.f);
  if (const auto* x = v.find("pitch")) range(*x, "pitch", d.pitch, 0.05f, 16.f);
  if (const auto* x = v.find("loop")) { if (!x->is_bool()) bad("loop", "must be true or false"); d.loop = x->as_bool(); }
  if (const auto* x = v.find("bus")) { if (!x->is_string() || x->as_string().empty()) bad("bus", "must be a non-empty string"); d.bus = x->as_string(); }
  if (const auto* x = v.find("priority")) { const double p = num(*x, "priority"); if (p < 0 || p > 100) bad("priority", "must be 0..100"); d.priority = int(p); }
  if (const auto* x = v.find("stream")) d.stream = StreamMode(choice(*x, "stream", kStreamNames));
  if (const auto* x = v.find("spatial")) { if (!x->is_bool()) bad("spatial", "must be true or false"); d.spatial = x->as_bool(); }
  if (const auto* a = v.find("attenuation")) {
    if (!a->is_object()) bad("attenuation", "must be an object");
    for (const auto& [k, val] : a->as_object()) {
      if (k == "model") d.rolloff = Rolloff(choice(val, "attenuation.model", kRolloffNames));
      else if (k == "min_distance") d.min_distance = float(num(val, "attenuation.min_distance"));
      else if (k == "max_distance") d.max_distance = float(num(val, "attenuation.max_distance"));
      else if (k == "rolloff") d.rolloff_factor = float(num(val, "attenuation.rolloff"));
      else bad("attenuation." + k, "is not a known key");
    }
    if (d.min_distance <= 0.f) bad("attenuation.min_distance", "must be > 0");
    if (d.max_distance <= d.min_distance) bad("attenuation.max_distance", "must be larger than min_distance");
  }
  if (const auto* x = v.find("doppler")) { d.doppler = float(num(*x, "doppler")); if (d.doppler < 0 || d.doppler > 10) bad("doppler", "must be 0..10"); }
  if (const auto* x = v.find("spread")) { d.spread = float(num(*x, "spread")); if (d.spread < 0 || d.spread > 1) bad("spread", "must be 0..1"); }
  if (const auto* x = v.find("air_absorption")) { d.air_absorption = float(num(*x, "air_absorption")); if (d.air_absorption < 0 || d.air_absorption > 4) bad("air_absorption", "must be 0..4"); }
  if (const auto* x = v.find("reverb_send")) { d.reverb_send = float(num(*x, "reverb_send")); if (d.reverb_send < 0 || d.reverb_send > 4) bad("reverb_send", "must be 0..4"); }
  if (const auto* x = v.find("fade_in")) { d.fade_in_s = float(num(*x, "fade_in")); if (d.fade_in_s < 0 || d.fade_in_s > 60) bad("fade_in", "must be 0..60 seconds"); }
  return d;
}

json::Value sound_to_json(const SoundDef& d) {
  auto rng = [](const float r[2]) {
    if (r[0] == r[1]) return json::Value(double(r[0]));
    json::Value a = json::Value::array();
    a.push(double(r[0]));
    a.push(double(r[1]));
    return a;
  };
  json::Value o = json::Value::object();
  o.set("format", "ignis-sound");
  o.set("version", 1);
  json::Value clips = json::Value::array();
  for (const auto& c : d.clips) clips.push(c);
  o.set("clips", clips);
  o.set("select", kSelectNames[uint32_t(d.select)]);
  o.set("volume", rng(d.volume));
  o.set("pitch", rng(d.pitch));
  o.set("loop", d.loop);
  o.set("bus", d.bus);
  o.set("priority", d.priority);
  o.set("stream", kStreamNames[uint32_t(d.stream)]);
  o.set("spatial", d.spatial);
  json::Value a = json::Value::object();
  a.set("model", kRolloffNames[uint32_t(d.rolloff)]);
  a.set("min_distance", double(d.min_distance));
  a.set("max_distance", double(d.max_distance));
  a.set("rolloff", double(d.rolloff_factor));
  o.set("attenuation", a);
  o.set("doppler", double(d.doppler));
  o.set("spread", double(d.spread));
  o.set("air_absorption", double(d.air_absorption));
  o.set("reverb_send", double(d.reverb_send));
  o.set("fade_in", double(d.fade_in_s));
  return o;
}

// ---- SoundBank ------------------------------------------------------------------------------------------------------------------------------
float SoundBank::random01() {
  rng_ ^= rng_ >> 12;
  rng_ ^= rng_ << 25;
  rng_ ^= rng_ >> 27;
  const uint64_t r = rng_ * 0x2545F4914F6CDD1Dull;
  return float(double(r >> 11) / double(1ull << 53));
}

void SoundBank::add(const std::string& name, const SoundDef& def) {
  Entry e;
  e.def = std::make_shared<SoundDef>(def);
  cache_[name] = std::move(e);
}

void SoundBank::reload() {
  for (auto it = cache_.begin(); it != cache_.end();) {  // code-defined entries (nothing on disk under that name) are kept
    std::error_code ec;
    if (std::filesystem::exists(it->first, ec)) it = cache_.erase(it);
    else ++it;
  }
}

SoundBank::Entry* SoundBank::find(const std::string& path, std::string* err) {
  if (auto it = cache_.find(path); it != cache_.end()) return &it->second;
  Entry e;
  const std::filesystem::path p(path);
  e.dir = p.has_parent_path() ? p.parent_path().string() : std::string();
  if (p.extension() == ".sound") {
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (err) *err = path + ": cannot open sound file"; return nullptr; }
    std::stringstream ss;
    ss << f.rdbuf();
    try {
      e.def = std::make_shared<SoundDef>(sound_from_json(json::Value::parse(ss.str())));
    } catch (const std::exception& ex) {
      if (err) *err = path + ": " + ex.what();
      return nullptr;
    }
  } else {
    e.def = std::make_shared<SoundDef>();  // a raw clip: defaults, the path is the clip
    e.def->clips.push_back(path);
    e.dir.clear();
  }
  return &(cache_[path] = std::move(e));
}

std::shared_ptr<const SoundDef> SoundBank::get(const std::string& path, std::string* err) {
  Entry* e = find(path, err);
  return e ? e->def : nullptr;
}

size_t SoundBank::pick(Entry& e) {
  const size_t n = e.def->clips.size();
  if (n == 1) return 0;
  switch (e.def->select) {
    case Select::Sequence: return e.next++ % n;
    case Select::Shuffle: {
      if (e.bag.empty()) {  // refill; never start the new bag with the clip that just played
        for (size_t i = 0; i < n; ++i) e.bag.push_back(i);
        for (size_t i = n - 1; i > 0; --i) std::swap(e.bag[i], e.bag[size_t(random01() * float(i + 1)) % (i + 1)]);
        if (e.last >= 0 && e.bag.back() == size_t(e.last)) std::swap(e.bag.back(), e.bag.front());
      }
      const size_t i = e.bag.back();
      e.bag.pop_back();
      return i;
    }
    default: return std::min(n - 1, size_t(random01() * float(n)));
  }
}

bool SoundBank::clip_paths(const std::string& path, std::vector<std::string>* out, float* max_distance) {
  out->clear();
  Entry* e = find(path, nullptr);
  if (!e) return false;
  for (const std::string& c : e->def->clips)
    out->push_back(!e->dir.empty() && std::filesystem::path(c).is_relative() ? (std::filesystem::path(e->dir) / c).generic_string() : c);
  if (max_distance) *max_distance = e->def->max_distance;
  return true;
}

bool SoundBank::prepare(const std::string& path, PlayParams* out, const PlayOverrides& ov, std::string* err) {
  Entry* e = find(path, err);
  if (!e) return false;
  const SoundDef& d = *e->def;
  const size_t idx = pick(*e);
  e->last = int(idx);
  std::string clip_path = d.clips[idx];
  if (!e->dir.empty() && std::filesystem::path(clip_path).is_relative()) clip_path = (std::filesystem::path(e->dir) / clip_path).generic_string();
  auto clip = clip_provider ? clip_provider(clip_path, d.stream, err) : engine_.load_clip(clip_path, err, d.stream);
  if (!clip) return false;
  PlayParams p;
  p.clip = std::move(clip);
  p.bus = (ov.bus && *ov.bus) ? ov.bus : d.bus;
  p.volume = (d.volume[0] + (d.volume[1] - d.volume[0]) * random01()) * ov.volume;
  p.pitch = (d.pitch[0] * std::pow(d.pitch[1] / d.pitch[0], random01())) * ov.pitch;  // geometric: equal-probability musical intervals
  p.loop = ov.loop >= 0 ? ov.loop != 0 : d.loop;
  p.fade_in_s = d.fade_in_s;
  p.priority = d.priority;
  p.spatial = ov.spatial >= 0 ? ov.spatial != 0 : d.spatial;
  p.rolloff = d.rolloff;
  p.min_distance = ov.min_distance > 0.f ? ov.min_distance : d.min_distance;
  p.max_distance = ov.max_distance > 0.f ? ov.max_distance : d.max_distance;
  if (p.max_distance <= p.min_distance) p.max_distance = p.min_distance * 2.f;
  p.rolloff_factor = d.rolloff_factor;
  p.doppler = d.doppler;
  p.spread = d.spread;
  p.air_absorption = d.air_absorption;
  *out = std::move(p);
  return true;
}

VoiceId SoundBank::play(const std::string& path, const float* pos, const PlayOverrides& ov, std::string* err) {
  PlayParams p;
  if (!prepare(path, &p, ov, err)) return 0;
  if (pos) { p.pos[0] = pos[0]; p.pos[1] = pos[1]; p.pos[2] = pos[2]; } else if (ov.spatial < 0) p.spatial = false;
  return engine_.play(p, err);
}

}  // namespace ignis::audio
