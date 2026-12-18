// Tone mapping + bloom composite. Constants: tex[0] HDR scene, tex[1..4] bloom levels (~0 = none), p0 bloom intensity, p1 exposure, p2 contrast, p3 saturation, p4 vignette,
// tex[5] the auto exposure (log2, 1 x 1; ~0 = none).
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
// ACES filmic (Narkowicz fit). Output is linear; the sRGB target applies the OETF.
float3 aces(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }
float4 main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  float3 col = tex_sample(PCU(pc, 0), uv).rgb;
  if (PCU(pc, 1) != 0xFFFFFFFFu) {
    float3 b = 0.0;
    for (uint i = 1u; i <= 4u; ++i) b += tex_sample(PCU(pc, i), uv).rgb;
    col += b * (0.25 * PCF(pc, 8));
  }
  float exposure = PCF(pc, 9), contrast = PCF(pc, 10), saturation = PCF(pc, 11), vignette = PCF(pc, 12);
  if (PCU(pc, 5) != 0xFFFFFFFFu) exposure *= exp2(tex_load(PCU(pc, 5), int2(0, 0)).r);
  if (exposure != 1.0) col *= exposure;
  col = aces(col);
  if (saturation != 1.0) { float l = dot(col, float3(0.2126, 0.7152, 0.0722)); col = max(lerp(l.xxx, col, saturation), 0.0); }
  if (contrast != 1.0) col = saturate(0.18 * pow(col / 0.18, contrast.xxx));   // about mid grey (linear)
  if (vignette > 0.0) { float2 d = (uv - 0.5) * 1.4142; col *= 1.0 - vignette * smoothstep(0.35, 1.2, length(d)); }
  return float4(col, 1.0);
}
