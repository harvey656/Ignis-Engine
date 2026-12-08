// Audio core types. Everything on the audio thread works in fixed blocks of kBlock frames of 32-bit float, planar, up to kMaxChannels.
// No allocation, locks or syscalls happen while a block is processed (see docs/AUDIO.md).
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ignis::audio {

constexpr uint32_t kBlock = 128;       // frames per processing block (2.7 ms at 48 kHz)
constexpr uint32_t kMaxChannels = 8;   // up to 7.1
constexpr float kPi = 3.14159265358979f;

// Channel layouts follow the usual order: stereo L R; 5.1 L R C LFE Ls Rs; 7.1 L R C LFE Ls Rs Lb Rb.
struct Block {
  uint32_t channels = 2;
  alignas(32) float ch[kMaxChannels][kBlock];
  void clear() { std::memset(ch, 0, sizeof ch); }
};

inline float db_to_gain(float db) { return std::pow(10.f, db * 0.05f); }
inline float gain_to_db(float g) { return 20.f * std::log10(std::max(g, 1e-9f)); }
inline float flush_denormal(float x) { return std::fabs(x) < 1e-20f ? 0.f : x; }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// dst += src * gain, adapting the channel count: equal counts map 1:1, mono fans out to every channel, anything folds to mono by averaging,
// 5.1 / 7.1 fold to stereo with the standard -3 dB centre / surround weights, other mismatches copy the common channels.
void mix_add(Block& dst, const Block& src, float gain);
// Linear gain ramp from g0 (first frame) to g1 (last frame), added: dst += src * ramp.
void mix_add_ramp(Block& dst, const Block& src, float g0, float g1);

// A parameter written by any thread and read by the audio thread: `set` publishes a target, the audio thread calls `advance` once per block.
class Param {
public:
  Param() = default;
  void init(float v) { target_.store(v, std::memory_order_relaxed); cur_ = v; }
  void set(float v) { target_.store(v, std::memory_order_relaxed); }
  float target() const { return target_.load(std::memory_order_relaxed); }
  // One-pole smoothing towards the target per block (alpha 1 = jump). Returns the value to use for this block.
  float advance(float alpha = 0.35f) {
    const float t = target();
    cur_ += (t - cur_) * alpha;
    if (std::fabs(t - cur_) < 1e-6f * (1.f + std::fabs(t))) cur_ = t;
    return cur_;
  }
  // Gain-style: returns the previous value and the new one so the caller can ramp across the block without zipper noise.
  void ramp(float& from, float& to) {
    from = cur_;
    to = target();
    cur_ = to;
  }
  float current() const { return cur_; }
private:
  std::atomic<float> target_{0.f};
  float cur_ = 0.f;
};

}  // namespace ignis::audio
