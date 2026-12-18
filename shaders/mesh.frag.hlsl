// Forward PBR fragment stage (metallic-roughness, GGX). Lights, materials and the procedural sky come from the scene block
// (layout: render/scene_view.h, namespace sceneblock). Output is linear HDR; a later pass tone-maps it.
#include "ignis.hlsli"
#include "gi.hlsli"
struct MeshPC { float4 model[3]; float4 nm01[2]; float nm8; uint material; uint pad0; uint aoSlot; };
IG_PUSH(MeshPC, pc);
static float3 vWorld;
static float3 vNormal;
static float2 vUV;
static float4 fragCoord;

static const uint kCamera = 4u, kCameraFwd = 5u, kEnvTop = 6u, kEnvHorizon = 7u, kEnvGround = 8u, kCounts = 9u, kShadowParams = 10u, kSplits = 11u,
           kEnvParams = 12u, kEnvSH = 13u, kShadowVP = 24u, kTileParams = 64u, kTileRects = 74u, kLights = 84u, kLightStride = 4u, kPost = 148u, kMotion = 149u, kSky = 161u, kMaterials = 182u,
           kMaterialStride = 7u;
// material graphs: the time (wind block word 1 .w) and where a material record keeps its parameter block offset
static const uint kMatTime = 158u, kMaterialParams = 6u;

float3 envRotate(float3 d) {
  float rot = S(kEnvParams).z, c = cos(rot), s = sin(rot);
  return float3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
}
float2 equirect(float3 d) { return float2(atan2(d.x, -d.z) / (2.0 * PI) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / PI); }
float shc(uint i, uint c) { uint k = 3u * i + c; return S(kEnvSH + (k >> 2))[k & 3u]; }
float3 shCoef(uint i) { return float3(shc(i, 0u), shc(i, 1u), shc(i, 2u)); }
float3 shIrradiance(float3 n) {  // irradiance / pi
  return shCoef(0u) * 0.282095 + shCoef(1u) * (0.488603 * n.y) + shCoef(2u) * (0.488603 * n.z) + shCoef(3u) * (0.488603 * n.x) +
         shCoef(4u) * (1.092548 * n.x * n.y) + shCoef(5u) * (1.092548 * n.y * n.z) + shCoef(6u) * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
         shCoef(7u) * (1.092548 * n.x * n.z) + shCoef(8u) * (0.546274 * (n.x * n.x - n.y * n.y));
}
float3 gradient(float3 d, float rough) {
  float t = clamp(d.y, -1.0, 1.0);
  float3 g = t >= 0.0 ? lerp(S(kEnvHorizon).rgb, S(kEnvTop).rgb, sqrt(t)) : lerp(S(kEnvHorizon).rgb, S(kEnvGround).rgb, sqrt(-t));
  float3 avg = (S(kEnvTop).rgb + S(kEnvHorizon).rgb + S(kEnvGround).rgb) * (1.0 / 3.0);
  return lerp(g, avg, rough * rough);
}
bool hasMap() { return (asuint(S(kEnvParams)).w & 1u) != 0u; }
float3 envDiffuseMap(float3 n) { return hasMap() ? max(shIrradiance(envRotate(n)), ((float3)(0.0))) : gradient(n, 1.0); }
float3 envSpecularMap(float3 r, float rough) {
  if (!hasMap()) return gradient(r, rough);
  uint slot = asuint(S(kEnvParams)).x;
  return tex_level_rep(slot, equirect(envRotate(r)), rough * S(kEnvParams).y).rgb * S(kCameraFwd).w;
}

