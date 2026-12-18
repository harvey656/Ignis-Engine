// Auto exposure, step 1: the HDR image (tex[0]) metered into a 64 x 64 grid of average log2 luminance (16 taps a cell).
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float4 main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  const float cell = 1.0 / 64.0;
  float2 base = floor(uv * 64.0) * cell;
  float s = 0.0;
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x) {
      float3 c = tex_level(PCU(pc, 0), base + (float2(x, y) + 0.5) * (0.25 * cell), 0.0).rgb;
      float l = dot(c, float3(0.2126, 0.7152, 0.0722));
      s += log2(clamp(l, 1e-5, 6.0e4));   // also maps NaN / Inf to the range
    }
  return float4(s / 16.0, 0.0, 0.0, 1.0);
}
