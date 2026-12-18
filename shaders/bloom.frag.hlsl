// Bloom downsample (13-tap). Constants: tex[0] source; p0,p1 source texel size; p2 threshold (< 0: no prefilter), p3 soft knee.
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
float3 tap(float2 uv) { return tex_sample(PCU(pc, 0), uv).rgb; }
float4 main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  float2 t = float2(prm(0u), prm(1u));
  float thr = prm(2u), knee = prm(3u);
  float3 a = tap(uv + t * float2(-2.0, -2.0)), b = tap(uv + t * float2(0.0, -2.0)), c = tap(uv + t * float2(2.0, -2.0));
  float3 d = tap(uv + t * float2(-2.0, 0.0)), e = tap(uv), f = tap(uv + t * float2(2.0, 0.0));
  float3 g = tap(uv + t * float2(-2.0, 2.0)), h = tap(uv + t * float2(0.0, 2.0)), i = tap(uv + t * float2(2.0, 2.0));
  float3 j = tap(uv + t * float2(-1.0, -1.0)), k = tap(uv + t * float2(1.0, -1.0));
  float3 l = tap(uv + t * float2(-1.0, 1.0)), m = tap(uv + t * float2(1.0, 1.0));
  float3 col = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
  if (thr >= 0.0) {
    float br = max(max(col.r, col.g), col.b);
    float kk = clamp(br - thr + knee, 0.0, 2.0 * knee);
    float soft = kk * kk / (4.0 * knee + 1e-4);
    col *= max(soft, br - thr) / max(br, 1e-4);
  }
  return float4(col, 1.0);
}