// ---- physical sky (Lumina; render/scene_view.h SkyFrame) ---------------------------------------------------------------------------
bool skyOn() { return (asuint(S(kSky + 1u).w) & 1u) != 0u; }
float2 skyUV(float3 d) {
  float lat = asin(clamp(d.y, -1.0, 1.0));
  float x = sqrt(abs(lat) / (0.5 * PI));
  return float2(atan2(d.x, -d.z) / (2.0 * PI) + 0.5, 0.5 + 0.5 * (lat < 0.0 ? -x : x));
}
// Distant surfaces fade into the air: the aerial perspective table holds in-scattered light and transmittance by direction and distance.
float3 aerial(float3 col, float3 wpos) {
  if (!skyOn()) return col;
  float3 v = wpos - S(kCamera).xyz;
  float len = length(v);
  if (len < 1e-4) return col;
  float dist = len * S(kSky + 4u).z;
  float2 uv = skyUV(v / len);
  const float N = 32.0, SL = 16.0;
  float u = clamp(uv.x, 0.5 / N, 1.0 - 0.5 / N), w = clamp(uv.y, 0.5 / N, 1.0 - 0.5 / N);
  float sl = sqrt(min(dist / S(kSky + 4u).w, 1.0)) * SL - 1.0;
  float s0 = floor(sl), f = sl - s0;
  uint slot = asuint(S(kSky + 4u).y);
  float4 a = s0 < 0.0 ? float4(0.0, 0.0, 0.0, 1.0) : tex_level(slot, float2((s0 + u) / SL, w), 0.0);
  float4 b = tex_level(slot, float2((min(s0 + 1.0, SL - 1.0) + u) / SL, w), 0.0);
  float4 r = lerp(a, b, f);
  return col * r.a + r.rgb;
}
float skyHash(float3 p) { p = frac(p * 0.1031); p += dot(p, p.zyx + 31.32); return frac((p.x + p.y) * p.z); }
// Smooth value noise on the unit lattice (for the Milky Way's clouds of stars and dust).
float skyNoise(float3 p) {
  float3 i = floor(p), f = frac(p);
  f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(lerp(skyHash(i), skyHash(i + float3(1, 0, 0)), f.x), lerp(skyHash(i + float3(0, 1, 0)), skyHash(i + float3(1, 1, 0)), f.x), f.y),
             lerp(lerp(skyHash(i + float3(0, 0, 1)), skyHash(i + float3(1, 0, 1)), f.x), lerp(skyHash(i + float3(0, 1, 1)), skyHash(i + float3(1, 1, 1)), f.x), f.y), f.z);
}
// Stars on a grid of cells in equatorial coordinates `e`; `tw` how much they twinkle, with the clock in [3].w.
float3 skyStars(float3 e, float tw) {
  float3 q = e * 180.0, c = floor(q);
  if (skyHash(c) > 0.03) return ((float3)(0.0));
  float3 o = float3(skyHash(c + 17.1), skyHash(c + 41.7), skyHash(c + 73.3)) * 0.6 + 0.2;
  float3 p = normalize(c + o);
  float3 dv = e - p;
  float b = exp(-dot(dv, dv) / (0.0011 * 0.0011));
  float mag = pow(skyHash(c + 5.3), 10.0) * 30.0 + 0.3;
  float3 tint = lerp(float3(1.0, 0.82, 0.62), float3(0.72, 0.82, 1.0), skyHash(c + 9.9));
  float t = S(kSky + 3u).w, h1 = skyHash(c + 2.7), h2 = skyHash(c + 8.1);
  float flicker = 1.0 + tw * (0.6 * sin(t * (5.0 + 6.0 * h1) + 6.283 * h2) + 0.4 * sin(t * (11.0 + 9.0 * h2) + 6.283 * h1));
  return tint * (b * mag * 0.01 * max(flicker, 0.0));
}
// The night sky towards d: the stars and the Milky Way (the galactic plane from the real galactic pole and centre: a band of unresolved
// stars, brightest and warmest towards the centre in Sagittarius, split by dark dust lanes), dimmed by the air they shine through (the
// airmass grows towards the horizon; [13].w is the haze, so a hazy night hides the faint ones). Stars twinkle, most near the horizon.
float3 skyNight(float3 d) {
  float3 e = float3(dot(S(kSky + 5u).xyz, d), dot(S(kSky + 6u).xyz, d), dot(S(kSky + 7u).xyz, d));
  float cz = max(d.y, 0.0);
  float X = 1.0 / (cz + 0.025 * exp(-11.0 * cz));
  float ext = exp(-0.22 * max(S(kSky + 13u).w, 0.0) * X);
  if (ext < 1e-4) return ((float3)(0.0));
  float3 col = skyStars(e, 0.15 + 0.45 * (1.0 - smoothstep(0.05, 0.5, cz)));
  const float3 ngp = float3(-0.86767, -0.19808, 0.45598), gcen = float3(-0.05488, -0.87344, -0.48383);
  float sb = dot(e, ngp), bulge = exp((dot(e, gcen) - 1.0) * 5.0);
  float band = exp(-sb * sb / (2.0 * 0.11 * 0.11));
  if (band > 0.002 || bulge > 0.01) {
    float n = 0.5 * skyNoise(e * 7.0) + 0.3 * skyNoise(e * 15.0) + 0.2 * skyNoise(e * 31.0);
    float glow = band * (0.3 + 0.7 * n) * (0.4 + 1.6 * bulge) + 0.25 * bulge * exp(-sb * sb / (2.0 * 0.25 * 0.25));
    float lane = exp(-sb * sb / (2.0 * 0.035 * 0.035)) * smoothstep(0.35, 0.75, skyNoise(e * 11.0 + 3.1));
    glow *= 1.0 - 0.75 * lane * min(0.5 + bulge, 1.0);
    col += lerp(float3(0.62, 0.72, 1.0), float3(1.0, 0.85, 0.66), bulge) * (glow * 0.004);
  }
  return col * ext;
}
float3 skyBackground(float3 d) {
  uint vs = asuint(S(kSky + 4u).x);
  float2 uv = skyUV(d);
  uv.y = clamp(uv.y, 0.5 + 0.5 / 108.0, 1.0 - 0.5 / 108.0);  // below the horizon: the horizon colour, darkening towards the ground
  float3 col = tex_level_rep(vs, uv, 0.0).rgb * (1.0 - 0.65 * smoothstep(0.0, 0.2, -d.y));
  float horizon = smoothstep(-0.01, 0.02, d.y);
  float sb = S(kSky + 5u).w;
  if (sb > 0.0) col += skyNight(d) * (sb * horizon);
  float3 m = S(kSky + 2u).xyz;
  float mc = S(kSky + 2u).w, dm = dot(d, m);
  if (dm > mc) {  // the moon: a sphere lit by the sun, with a little earthshine
    float sr2 = 1.0 - mc * mc;
    float3 t = d - m * dm;
    float x2 = clamp(dot(t, t) / sr2, 0.0, 1.0);
    float3 n = t * rsqrt(sr2) - m * sqrt(1.0 - x2);
    col = col * 0.2 + S(kSky + 3u).rgb * (0.02 + max(dot(n, S(kSky).xyz), 0.0)) * horizon;
  }
  float3 s = S(kSky).xyz;
  float sc = S(kSky).w, ds = dot(d, s);
  if (ds > sc) {  // the sun disc, darker at the limb
    float x2 = clamp((1.0 - ds * ds) / (1.0 - sc * sc), 0.0, 1.0);
    col += S(kSky + 1u).rgb * (1.0 - 0.6 * (1.0 - sqrt(1.0 - x2))) * horizon;
  }
  return col;
}

