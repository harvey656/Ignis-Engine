#include "editor/audio_preview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace ignis::editor {
namespace fs = std::filesystem;
using namespace audio;

AudioPreview::AudioPreview(const EngineConfig& cfg) : engine_(cfg), bank_(engine_) {}

bool AudioPreview::is_audio_file(const std::string& path) {
  std::string e = fs::path(path).extension().string();
  std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return e == ".wav" || e == ".ogg" || e == ".flac" || e == ".mp3" || e == ".sound";
}

ClipInfo AudioPreview::describe(const std::string& path) {
  ClipInfo ci;
  std::string err;
  if (fs::path(path).extension() == ".sound") {
    std::ifstream f(path, std::ios::binary);
    if (!f) { ci.error = "cannot open"; return ci; }
    std::stringstream ss;
    ss << f.rdbuf();
    try {
      const SoundDef d = sound_from_json(json::Value::parse(ss.str()));
      ci.is_sound = true;
      ci.variations = uint32_t(d.clips.size());
      const fs::path first = fs::path(path).parent_path() / d.clips[0];
      auto dec = open_decoder_file(fs::path(d.clips[0]).is_absolute() ? d.clips[0] : first.string(), &err);
      if (!dec) { ci.error = err; return ci; }
      ci.channels = dec->format().channels;
      ci.sample_rate = dec->format().sample_rate;
      ci.seconds = double(dec->format().frames) / double(std::max(1u, dec->format().sample_rate));
      ci.ok = true;
    } catch (const std::exception& e) {
      ci.error = e.what();
    }
    return ci;
  }
  auto dec = open_decoder_file(path, &err);
  if (!dec) { ci.error = err; return ci; }
  ci.channels = dec->format().channels;
  ci.sample_rate = dec->format().sample_rate;
  ci.seconds = double(dec->format().frames) / double(std::max(1u, dec->format().sample_rate));
  ci.ok = true;
  return ci;
}

VoiceId AudioPreview::audition(const std::string& path, std::string* err) {
  stop_audition();
  PlayOverrides ov;
  ov.spatial = 0;
  PlayParams p;
  if (!bank_.prepare(path, &p, ov, err)) return 0;
  p.spatial = false;
  p.priority = 100;
  audition_voice_ = engine_.play(p, err);
  audition_path_ = audition_voice_ ? path : std::string();
  return audition_voice_;
}

void AudioPreview::stop_audition() {
  if (audition_voice_) engine_.stop(audition_voice_, 0.03f);
  audition_voice_ = 0;
  audition_path_.clear();
}

VoiceId AudioPreview::play_source(Document& d, uint64_t uid, std::string* err) {
  const Entity e = d.find(uid);
  if (!e.valid()) return 0;
  const AudioSource* a = d.world.get<AudioSource>(e);
  if (!a || !a->sound[0]) { if (err) *err = "no AudioSource with a sound"; return 0; }
  PlayOverrides ov;
  ov.volume = db_to_gain(a->volume_db);
  ov.pitch = std::pow(2.f, a->pitch_semitones / 12.f);
  ov.loop = a->loop == 1 ? 1 : a->loop == 2 ? 0 : -1;
  ov.bus = a->bus[0] ? a->bus : nullptr;
  ov.spatial = a->flat ? 0 : 1;
  ov.min_distance = a->min_distance;
  ov.max_distance = a->max_distance;
  PlayParams p;
  if (!bank_.prepare(a->sound, &p, ov, err)) return 0;
  if (const WorldMatrix* wm = d.world.get<WorldMatrix>(e)) { p.pos[0] = wm->m.m[12]; p.pos[1] = wm->m.m[13]; p.pos[2] = wm->m.m[14]; }
  return engine_.play(p, err);
}

void AudioPreview::stop_all(float fade) {
  engine_.stop_all(fade);
  audition_voice_ = 0;
  audition_path_.clear();
}

void AudioPreview::set_listener_from_camera(const Mat4& m, float dt) {
  Listener l;
  l.pos[0] = m.m[12]; l.pos[1] = m.m[13]; l.pos[2] = m.m[14];
  l.fwd[0] = -m.m[8]; l.fwd[1] = -m.m[9]; l.fwd[2] = -m.m[10];
  l.up[0] = m.m[4]; l.up[1] = m.m[5]; l.up[2] = m.m[6];
  if (have_prev_ && dt > 1e-4f) {
    for (int i = 0; i < 3; ++i) l.vel[i] = (l.pos[i] - prev_.pos[i]) / dt;
    const float sp = std::sqrt(l.vel[0] * l.vel[0] + l.vel[1] * l.vel[1] + l.vel[2] * l.vel[2]);
    if (sp > 60.f) l.vel[0] = l.vel[1] = l.vel[2] = 0.f;  // a camera jump (framing an object) is not a speed: no Doppler swoosh
  }
  prev_ = l;
  have_prev_ = true;
  engine_.set_listener(l);
}

bool AudioPreview::load_mixer(const std::string& path, std::string* err) {
  if (!load_mixer_file(engine_, path, err)) return false;
  mixer_path_ = path;
  return true;
}
bool AudioPreview::save_mixer(const std::string& path, std::string* err) {
  if (!save_mixer_file(engine_.graph(), path, err)) return false;
  mixer_path_ = path;
  return true;
}
void AudioPreview::reset_mixer() {
  Graph scratch(engine_.sample_rate());
  build_default_mixer(scratch, engine_.channels());
  std::string err;
  apply_mixer(engine_, mixer_to_json(scratch), &err);
  mixer_path_.clear();
}
bool AudioPreview::apply_mixer_json(const std::string& text, std::string* err) {
  try {
    return apply_mixer(engine_, json::Value::parse(text), err);
  } catch (const std::exception& e) {
    if (err) *err = e.what();
    return false;
  }
}

