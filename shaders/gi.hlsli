// Lumina GI: diffuse light from the probe volume (render/scene_view.h GiFrame; the CPU twin is gi::ProbeVolume::irradiance).
// Needs ignis.hlsli (S, tex_level). Returns irradiance / pi (as envDiffuse) and in `cover` how much of it to use (0 outside the volume).
#ifndef IGNIS_GI_HLSLI
#define IGNIS_GI_HLSLI
#define kGiBase 175u

bool giOn() { return (asuint(S(kGiBase).w) & 1u) != 0u; }

float2 giOct(float3 d) {
  d /= (abs(d.x) + abs(d.y) + abs(d.z));
  float2 e = float2(d.x, d.z);
  if (d.y < 0.0) e = (1.0 - abs(e.yx)) * float2(e.x >= 0.0 ? 1.0 : -1.0, e.y >= 0.0 ? 1.0 : -1.0);
  return e;
}
// uv in an atlas of tiles (`inner` texels + a one-texel border) for direction d of the probe in tile (col, row)
float2 giTileUV(uint col, uint row, float3 d, float inner, float2 atlas) {
  float2 t = float2(float(col), float(row)) * (inner + 2.0) + 1.0 + (giOct(d) * 0.5 + 0.5) * inner;
  return t / atlas;
}

float3 giIrradiance(float3 P, float3 N, float3 view, out float cover) {
  cover = 0.0;
  if (!giOn()) return float3(0.0, 0.0, 0.0);
  float4 g0 = S(kGiBase), g1 = S(kGiBase + 1u), g3 = S(kGiBase + 3u);
  uint4 g2 = asuint(S(kGiBase + 2u));
  uint3 cnt = max(g2.xyz, uint3(1u, 1u, 1u));
  uint irrSlot = g2.w, distSlot = asuint(g3.z);
  float2 irrAtlas = float2(float(cnt.x * cnt.y * 8u), float(cnt.z * 8u));
  float2 distAtlas = float2(float(cnt.x * cnt.y * 16u), float(cnt.z * 16u));
  float3 Pb = P + N * g3.x - view * g3.y;
  float3 gp = (Pb - g0.xyz) / g1.xyz;
  float3 hi = float3(cnt) - 1.0;
  float3 out3 = max(-gp, gp - hi);
  float outside = max(out3.x, max(out3.y, out3.z));
  int3 base = int3(clamp(floor(gp), float3(0.0, 0.0, 0.0), max(hi - 1.0, float3(0.0, 0.0, 0.0))));
  float3 alpha = clamp(gp - float3(base), 0.0, 1.0);
  float3 sum = float3(0.0, 0.0, 0.0);
  float ws = 0.0;
  for (uint k = 0u; k < 8u; ++k) {
    int3 off = int3(int(k & 1u), int((k >> 1) & 1u), int((k >> 2) & 1u));
    int3 idx = base + off;
    if (any(idx > int3(hi))) continue;
    float3 tri3 = lerp(1.0 - alpha, alpha, float3(off));
    uint col = uint(idx.x) + uint(idx.y) * cnt.x, row = uint(idx.z);
    float4 irr = tex_level(irrSlot, giTileUV(col, row, N, 6.0, irrAtlas), 0.0);
    if (irr.a < 0.5) continue;   // a probe inside geometry, or not traced yet
    float3 pp = g0.xyz + float3(idx) * g1.xyz;
    float3 toProbe = normalize(pp - P);
    float wrap = (dot(toProbe, N) + 1.0) * 0.5;
    float w = wrap * wrap + 0.2;
    float3 pb = Pb - pp;
    float d = length(pb);
    float2 m = tex_level(distSlot, giTileUV(col, row, d > 0.0 ? pb / d : N, 14.0, distAtlas), 0.0).rg;
    if (d > m.x) {
      float var = abs(m.x * m.x - m.y), diff = d - m.x;
      float ch = var / (var + diff * diff);
      w *= max(0.05, ch * ch * ch);
    }
    w = max(1e-6, w);
    if (w < 0.2) w *= w * w / 0.04;
    w *= tri3.x * tri3.y * tri3.z;
    sum += irr.rgb * w;
    ws += w;
  }
  if (ws <= 0.0) return float3(0.0, 0.0, 0.0);
  cover = clamp(1.0 - outside, 0.0, 1.0);
  return sum / ws * g1.w;
}
#endif