// ---- shadows: atlas of tiles (sun cascades, spot, six point-light faces); rects come from the block -----------------------------------
float linearDepth(float4 tp, float z) { return tp.z > 0.5 ? tp.x * tp.y / (tp.y - z * (tp.y - tp.x)) : tp.x + z * (tp.y - tp.x); }
// ---- clouds (sky/clouds.h; SkyFrame [8..13]) ----------------------------------------------------------------------------------------
float4 cloudNoise(float2 xz, float lod) {
  return tex_level_rep(asuint(S(kSky + 8u).w), (xz + S(kSky + 10u).xy) * S(kSky + 9u).z, lod);
}
float cloudShapeN(float4 n) {
  float cov = S(kSky + 8u).y;
  return clamp((n.r - (1.0 - cov)) / max(cov, 0.05), 0.0, 1.0);
}
// How much of the deck's thickness the cloud fills over a point of shape `sh` (sky/clouds.cpp cloud_column; the type in [12].w).
float cloudColumn(float sh) {
  if (sh <= 0.0) return 0.0;
  float t = clamp(S(kSky + 12u).w, 0.0, 3.0);
  const float2 r0 = float2(0.12, 0.10), r1 = float2(0.20, 0.30), r2 = float2(0.0, 1.0), r3 = float2(0.35, 0.65);
  float2 tp = t < 1.0 ? lerp(r0, r1, t) : t < 2.0 ? lerp(r1, r2, t - 1.0) : lerp(r2, r3, t - 2.0);
  float x = min(sh / 0.25, 1.0);
  return min(tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh, 1.0);
}
// Transmittance of the cloud deck for a directional light (L: towards the light) at P: the deck's shape where the light crosses its middle.
float cloudShadow(float3 P, float3 L) {
  if (!skyOn() || S(kSky + 8u).x < 0.5 || S(kSky + 9u).w <= 0.0 || L.y <= 0.02) return 1.0;
  float t = (S(kSky + 9u).x + 0.5 * S(kSky + 9u).y - P.y) / L.y;
  if (t < 0.0) return 1.0;
  float3 p = P + L * t;
  float sh = cloudShapeN(cloudNoise(p.xz, 2.0));
  return lerp(1.0, exp(-cloudColumn(sh) * S(kSky + 8u).z * S(kSky + 9u).y * 0.15), S(kSky + 9u).w);
}
// ---- the clouds in the ambient light and in reflections (SkyFrame [6].w, [7].w from sky/clouds.h cloud_sky_cover) ----
bool cloudsLit() { return skyOn() && S(kSky + 8u).x >= 0.5; }
// The cloud bases seen from below: the sky's light on the clouds (a little dimmer under them, a little brighter again by the light going back
// and forth between the ground and the deck) and the sun's or moon's light through them.
float3 cloudBase() { return S(kSky + 11u).rgb + S(kSky + 12u).rgb * S(kSky + 7u).w; }
// The deck in a reflection towards r from P: rgb the clouds' light, a the transmittance of the sky behind them (as the layer mode, one read
// where r crosses the deck's middle; a rough surface reads a coarser mip, so it sees the clouds averaged). Far clouds fade into the haze.
float4 cloudReflect(float3 P, float3 r, float rough) {
  float thick = S(kSky + 9u).y, mid = S(kSky + 9u).x + 0.5 * thick;
  if (r.y <= 0.01 || P.y >= mid) return float4(0.0, 0.0, 0.0, 1.0);
  float t = (mid - P.y) / r.y;
  float lod = min(clamp(log2(max(t * 0.004 * S(kSky + 9u).z * 128.0, 1.0)), 2.5, 4.0) + rough * 4.0, 4.5);   // coarse, as the sky's far clouds
  float3 p = P + r * t;
  float col = cloudColumn(cloudShapeN(cloudNoise(p.xz, lod)));
  float od = col * S(kSky + 8u).z * thick;
  float T = lerp(1.0, exp(-0.5 * od / max(r.y, 0.08)), exp(-t / 20000.0));
  float cv = max(dot(r, S(kSky + 13u).xyz), 0.0);   // brighter towards the light: the silver lining
  float3 c = cloudBase() + S(kSky + 12u).rgb * (0.3 * pow(cv, 12.0) * exp(-0.3 * od));
  return float4(c * (1.0 - T), T);
}
// The ambient light (irradiance / pi) for normal n: the sky's, and from above, the cloud bases' instead of the sky they hide.
float3 envDiffuse(float3 n) {
  float3 e = envDiffuseMap(n);
  if (!cloudsLit()) return e;
  return lerp(e, cloudBase(), S(kSky + 6u).w * clamp(0.5 + 0.5 * n.y, 0.0, 1.0));
}
// The reflected light towards r from P: the environment (the sky without clouds) behind the clouds.
float3 envSpecular(float3 P, float3 r, float rough) {
  float3 e = envSpecularMap(r, rough);
  if (!cloudsLit()) return e;
  float4 c = cloudReflect(P, r, rough);
  return e * c.a + c.rgb;
}
float shadowTile(uint tile, float3 P, float3 N, float ndl, uint slot) {
  float4 tp = S(kTileParams + tile);
  float4 rect = S(kTileRects + tile);
  uint vb = kShadowVP + tile * 4u;
  float4 M0 = S(vb), M1 = S(vb + 1u), M2 = S(vb + 2u), M3 = S(vb + 3u);
  float texel = tp.z > 0.5 ? tp.w * mulc(M0, M1, M2, M3, float4(P, 1.0)).w : tp.w;
  float3 Po = P + N * (texel * (1.5 * (1.0 - clamp(ndl, 0.0, 1.0)) + 0.75));
  float4 c = mulc(M0, M1, M2, M3, float4(Po, 1.0));
  float3 ndc = c.xyz / c.w;
  float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0 || ndc.z > 1.0 || ndc.z < 0.0) return 1.0;
  int tsz = int(rect.z);
  int2 origin = int2(int(rect.x), int(rect.y));
  int2 base = ((int2)(uv * float(tsz)));
  float recv = linearDepth(tp, ndc.z) - texel * 1.5;
  float soft = S(kPost).z;
  if (soft <= 0.0) {
    float lit = 0.0;
    for (int y = -1; y <= 1; ++y)
      for (int x = -1; x <= 1; ++x) {
        int2 p = origin + clamp(base + int2(x, y), ((int2)(0)), ((int2)(tsz - 1)));
        float d = tex_load(slot, p, 0).r;
        lit += (recv <= linearDepth(tp, d)) ? 1.0 : 0.0;
      }
    return lit / 9.0;
  }
  // PCSS: find the average blocker depth, derive the penumbra width from it, then filter with that radius.
  const bool persp = tp.z > 0.5;
  const float phi = frac(52.9829189 * frac(dot(fragCoord.xy, float2(0.06711056, 0.00583715)))) * 6.2831853;
  float2 fuv = uv * float(tsz);
  float search = persp ? soft * 0.5 * max(recv - tp.x, 0.0) / max(recv, 1e-3) : soft * 2.0;
  float search_t = clamp(search / texel, 1.5, 16.0);
  float bsum = 0.0, bn = 0.0;
  for (int i = 0; i < 16; ++i) {
    float t = float(i) * 2.39996323 + phi;
    float2 o = sqrt((float(i) + 0.5) / 16.0) * float2(cos(t), sin(t)) * search_t;
    int2 p = origin + clamp(((int2)(floor(fuv + o))), ((int2)(0)), ((int2)(tsz - 1)));
    float d = linearDepth(tp, tex_load(slot, p, 0).r);
    if (d < recv) { bsum += d; bn += 1.0; }
  }
  if (bn < 0.5) return 1.0;
  float avg = bsum / bn;
  float width = persp ? soft * 0.5 * (recv - avg) / max(avg, 1e-3) : soft * 0.1 * (recv - avg);
  // a coarser cascade must not blur wider (in metres) than the finest one can: cap the world-space penumbra at 16 of its texels
  float rad = clamp(width / texel, 1.0, persp ? 16.0 : clamp(16.0 * S(kTileParams).w / texel, 1.0, 16.0));
  float lit = 0.0;
  for (int i = 0; i < 24; ++i) {
    float t = float(i) * 2.39996323 + phi;
    float2 o = sqrt((float(i) + 0.5) / 24.0) * float2(cos(t), sin(t)) * rad;
    int2 p = origin + clamp(((int2)(floor(fuv + o))), ((int2)(0)), ((int2)(tsz - 1)));
    float d = tex_load(slot, p, 0).r;
    lit += (recv <= linearDepth(tp, d)) ? 1.0 : 0.0;
  }
  return lit / 24.0;
}
float sunShadow(float3 P, float3 N, float ndl, uint slot) {
  float vd = dot(P - S(kCamera).xyz, S(kCameraFwd).xyz);
  float4 splits = S(kSplits);
  uint count = uint(S(kShadowParams).x + 0.5);
  for (uint ci = 0u; ci < count; ++ci)
    if (vd < splits[ci]) {
      float sh = shadowTile(ci, P, N, ndl, slot);
      // blend into the next (coarser) cascade over the last 10% of this slice
      float begin = ci == 0u ? 0.0 : splits[ci - 1u];
      float fade = (vd - lerp(begin, splits[ci], 0.9)) / max(splits[ci] - lerp(begin, splits[ci], 0.9), 1e-4);
      if (ci + 1u < count && fade > 0.0) sh = lerp(sh, shadowTile(ci + 1u, P, N, ndl, slot), clamp(fade, 0.0, 1.0));
      return sh;
    }
  return 1.0;
}
float pointShadow(uint first, float3 lightPos, float3 P, float3 N, float ndl, uint slot) {
  float3 d = P - lightPos, a = abs(d);
  uint face = a.x >= a.y && a.x >= a.z ? (d.x > 0.0 ? 0u : 1u) : (a.y >= a.z ? (d.y > 0.0 ? 2u : 3u) : (d.z > 0.0 ? 4u : 5u));
  return shadowTile(first + face, P, N, ndl, slot);
}

