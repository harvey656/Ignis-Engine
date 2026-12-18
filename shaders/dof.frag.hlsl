// Depth of field: a gather blur whose radius follows the circle of confusion of the pre-pass depth.
// Constants: tex[0] HDR colour (linear sampler), tex[1] pre-pass depth (r = clip depth); p0,p1 size in pixels, p2 near, p3 far, p4 focus (m), p5 sharp range (m), p6 max blur (px).
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
float coc_at(int2 q, int2 sz) {
  float z = tex_load(PCU(pc, 1), clamp(q, int2(0, 0), sz - 1)).r;
  float n = prm(2u), f = prm(3u);
  float l = z >= 1.0 ? f : n * f / (f - z * (f - n));
  float d = abs(l - prm(4u)) - prm(5u);
  return prm(6u) * saturate(d / (0.5 * prm(4u) + 1.0));
}
float4 main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  int2 sz = int2(int(prm(0u)), int(prm(1u)));
  int2 px = int2(frag.xy);
  float c0 = coc_at(px, sz);
  float3 sum = tex_load(PCU(pc, 0), px).rgb;
  if (c0 < 0.5) return float4(sum, 1.0);
  float wsum = 1.0;
  sum = tex_level(PCU(pc, 0), uv, 0.0).rgb;
  const int N = 32;
  for (int i = 0; i < N; ++i) {
    float r = sqrt((float(i) + 0.5) / float(N)) * c0;
    float a = float(i) * 2.39996323;
    float2 off = float2(cos(a), sin(a)) * r;
    int2 q = clamp(px + int2(round(off)), int2(0, 0), sz - 1);
    float cs = coc_at(q, sz);
    float w = saturate(cs - r + 1.0);   // a tap lands here only if its own blur reaches this far (keeps sharp foreground out of the background)
    sum += w * tex_level(PCU(pc, 0), (float2(q) + 0.5) / float2(sz), 0.0).rgb;
    wsum += w;
  }
  return float4(sum / wsum, 1.0);
}
