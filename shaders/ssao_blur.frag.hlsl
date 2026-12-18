// Depth-aware 5x5 blur of the raw occlusion. Constants: tex[0] ao, tex[1] depth; p0,p1 size, p2 near, p3 far.
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
float main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  int2 sz = int2(int(prm(0u)), int(prm(1u)));
  float n = prm(2u), f = prm(3u);
  int2 px = int2(frag.xy);
  float zc = tex_load(PCU(pc, 1), px).r;
  float lc = n * f / (f - zc * (f - n));
  float sum = 0.0, wsum = 0.0;
  for (int y = -2; y <= 2; ++y)
    for (int x = -2; x <= 2; ++x) {
      int2 q = clamp(px + int2(x, y), int2(0, 0), sz - 1);
      float z = tex_load(PCU(pc, 1), q).r;
      float l = n * f / (f - z * (f - n));
      float w = abs(l - lc) < 0.03 * lc + 0.02 ? 1.0 : 0.0;
      sum += w * tex_load(PCU(pc, 0), q).r;
      wsum += w;
    }
  return wsum > 0.0 ? sum / wsum : 1.0;
}