float distGGX(float nh, float a) { float a2 = a * a; float d = nh * nh * (a2 - 1.0) + 1.0; return a2 / (PI * d * d); }
float visSmith(float nv, float nl, float a) {  // height-correlated, already divided by 4 nv nl
  float a2 = a * a;
  float gv = nl * sqrt(nv * nv * (1.0 - a2) + a2);
  float gl = nv * sqrt(nl * nl * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-5);
}
float3 fresnel(float3 f0, float vh) { return f0 + (1.0 - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0); }

// Texture layers (terrain, kFlagLayers): one layer's albedo and world-space normal, triplanar by world position (whiteout normal blend).
void layerSample(uint aslot, uint nslot, float sc, float nst, float3 an, float3 n, float3 dp1, float3 dp2, out float3 alb, out float3 nrm) {
  float2 uy = vWorld.xz * sc, ux = vWorld.zy * sc, uz = vWorld.xy * sc;
  alb = ((float3)(1.0));
  if (aslot != 0xFFFFFFFFu) {
    alb = ((float3)(0.0));
    if (an.y > 0.01) alb += tex_grad_rep(aslot, uy, dp1.xz * sc, dp2.xz * sc).rgb * an.y;
    if (an.x > 0.01) alb += tex_grad_rep(aslot, ux, dp1.zy * sc, dp2.zy * sc).rgb * an.x;
    if (an.z > 0.01) alb += tex_grad_rep(aslot, uz, dp1.xy * sc, dp2.xy * sc).rgb * an.z;
    alb /= max(an.x * float(an.x > 0.01) + an.y * float(an.y > 0.01) + an.z * float(an.z > 0.01), 1e-4);
  }
  nrm = n;
  if (nslot != 0xFFFFFFFFu) {
    float3 tx = float3(0.0, 0.0, 1.0), ty = tx, tz = tx;
    if (an.y > 0.01) ty = tex_grad_rep(nslot, uy, dp1.xz * sc, dp2.xz * sc).xyz * 2.0 - 1.0;
    if (an.x > 0.01) tx = tex_grad_rep(nslot, ux, dp1.zy * sc, dp2.zy * sc).xyz * 2.0 - 1.0;
    if (an.z > 0.01) tz = tex_grad_rep(nslot, uz, dp1.xy * sc, dp2.xy * sc).xyz * 2.0 - 1.0;
    tx.xy *= nst; ty.xy *= nst; tz.xy *= nst;
    tx = float3(tx.xy + n.zy, abs(tx.z) * n.x);
    ty = float3(ty.xy + n.xz, abs(ty.z) * n.y);
    tz = float3(tz.xy + n.xy, abs(tz.z) * n.z);
    nrm = normalize(tx.zyx * an.x + ty.xzy * an.y + tz.xyz * an.z);
  }
}

