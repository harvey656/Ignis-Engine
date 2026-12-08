#include "audio/audio.h"

namespace ignis::audio {

namespace {
// Row-major mixing matrix weights for folding multichannel to stereo (L R C LFE Ls Rs [Lb Rb]).
void fold_to_stereo(Block& dst, const Block& src, float g0, float g1) {
  const float kc = 0.70710678f;
  for (uint32_t i = 0; i < kBlock; ++i) {
    const float t = kBlock > 1 ? float(i) / float(kBlock - 1) : 1.f;
    const float g = g0 + (g1 - g0) * t;
    float l = src.ch[0][i], r = src.ch[1][i];
    if (src.channels >= 3) { l += kc * src.ch[2][i]; r += kc * src.ch[2][i]; }
    if (src.channels >= 6) { l += kc * src.ch[4][i]; r += kc * src.ch[5][i]; }
    if (src.channels >= 8) { l += kc * src.ch[6][i]; r += kc * src.ch[7][i]; }
    dst.ch[0][i] += l * g;
    dst.ch[1][i] += r * g;
  }
}
}  // namespace

void mix_add_ramp(Block& dst, const Block& src, float g0, float g1) {
  const uint32_t D = dst.channels, S = src.channels;
  if (g0 == 0.f && g1 == 0.f) return;
  if (D == 2 && S > 2) { fold_to_stereo(dst, src, g0, g1); return; }
  const float step = (g1 - g0) / float(kBlock > 1 ? kBlock - 1 : 1);
  auto add = [&](uint32_t d, uint32_t s, float w) {
    float g = g0 * w;
    const float st = step * w;
    for (uint32_t i = 0; i < kBlock; ++i, g += st) dst.ch[d][i] += src.ch[s][i] * g;
  };
  if (S == D) { for (uint32_t c = 0; c < D; ++c) add(c, c, 1.f); }
  else if (S == 1) { for (uint32_t c = 0; c < D; ++c) add(c, 0, 1.f); }
  else if (D == 1) { for (uint32_t c = 0; c < S; ++c) add(0, c, 1.f / float(S)); }
  else if (D > S) { for (uint32_t c = 0; c < S; ++c) add(c, c, 1.f); }
  else { for (uint32_t c = 0; c < S; ++c) add(c % D, c, float(D) / float(S)); }
}

void mix_add(Block& dst, const Block& src, float gain) { mix_add_ramp(dst, src, gain, gain); }

}  // namespace ignis::audio
