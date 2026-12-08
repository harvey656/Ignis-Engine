// Spatialisation maths (pure functions, testable without audio): distance models, Doppler, listener-space direction, speaker panning
// (equal-power sine law for stereo, pairwise vector-base amplitude panning for surround layouts) and the binaural head model.
#pragma once
#include <cstdint>

#include "audio/audio.h"

namespace ignis::audio {

constexpr float kSpeedOfSound = 343.f;  // m/s

enum class Rolloff : uint32_t { None = 0, Inverse = 1, Linear = 2, Exponential = 3 };

// Gain 0..1 at `dist`. Inside min_dist the gain is 1; between min and max it follows the model (factor scales the slope: 1 = reference
// behaviour); beyond max_dist it holds and then fades to silence over a further 25% so far sources become exactly inaudible (and can be culled).
float distance_gain(Rolloff model, float dist, float min_dist, float max_dist, float factor = 1.f);

// Pitch ratio caused by relative motion. `to_emitter` is the unit vector from the listener to the emitter. `factor` scales the effect (0 = off, 1 = physical).
float doppler_ratio(const float listener_vel[3], const float emitter_vel[3], const float to_emitter[3], float factor);

struct Listener {
  float pos[3] = {0, 0, 0};
  float vel[3] = {0, 0, 0};
  float fwd[3] = {0, 0, -1};  // engine convention: cameras look down -Z, +Y is up
  float up[3] = {0, 1, 0};
};

// Direction of `world_pos` as seen by the listener: azimuth in radians (0 = ahead, +pi/2 = to the right, +-pi = behind), elevation (+up), and distance.
struct Direction { float azimuth, elevation, distance; float to_emitter[3]; };
Direction listener_direction(const Listener& l, const float world_pos[3]);

// ---- panning -------------------------------------------------------------------------------------------------------------------------------
// Speaker positions per layout: 1 mono, 2 stereo, 4 quad, 6 5.1 (L R C LFE Ls Rs), 8 7.1 (L R C LFE Ls Rs Lb Rb). Azimuths in degrees, NaN = LFE (never panned to).
struct SpeakerLayout {
  uint32_t channels = 2;
  float azimuth_deg[kMaxChannels] = {};
};
SpeakerLayout speaker_layout(uint32_t channels);

// Per-channel gains (constant power: the squares sum to 1) for a source at (azimuth, elevation). `spread` 0..1 blends towards an even distribution over
// all speakers (a big or very close source). Stereo uses the sine law on the lateral position (so +-90 degrees is hard left / right and sources behind mirror to the front);
// surround layouts use pairwise panning between the neighbouring speakers.
void pan_gains(const SpeakerLayout& layout, float azimuth, float elevation, float spread, float out[kMaxChannels]);

// ---- binaural head model (headphones) -------------------------------------------------------------------------------------------------------
struct BinauralParams {
  float delay_left, delay_right;     // seconds (one of them is 0)
  float lp_left_hz, lp_right_hz;     // head-shadow one-pole low-pass cut-offs
  float gain_left, gain_right;       // interaural level difference (linear)
};
// Spherical head (Woodworth) delay, shadowing of the far ear, and a darker, quieter rear hemisphere.
BinauralParams binaural_params(float azimuth, float elevation);

}  // namespace ignis::audio