// SV_IsFrontFace last: D3D12 matches the interpolated inputs to the vertex outputs by register
float4 main(float4 iFrag : SV_Position, IG_LOC(0) float3 iWorld : TEXCOORD0, IG_LOC(1) float3 iNormal : TEXCOORD1,
            IG_LOC(2) float2 iUV : TEXCOORD2, bool frontFacing : SV_IsFrontFace) : SV_Target {
  vWorld = iWorld;
  vNormal = iNormal;
  vUV = iUV;
  fragCoord = iFrag;
  uint mb = kMaterials + pc.material * kMaterialStride;
  float4 baseF = S(mb);
  float4 emisN = S(mb + 1u);
  float4 mrc = S(mb + 2u);
  uint4 tex = asuint(S(mb + 3u));
  uint4 tex2 = asuint(S(mb + 4u));
  uint flags = tex2.y;
  uint wrap = (flags >> 4) & 3u;   // D3D12 picks the sampler from it (Vulkan: each slot has its own)

  // derivatives first: they are undefined once neighbouring lanes have discarded
  float3 dp1 = ddx(vWorld), dp2 = ddy(vWorld);
  float2 du1 = ddx(vUV), du2 = ddy(vUV);
  float4 base = baseF * tex_wrap(tex.x, vUV, wrap);
  if ((flags & 8u) != 0u) {  // detail layer: four tiling patterns, triplanar by world position, weighted by the splat map
    float4 dp = S(mb + 5u);
    float3 an = pow(abs(normalize(vNormal)), ((float3)(4.0)));
    an /= max(an.x + an.y + an.z, 1e-4);
    float2 pxz = vWorld.xz * dp.x, pxy = vWorld.xy * dp.x, pzy = vWorld.zy * dp.x;
    uint ds = asuint(S(mb + 4u)).z;
    float4 pat = tex_grad_rep(ds, pxz, dp1.xz * dp.x, dp2.xz * dp.x) * an.y +
               tex_grad_rep(ds, pxy, dp1.xy * dp.x, dp2.xy * dp.x) * an.z +
               tex_grad_rep(ds, pzy, dp1.zy * dp.x, dp2.zy * dp.x) * an.x;
    float4 w = tex_sample(asuint(S(mb + 4u)).w, vUV);
    base.rgb *= max(1.0 + dp.y * (dot(pat, w) * 2.0 - 1.0), 0.0);
  }
  float3 layerN = ((float3)(0.0));
  if ((flags & 128u) != 0u) {  // texture layers blended by the splat weights
    uint lt = asuint(S(mb + 5u).w);
    uint4 hd = asuint(S(lt));
    float4 wa = tex_sample(hd.y, vUV);
    float4 wb = hd.z != 0xFFFFFFFFu ? tex_sample(hd.z, vUV) : ((float4)(0.0));
    float ws[8] = {wa.x, wa.y, wa.z, wa.w, wb.x, wb.y, wb.z, wb.w};
    float3 n0 = normalize(vNormal);
    float3 an = pow(abs(n0), ((float3)(4.0)));
    an /= max(an.x + an.y + an.z, 1e-4);
    float3 alb = ((float3)(0.0)), nsum = ((float3)(0.0));
    float wsum = 0.0;
    uint cnt = min(hd.x, 8u);
    for (uint l = 0u; l < cnt; ++l) {
      float w = ws[l];
      if (w < 0.02) continue;
      float4 lp = S(lt + 1u + l);
      uint2 ls = asuint(lp.xy);
      float3 a, nn;
      layerSample(ls.x, ls.y, lp.z, lp.w, an, n0, dp1, dp2, a, nn);
      alb += a * w; nsum += nn * w; wsum += w;
    }
    if (wsum > 0.0) { base.rgb = baseF.rgb * alb / wsum; layerN = nsum; }
    else base.rgb = baseF.rgb;
    base.a = baseF.a;
  }
#ifdef IG_MATERIAL_GRAPH
  // a material graph (shaders/material_graph.hlsli) starts from the material's own values and replaces what its Output node wires
  IgMatOut mo;
  mo.base_color = base.rgb;
  mo.opacity = base.a;
  {
    float3 mr0 = tex_wrap(tex.y, vUV, wrap).rgb;
    mo.metallic = mrc.x * mr0.b;
    mo.roughness = mrc.y * mr0.g;
  }
  mo.ao = 1.0 + mrc.w * (tex_wrap(tex.w, vUV, wrap).r - 1.0);
  mo.emissive = emisN.rgb * tex_wrap(tex2.x, vUV, wrap).rgb;
  mo.normal = float3(0.0, 0.0, 1.0);
  {
    IgMatIn mi;
    mi.world = vWorld;
    mi.normal = normalize(frontFacing ? vNormal : -vNormal);
    mi.uv = vUV;
    mi.view = normalize(S(kCamera).xyz - vWorld);
    mi.time = S(kMatTime).w;
    mi.params = asuint(S(mb + kMaterialParams).x);
    mi.wrap = wrap;
    ig_material(mi, mo);
  }
  base = float4(mo.base_color, mo.opacity);
#endif
  if ((flags & 1u) != 0u && base.a < mrc.z) discard;
  if ((flags & 2u) != 0u) return base;

  float3 N = normalize(vNormal);
  if (!frontFacing) N = -N;
#ifdef IG_MAT_NORMAL
  if (true) {   // the graph's tangent-space normal
#else
  if ((flags & 4u) != 0u) {
#endif
    float det = du1.x * du2.y - du2.x * du1.y;
    if (abs(det) > 1e-20) {
      float3 T = (dp1 * du2.y - dp2 * du1.y) / det;
      T = normalize(T - N * dot(N, T));
      float3 B = cross(N, T);
#ifdef IG_MAT_NORMAL
      float3 tn = mo.normal;
#else
      float3 tn = tex_wrap(tex.z, vUV, wrap).xyz * 2.0 - 1.0;
      if (tn.z < -0.99) tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));  // BC5 (two channels, blue reads 0): rebuild z
      tn.xy *= emisN.w;
#endif
      N = normalize(T * tn.x + B * tn.y + N * tn.z);
    }
  }
  if ((flags & 128u) != 0u && dot(layerN, layerN) > 1e-8) N = normalize(frontFacing ? layerN : -layerN);

