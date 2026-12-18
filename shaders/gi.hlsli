// Lumina GI: diffuse light from the probe volume (render/scene_view.h GiFrame; the CPU twin is gi::ProbeVolume::irradiance).
// Needs ignis.hlsli (S, tex_level). Returns irradiance / pi (as envDiffuse) and in `cover` how much of it to use (0 outside the volume).
#ifndef IGNIS_GI_HLSLI
#define IGNIS_GI_HLSLI
#define kGiBase 175u

bool giOn() { return (asuint(S(kGiBase).x) & 1u) != 0u; }
bool giReflectionsOn() { return (asuint(S(kGiBase).x) & 3u) == 3u; }    // rough reflections from the probes
bool giSpecOcclusionOn() { return (asuint(S(kGiBase).x) & 5u) == 5u; }  // sky reflections dimmed where the probes see less light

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

// One level: irradiance / pi (the maps read in direction L), with `cover` (1 up to its outermost probes, 0 one cell beyond) and `inner` (1 a cell inside them, 0 at them).
float3 giLevel(uint level, float3 P, float3 N, float3 L, float3 view, out float cover, out float inner) {
  cover = 0.0;
  inner = 0.0;
  uint4 g0 = asuint(S(kGiBase));
  uint3 cnt = max(asuint(S(kGiBase + 1u).xyz), uint3(1u, 1u, 1u));
  float4 g2 = S(kGiBase + 2u);
  float3 spacing = g2.xyz * float(1u << level);
  float3 origin = S(kGiBase + 3u + level).xyz;
  uint irrSlot = g0.z, distSlot = g0.w;
  uint levels = max(g0.y, 1u);
  float2 irrAtlas = float2(float(cnt.x * cnt.y * 8u), float(cnt.z * levels * 8u));
  float2 distAtlas = float2(float(cnt.x * cnt.y * 16u), float(cnt.z * levels * 16u));
  float bias = g2.w * min(spacing.x, min(spacing.y, spacing.z));
  float3 Pb = P + (N - view) * bias;
  float3 gp = (Pb - origin) / spacing;
  float3 hi = float3(cnt) - 1.0;
  float3 out3 = max(-gp, gp - hi);
  float outside = max(out3.x, max(out3.y, out3.z));
  if (outside >= 1.0) return float3(0.0, 0.0, 0.0);
  int3 base = int3(clamp(floor(gp), float3(0.0, 0.0, 0.0), max(hi - 1.0, float3(0.0, 0.0, 0.0))));
  float3 alpha = clamp(gp - float3(base), 0.0, 1.0);
  float3 sum = float3(0.0, 0.0, 0.0);
  float ws = 0.0;
  for (uint k = 0u; k < 8u; ++k) {
    int3 off = int3(int(k & 1u), int((k >> 1) & 1u), int((k >> 2) & 1u));
    int3 idx = base + off;
    if (any(idx > int3(hi))) continue;
    float3 tri3 = lerp(1.0 - alpha, alpha, float3(off));
    uint col = uint(idx.x) + uint(idx.y) * cnt.x, row = uint(idx.z) + level * cnt.z;
    float4 irr = tex_level(irrSlot, giTileUV(col, row, L, 6.0, irrAtlas), 0.0);
    if (irr.a < 0.5) continue;   // a probe inside geometry, or not traced yet
    float2 offXZ = tex_level(distSlot, (float2(float(col), float(row)) * 16.0 + 8.0) / distAtlas, 0.0).ba;   // the tile's centre: its relocation offset
    float3 pp = origin + (float3(idx) + float3(offXZ.x, irr.a - 2.0, offXZ.y)) * spacing;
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
  inner = clamp(-outside, 0.0, 1.0);
  return sum / ws;
}

// Irradiance / pi at P over the levels, the maps read in direction L (N: diffuse light; the reflection vector: what a rough surface
// reflects), times the intensity (the CPU twin is gi::ProbeCascades::sample); `cover`: how much of it to use.
float3 giSample(float3 P, float3 N, float3 L, float3 view, out float cover) {
  cover = 0.0;
  if (!giOn()) return float3(0.0, 0.0, 0.0);
  uint levels = clamp(asuint(S(kGiBase).y), 1u, 4u);
  float3 sum = float3(0.0, 0.0, 0.0);
  float remain = 1.0;
  for (uint c = 0u; c < levels; ++c) {
    float cv, inn;
    float3 e = giLevel(c, P, N, L, view, cv, inn);
    float use = c + 1u == levels ? cv : inn;
    sum += e * (use * remain);
    remain *= 1.0 - use;
    if (remain <= 0.0) break;
  }
  cover = 1.0 - remain;
  return remain < 1.0 ? sum / (1.0 - remain) * S(kGiBase + 1u).w : float3(0.0, 0.0, 0.0);
}
float3 giIrradiance(float3 P, float3 N, float3 view, out float cover) { return giSample(P, N, N, view, cover); }

// The environment's specular light at a surface inside the probes: sky reflections dimmed by how much less light the probes see than
// the environment would give (indoors the sky is not what a surface reflects), and for rough surfaces the probes' light from the
// reflection direction instead. `envDiff`: the environment's diffuse light at N; `giDiff`, `cover`: giIrradiance's.
float3 giSpecular(float3 envSpec, float3 envDiff, float3 giDiff, float cover, float3 P, float3 N, float3 R, float3 view, float rough) {
  if (cover <= 0.0) return envSpec;
  if (giSpecOcclusionOn()) {
    const float3 lw = float3(0.2126, 0.7152, 0.0722);
    float occ = saturate(dot(giDiff, lw) / max(dot(envDiff, lw), 1e-4));
    envSpec *= lerp(1.0, occ, cover);
  }
  if (giReflectionsOn()) {
    float t = smoothstep(0.15, 0.6, rough);
    if (t > 0.0) {
      float rc;
      float3 g = giSample(P, N, R, view, rc);
      envSpec = lerp(envSpec, g, t * rc * cover);
    }
  }
  return envSpec;
}
#endif
