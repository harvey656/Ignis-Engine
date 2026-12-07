// Animation preview for the editor: plays the glTF clips of imported models on the live scene and lets morph weights be dragged, without ever
// touching the document's undo history. The first change opens a Document::begin_simulation(true) session (the document is locked); stop()
// restores the scene exactly (poses, weights, selection).
#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "asset/animation.h"
#include "editor/document.h"

namespace ignis::editor {

class AnimationPreview {
public:
  explicit AnimationPreview(Document& doc) : doc_(doc) {}
  ~AnimationPreview() { stop(); }
  AnimationPreview(const AnimationPreview&) = delete;
  AnimationPreview& operator=(const AnimationPreview&) = delete;

  struct Clip {
    size_t asset = 0;  // index into Document::imported()
    size_t index = 0;  // animation index inside the glTF
    std::string label;
    float duration = 0.f;
  };
  // Every clip of every imported glTF (files that cannot be read are skipped).
  const std::vector<Clip>& clips();

  bool available() const { return !doc_.simulating(); }  // not while Simulate runs
  bool active() { sync(); return started_; }
  int clip() const { return clip_; }  // index into clips(), -1: none chosen

  // Chooses a clip (paused, at t = 0) and applies its pose to every instance of that asset. False when the preview is unavailable.
  bool select(int clip_index);
  void play(bool on);
  bool playing() const { return playing_; }
  void set_loop(bool on);
  bool loop() const { return loop_; }
  void set_speed(float s) { speed_ = s; }
  float speed() const { return speed_; }
  float time() const { return time_; }
  float duration() const;
  void seek(float t);   // scrub: clamps to [0, duration], applies the pose
  void tick(float dt);  // advances while playing

  // Sets a morph weight of an entity; opens the preview session. False for entities without MorphWeights or a target out of range.
  bool set_morph(uint64_t uid, size_t target, float w);
  // Ends the session and puts the scene back as it was.
  void stop();
  uint32_t instances() const { return uint32_t(animators_.size()); }

private:
  void sync();   // the document was reset under us (new / opened project): forget the session
  bool begin();
  void rebuild();
  void apply();
  Document& doc_;
  std::vector<Clip> clips_;
  std::vector<std::string> clip_paths_;  // imports the clip list was built for
  std::vector<std::shared_ptr<const gltf::Animation>> anims_;  // parallel to clips_
  std::vector<Animator> animators_;
  int clip_ = -1;
  bool started_ = false, playing_ = false, loop_ = true;
  float speed_ = 1.f, time_ = 0.f;
};

}  // namespace ignis::editor