#ifdef IG_MATERIAL_GRAPH
  float metallic = clamp(mo.metallic, 0.0, 1.0);
  float rough = clamp(mo.roughness, 0.045, 1.0);
  float ao = saturate(mo.ao);
#else
  float3 mr = tex_wrap(tex.y, vUV, wrap).rgb;
  float metallic = clamp(mrc.x * mr.b, 0.0, 1.0);
  float rough = clamp(mrc.y * mr.g, 0.045, 1.0);
  float ao = 1.0 + mrc.w * (tex_wrap(tex.w, vUV, wrap).r - 1.0);
#endif
  if (pc.aoSlot != 0xFFFFFFFFu) ao *= lerp(1.0, tex_load(pc.aoSlot, ((int2)(fragCoord.xy)), 0).r, S(kPost).y);
#ifdef IG_MATERIAL_GRAPH
  float3 emissive = mo.emissive;
#else
  float3 emissive = emisN.rgb * tex_wrap(tex2.x, vUV, wrap).rgb;
#endif

  float3 V = normalize(S(kCamera).xyz - vWorld);
  float nv = max(dot(N, V), 1e-4);
  float3 f0 = lerp(((float3)(0.04)), base.rgb, metallic);
  float3 diffuseColor = base.rgb * (1.0 - metallic);
  float a = rough * rough;

  float3 Lo = ((float3)(0.0));
  uint count = asuint(S(kCounts).x);
  uint shadowSlot = asuint(S(kCounts).y);
  uint sunLight = asuint(S(kCounts).z);
  bool haveShadow = shadowSlot != 0xFFFFFFFFu;
  for (uint i = 0u; i < count; ++i) {
    uint lb = kLights + i * kLightStride;
    float4 l0 = S(lb), l1 = S(lb + 1u), l2 = S(lb + 2u), l3 = S(lb + 3u);
    uint type = uint(l1.w + 0.5);
    float3 L;
    float att = 1.0;
    if (type == 0u) {
      L = -l1.xyz;
    } else {
      float3 d = l0.xyz - vWorld;
      float dist2 = max(dot(d, d), 1e-4);
      L = d * rsqrt(dist2);
      att = 1.0 / dist2;
      if (l0.w > 0.0) { float r = dist2 / (l0.w * l0.w); float w = clamp(1.0 - r * r, 0.0, 1.0); att *= w * w; }
      if (type == 2u) { float cd = dot(l1.xyz, -L); float s = clamp(cd * l3.x + l3.y, 0.0, 1.0); att *= s * s; }
    }
    float nl = dot(N, L);
    if (nl <= 0.0 || att <= 0.0) continue;
    float3 H = normalize(L + V);
    float nh = max(dot(N, H), 0.0), vh = max(dot(V, H), 0.0);
    float3 F = fresnel(f0, vh);
    float3 spec = F * (distGGX(nh, a) * visSmith(nv, nl, a));
    float3 diff = (1.0 - F) * diffuseColor / PI;
    float sh = 1.0;
    if (haveShadow) {
      if (i == sunLight) sh = sunShadow(vWorld, N, nl, shadowSlot);
      else if (l3.z >= 0.0) sh = type == 1u ? pointShadow(uint(l3.z + 0.5), l0.xyz, vWorld, N, nl, shadowSlot) : shadowTile(uint(l3.z + 0.5), vWorld, N, nl, shadowSlot);
    }
    if (type == 0u) sh *= cloudShadow(vWorld, L);
    Lo += (diff + spec) * l2.rgb * (att * nl * sh);
  }

  // ambient: procedural sky as diffuse irradiance + split-sum specular (Karis' analytic environment BRDF)
  float3 R = reflect(-V, N);
  const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022), c1 = float4(1.0, 0.0425, 1.04, -0.04);
  float4 r = rough * c0 + c1;
  float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
  float2 AB = float2(-1.04, 1.04) * a004 + r.zw;
  float3 envDiff = envDiffuse(N);
  float giCover;
  float3 gi = giIrradiance(vWorld, N, -V, giCover);   // Lumina GI: bounced light from the probes where there is a volume
  float3 diffAmb = lerp(envDiff, gi, giCover);
  float3 specAmb = giSpecular(envSpecular(vWorld, R, rough), envDiff, gi, giCover, vWorld, N, R, -V, rough);
  float3 ambient = diffuseColor * diffAmb * ao + specAmb * (f0 * AB.x + AB.y) * ao;

  return float4(aerial(Lo + ambient + emissive, vWorld), base.a);
}
