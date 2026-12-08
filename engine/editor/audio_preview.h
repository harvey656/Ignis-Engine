// Audio in the editor: one engine (and one audio device, opened by the app) shared by auditioning assets, previewing a source in the scene, and
// simulating. Owns the project's mixer description so a simulation, the audition and the Audio panel all hear the same mixer.
#pragma once
#include <memory>
#include <string>

#include "audio/audio_scene.h"
#include "audio/mixer_file.h"
#include "editor/document.h"
#include "editor/physics_gizmos.h"  // LineSink

namespace ignis::editor {

struct ClipInfo {
  bool ok = false;
  std::string error;
  double seconds = 0;
  uint32_t channels = 0, sample_rate = 0;
  uint32_t variations = 1;   // clips in a .sound
  bool is_sound = false;     // a .sound asset (else a raw clip)
};

class AudioPreview {
public:
  explicit AudioPreview(const audio::EngineConfig& cfg = {});
  audio::Engine& engine() { return engine_; }
  audio::SoundBank& bank() { return bank_; }

  // Plays a clip or .sound asset "in the head" (not positioned). Replaces the previous audition. 0 + *err on failure.
  audio::VoiceId audition(const std::string& path, std::string* err = nullptr);
  void stop_audition();
  bool auditioning() const { return audition_voice_ != 0 && engine_.is_playing(audition_voice_); }
  const std::string& audition_path() const { return audition_path_; }
  // Plays the AudioSource of an entity from its place in the scene (the editor camera listens). 0 when the entity has none / it cannot play.
  audio::VoiceId play_source(Document& d, uint64_t uid, std::string* err = nullptr);
  void stop_all(float fade = 0.05f);
  // The editor's viewport camera is the listener (world matrix of the camera: looks down -Z).
  void set_listener_from_camera(const Mat4& camera_world, float dt);
  void update() { engine_.update(); }

  static ClipInfo describe(const std::string& path);
  static bool is_audio_file(const std::string& path);  // wav / ogg / flac / mp3 / .sound

  // ---- the project mixer ----
  const std::string& mixer_path() const { return mixer_path_; }
  bool load_mixer(const std::string& path, std::string* err = nullptr);
  bool save_mixer(const std::string& path, std::string* err = nullptr);
  void reset_mixer();  // back to the default mixer
  bool apply_mixer_json(const std::string& text, std::string* err = nullptr);
  std::string mixer_json() { return audio::mixer_to_json(engine_.graph()).dump(2); }

private:
  audio::Engine engine_;
  audio::SoundBank bank_;
  audio::VoiceId audition_voice_ = 0;
  std::string audition_path_, mixer_path_;
  audio::Listener prev_;
  bool have_prev_ = false;
};

// Range gizmos of the audio components of an entity: AudioSource min / max distance spheres, ReverbZone volume + blend shell, the listener's axes.
// `bank` (optional) resolves the distances a .sound asset defines when the component leaves them at 0.
void draw_audio(const Document& d, uint64_t uid, LineSink& out, bool selected, audio::SoundBank* bank = nullptr);

}  // namespace ignis::editor