// ---- gizmos ------------------------------------------------------------------------------------------------------------------------------------
namespace {
void circle(LineSink& out, const float c[3], const float u[3], const float v[3], float r, const float col[4], int segs = 40) {
  float prev[3] = {};
  for (int k = 0; k <= segs; ++k) {
    const float a = 6.2831853f * float(k) / float(segs);
    float p[3];
    for (int i = 0; i < 3; ++i) p[i] = c[i] + (u[i] * std::cos(a) + v[i] * std::sin(a)) * r;
    if (k) out.line(prev, p, col, 1.f);
    std::memcpy(prev, p, sizeof prev);
  }
}
void sphere(LineSink& out, const float c[3], float r, const float col[4]) {
  static const float X[3] = {1, 0, 0}, Y[3] = {0, 1, 0}, Z[3] = {0, 0, 1};
  circle(out, c, X, Y, r, col);
  circle(out, c, Y, Z, r, col);
  circle(out, c, X, Z, r, col);
}
void wire_box(LineSink& out, const float c[3], const float ax[3][3], const float h[3], const float col[4]) {
  float p[8][3];
  for (int i = 0; i < 8; ++i)
    for (int k = 0; k < 3; ++k) {
      p[i][k] = c[k];
      for (int j = 0; j < 3; ++j) p[i][k] += ax[j][k] * h[j] * ((i >> j) & 1 ? 1.f : -1.f);
    }
  for (int i = 0; i < 8; ++i)
    for (int j = 0; j < 3; ++j)
      if (!((i >> j) & 1)) out.line(p[i], p[i | (1 << j)], col, 1.f);
}
}  // namespace

void draw_audio(const Document& d, uint64_t uid, LineSink& out, bool selected, SoundBank* bank) {
  const Entity e = d.find(uid);
  if (!e.valid()) return;
  World& w = const_cast<World&>(d.world);
  const WorldMatrix* wm = w.get<WorldMatrix>(e);
  if (!wm) return;
  const float c[3] = {wm->m.m[12], wm->m.m[13], wm->m.m[14]};
  if (const AudioSource* a = w.get<AudioSource>(e); a && !a->flat) {
    float mn = a->min_distance, mx = a->max_distance;
    if ((mn <= 0.f || mx <= 0.f) && bank && a->sound[0]) {
      if (auto def = bank->get(a->sound)) { if (mn <= 0.f) mn = def->min_distance; if (mx <= 0.f) mx = def->max_distance; }
    }
    if (mn <= 0.f) mn = 1.f;
    if (mx <= mn) mx = mn * 2.f;
    const float inner[4] = {0.35f, 0.85f, 1.f, selected ? 0.9f : 0.35f}, outer[4] = {0.35f, 0.6f, 1.f, selected ? 0.6f : 0.2f};
    sphere(out, c, mn, inner);
    sphere(out, c, mx, outer);
  }
  if (const ReverbZone* z = w.get<ReverbZone>(e)) {
    float ax[3][3];
    float sc[3];
    for (int j = 0; j < 3; ++j) {
      sc[j] = std::sqrt(wm->m.m[j * 4] * wm->m.m[j * 4] + wm->m.m[j * 4 + 1] * wm->m.m[j * 4 + 1] + wm->m.m[j * 4 + 2] * wm->m.m[j * 4 + 2]);
      for (int i = 0; i < 3; ++i) ax[j][i] = sc[j] > 1e-8f ? wm->m.m[j * 4 + i] / sc[j] : (i == j ? 1.f : 0.f);
    }
    const float core[4] = {1.f, 0.65f, 0.25f, selected ? 0.95f : 0.4f}, shell[4] = {1.f, 0.65f, 0.25f, selected ? 0.5f : 0.15f};
    if (z->shape == uint32_t(ZoneShape::Box)) {
      const float h[3] = {z->size[0] * sc[0], z->size[1] * sc[1], z->size[2] * sc[2]};
      wire_box(out, c, ax, h, core);
      if (selected && z->blend_distance > 0.f) {
        const float g[3] = {h[0] + z->blend_distance, h[1] + z->blend_distance, h[2] + z->blend_distance};
        wire_box(out, c, ax, g, shell);
      }
    } else {
      const float r = z->size[0] * std::max({sc[0], sc[1], sc[2]});
      sphere(out, c, r, core);
      if (selected && z->blend_distance > 0.f) sphere(out, c, r + z->blend_distance, shell);
    }
  }
  if (const AudioListener* l = w.get<AudioListener>(e); l && !l->disabled) {
    const float col[4] = {0.4f, 1.f, 0.5f, selected ? 1.f : 0.5f};
    const float f[3] = {c[0] - wm->m.m[8] * 1.5f, c[1] - wm->m.m[9] * 1.5f, c[2] - wm->m.m[10] * 1.5f};
    out.line(c, f, col, 2.f);
    const float up[3] = {c[0] + wm->m.m[4] * 0.5f, c[1] + wm->m.m[5] * 0.5f, c[2] + wm->m.m[6] * 0.5f};
    out.line(c, up, col, 1.f);
  }
}

}  // namespace ignis::editor
