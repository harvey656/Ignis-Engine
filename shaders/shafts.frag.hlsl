// Light shafts (crepuscular rays): the bright sky around the sun or moon, blurred along lines towards it, so gaps in the clouds and the
// edges of what stands in front of it throw rays across the picture. Two modes (u[3]):
// 0, the rays (half size): tex[0] the lit image (linear), tex[1] the depth (1 = sky); p0,p1 the light's position (uv), p2 strength,
//    p3 how far off screen the light is (0 on screen .. 1 too far: none), p4 aspect (w / h), p5..p7 the brightest a sky sample counts (rgb,
//    so the disc itself does not swamp the rays); u[4] the frame (moves the samples' start).
// 1, composite (full size): tex[0] the lit image + tex[1] the rays (linear, scaled up).
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
float4 main(float4 frag : SV_Position, IG_LOC(0) float2 vUV : TEXCOORD0) : SV_Target {
  if (PCU(pc, 3) == 1u) return float4(tex_level(PCU(pc, 0), vUV, 0.0).rgb + tex_level(PCU(pc, 1), vUV, 0.0).rgb, 1.0);
  const int N = 48;
  float2 sun = float2(prm(0u), prm(1u));
  float2 dlt = (sun - vUV) * (0.85 / float(N));
  float j = frac(52.9829189 * frac(dot(frag.xy, float2(0.06711056, 0.00583715))) + 0.618034 * float(PCU(pc, 4) & 1023u));
  float2 uv = vUV + dlt * j;
  float3 cap = float3(prm(5u), prm(6u), prm(7u));
  float3 acc = 0.0;
  float w = 1.0;
  for (int i = 0; i < N; ++i) {
#if IGNIS_DXIL
    const int2 dsz = tex_size(PCU(pc, 1));   // D3D12 reads the depth texel (the D32 copy is not filtered there)
    if (tex_load(PCU(pc, 1), clamp(int2(uv * float2(dsz)), int2(0, 0), dsz - 1)).r >= 1.0) {
#else
    if (tex_level(PCU(pc, 1), uv, 0.0).r >= 1.0) {
#endif
      float2 o = (uv - sun) * float2(prm(4u), 1.0);
      acc += min(tex_level(PCU(pc, 0), uv, 0.0).rgb, cap) * (w * exp(-dot(o, o) * 8.0));
    }
    w *= 0.96;
    uv += dlt;
  }
  return float4(acc * (prm(2u) * (1.0 - prm(3u)) / float(N)), 1.0);
}
