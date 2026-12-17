#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Forward PBR fragment stage (metallic-roughness, GGX). Lights, materials and the procedural sky come from the scene block
// (layout: render/scene_view.h, namespace sceneblock). Output is linear HDR; a later pass tone-maps it.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  float model[12];
  float nm[9];
  uint material;
  uint pad0, aoSlot;
} pc;
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUV;
layout(location = 0) out vec4 outColor;

const float PI = 3.14159265359;
const uint kCamera = 4u, kCameraFwd = 5u, kEnvTop = 6u, kEnvHorizon = 7u, kEnvGround = 8u, kCounts = 9u, kShadowParams = 10u, kSplits = 11u,
           kEnvParams = 12u, kEnvSH = 13u, kShadowVP = 24u, kTileParams = 64u, kTileRects = 74u, kLights = 84u, kLightStride = 4u, kPost = 148u, kMotion = 149u, kSky = 161u, kMaterials = 175u,
           kMaterialStride = 6u;

vec3 envRotate(vec3 d) {
  float rot = S[kEnvParams].z, c = cos(rot), s = sin(rot);
  return vec3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
}
vec2 equirect(vec3 d) { return vec2(atan(d.x, -d.z) / (2.0 * PI) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / PI); }
float shc(uint i, uint c) { uint k = 3u * i + c; return S[kEnvSH + (k >> 2)][k & 3u]; }
vec3 shCoef(uint i) { return vec3(shc(i, 0u), shc(i, 1u), shc(i, 2u)); }
vec3 shIrradiance(vec3 n) {  // irradiance / pi
  return shCoef(0u) * 0.282095 + shCoef(1u) * (0.488603 * n.y) + shCoef(2u) * (0.488603 * n.z) + shCoef(3u) * (0.488603 * n.x) +
         shCoef(4u) * (1.092548 * n.x * n.y) + shCoef(5u) * (1.092548 * n.y * n.z) + shCoef(6u) * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
         shCoef(7u) * (1.092548 * n.x * n.z) + shCoef(8u) * (0.546274 * (n.x * n.x - n.y * n.y));
}
vec3 gradient(vec3 d, float rough) {
  float t = clamp(d.y, -1.0, 1.0);
  vec3 g = t >= 0.0 ? mix(S[kEnvHorizon].rgb, S[kEnvTop].rgb, sqrt(t)) : mix(S[kEnvHorizon].rgb, S[kEnvGround].rgb, sqrt(-t));
  vec3 avg = (S[kEnvTop].rgb + S[kEnvHorizon].rgb + S[kEnvGround].rgb) * (1.0 / 3.0);
  return mix(g, avg, rough * rough);
}
bool hasMap() { return (floatBitsToUint(S[kEnvParams]).w & 1u) != 0u; }
vec3 envDiffuseMap(vec3 n) { return hasMap() ? max(shIrradiance(envRotate(n)), vec3(0.0)) : gradient(n, 1.0); }
vec3 envSpecularMap(vec3 r, float rough) {
  if (!hasMap()) return gradient(r, rough);
  uint slot = floatBitsToUint(S[kEnvParams]).x;
  return textureLod(textures[nonuniformEXT(slot)], equirect(envRotate(r)), rough * S[kEnvParams].y).rgb * S[kCameraFwd].w;
}

// ---- physical sky (Lumina; render/scene_view.h SkyFrame) ---------------------------------------------------------------------------
bool skyOn() { return (floatBitsToUint(S[kSky + 1u].w) & 1u) != 0u; }
vec2 skyUV(vec3 d) {
  float lat = asin(clamp(d.y, -1.0, 1.0));
  float x = sqrt(abs(lat) / (0.5 * PI));
  return vec2(atan(d.x, -d.z) / (2.0 * PI) + 0.5, 0.5 + 0.5 * (lat < 0.0 ? -x : x));
}
// Distant surfaces fade into the air: the aerial perspective table holds in-scattered light and transmittance by direction and distance.
vec3 aerial(vec3 col, vec3 wpos) {
  if (!skyOn()) return col;
  vec3 v = wpos - S[kCamera].xyz;
  float len = length(v);
  if (len < 1e-4) return col;
  float dist = len * S[kSky + 4u].z;
  vec2 uv = skyUV(v / len);
  const float N = 32.0, SL = 16.0;
  float u = clamp(uv.x, 0.5 / N, 1.0 - 0.5 / N), w = clamp(uv.y, 0.5 / N, 1.0 - 0.5 / N);
  float sl = sqrt(min(dist / S[kSky + 4u].w, 1.0)) * SL - 1.0;
  float s0 = floor(sl), f = sl - s0;
  uint slot = floatBitsToUint(S[kSky + 4u].y);
  vec4 a = s0 < 0.0 ? vec4(0.0, 0.0, 0.0, 1.0) : textureLod(textures[nonuniformEXT(slot)], vec2((s0 + u) / SL, w), 0.0);
  vec4 b = textureLod(textures[nonuniformEXT(slot)], vec2((min(s0 + 1.0, SL - 1.0) + u) / SL, w), 0.0);
  vec4 r = mix(a, b, f);
  return col * r.a + r.rgb;
}
float skyHash(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
// Smooth value noise on the unit lattice (for the Milky Way's clouds of stars and dust).
float skyNoise(vec3 p) {
  vec3 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(mix(skyHash(i), skyHash(i + vec3(1, 0, 0)), f.x), mix(skyHash(i + vec3(0, 1, 0)), skyHash(i + vec3(1, 1, 0)), f.x), f.y),
             mix(mix(skyHash(i + vec3(0, 0, 1)), skyHash(i + vec3(1, 0, 1)), f.x), mix(skyHash(i + vec3(0, 1, 1)), skyHash(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}
// Stars on a grid of cells in equatorial coordinates `e`; `tw` how much they twinkle, with the clock in [3].w.
vec3 skyStars(vec3 e, float tw) {
  vec3 q = e * 180.0, c = floor(q);
  if (skyHash(c) > 0.03) return vec3(0.0);
  vec3 o = vec3(skyHash(c + 17.1), skyHash(c + 41.7), skyHash(c + 73.3)) * 0.6 + 0.2;
  vec3 p = normalize(c + o);
  vec3 dv = e - p;
  float b = exp(-dot(dv, dv) / (0.0011 * 0.0011));
  float mag = pow(skyHash(c + 5.3), 10.0) * 30.0 + 0.3;
  vec3 tint = mix(vec3(1.0, 0.82, 0.62), vec3(0.72, 0.82, 1.0), skyHash(c + 9.9));
  float t = S[kSky + 3u].w, h1 = skyHash(c + 2.7), h2 = skyHash(c + 8.1);
  float flicker = 1.0 + tw * (0.6 * sin(t * (5.0 + 6.0 * h1) + 6.283 * h2) + 0.4 * sin(t * (11.0 + 9.0 * h2) + 6.283 * h1));
  return tint * (b * mag * 0.01 * max(flicker, 0.0));
}
// The night sky towards d: the stars and the Milky Way (the galactic plane from the real galactic pole and centre: a band of unresolved
// stars, brightest and warmest towards the centre in Sagittarius, split by dark dust lanes), dimmed by the air they shine through (the
// airmass grows towards the horizon; [13].w is the haze, so a hazy night hides the faint ones). Stars twinkle, most near the horizon.
vec3 skyNight(vec3 d) {
  vec3 e = vec3(dot(S[kSky + 5u].xyz, d), dot(S[kSky + 6u].xyz, d), dot(S[kSky + 7u].xyz, d));
  float cz = max(d.y, 0.0);
  float X = 1.0 / (cz + 0.025 * exp(-11.0 * cz));
  float ext = exp(-0.22 * max(S[kSky + 13u].w, 0.0) * X);
  if (ext < 1e-4) return vec3(0.0);
  vec3 col = skyStars(e, 0.15 + 0.45 * (1.0 - smoothstep(0.05, 0.5, cz)));
  const vec3 ngp = vec3(-0.86767, -0.19808, 0.45598), gcen = vec3(-0.05488, -0.87344, -0.48383);
  float sb = dot(e, ngp), bulge = exp((dot(e, gcen) - 1.0) * 5.0);
  float band = exp(-sb * sb / (2.0 * 0.11 * 0.11));
  if (band > 0.002 || bulge > 0.01) {
    float n = 0.5 * skyNoise(e * 7.0) + 0.3 * skyNoise(e * 15.0) + 0.2 * skyNoise(e * 31.0);
    float glow = band * (0.3 + 0.7 * n) * (0.4 + 1.6 * bulge) + 0.25 * bulge * exp(-sb * sb / (2.0 * 0.25 * 0.25));
    float lane = exp(-sb * sb / (2.0 * 0.035 * 0.035)) * smoothstep(0.35, 0.75, skyNoise(e * 11.0 + 3.1));
    glow *= 1.0 - 0.75 * lane * min(0.5 + bulge, 1.0);
    col += mix(vec3(0.62, 0.72, 1.0), vec3(1.0, 0.85, 0.66), bulge) * (glow * 0.004);
  }
  return col * ext;
}
vec3 skyBackground(vec3 d) {
  uint vs = floatBitsToUint(S[kSky + 4u].x);
  vec2 uv = skyUV(d);
  uv.y = clamp(uv.y, 0.5 + 0.5 / 108.0, 1.0 - 0.5 / 108.0);  // below the horizon: the horizon colour, darkening towards the ground
  vec3 col = textureLod(textures[nonuniformEXT(vs)], uv, 0.0).rgb * (1.0 - 0.65 * smoothstep(0.0, 0.2, -d.y));
  float horizon = smoothstep(-0.01, 0.02, d.y);
  float sb = S[kSky + 5u].w;
  if (sb > 0.0) col += skyNight(d) * (sb * horizon);
  vec3 m = S[kSky + 2u].xyz;
  float mc = S[kSky + 2u].w, dm = dot(d, m);
  if (dm > mc) {  // the moon: a sphere lit by the sun, with a little earthshine
    float sr2 = 1.0 - mc * mc;
    vec3 t = d - m * dm;
    float x2 = clamp(dot(t, t) / sr2, 0.0, 1.0);
    vec3 n = t * inversesqrt(sr2) - m * sqrt(1.0 - x2);
    col = col * 0.2 + S[kSky + 3u].rgb * (0.02 + max(dot(n, S[kSky].xyz), 0.0)) * horizon;
  }
  vec3 s = S[kSky].xyz;
  float sc = S[kSky].w, ds = dot(d, s);
  if (ds > sc) {  // the sun disc, darker at the limb
    float x2 = clamp((1.0 - ds * ds) / (1.0 - sc * sc), 0.0, 1.0);
    col += S[kSky + 1u].rgb * (1.0 - 0.6 * (1.0 - sqrt(1.0 - x2))) * horizon;
  }
  return col;
}

// ---- shadows: atlas of tiles (sun cascades, spot, six point-light faces); rects come from the block -----------------------------------
float linearDepth(vec4 tp, float z) { return tp.z > 0.5 ? tp.x * tp.y / (tp.y - z * (tp.y - tp.x)) : tp.x + z * (tp.y - tp.x); }
// ---- clouds (sky/clouds.h; SkyFrame [8..13]) ----------------------------------------------------------------------------------------
vec4 cloudNoise(vec2 xz, float lod) {
  return textureLod(textures[nonuniformEXT(floatBitsToUint(S[kSky + 8u].w))], (xz + S[kSky + 10u].xy) * S[kSky + 9u].z, lod);
}
float cloudShapeN(vec4 n) {
  float cov = S[kSky + 8u].y;
  return clamp((n.r - (1.0 - cov)) / max(cov, 0.05), 0.0, 1.0);
}
// How much of the deck's thickness the cloud fills over a point of shape `sh` (sky/clouds.cpp cloud_column; the type in [12].w).
float cloudColumn(float sh) {
  if (sh <= 0.0) return 0.0;
  float t = clamp(S[kSky + 12u].w, 0.0, 3.0);
  const vec2 r0 = vec2(0.12, 0.10), r1 = vec2(0.20, 0.30), r2 = vec2(0.0, 1.0), r3 = vec2(0.35, 0.65);
  vec2 tp = t < 1.0 ? mix(r0, r1, t) : t < 2.0 ? mix(r1, r2, t - 1.0) : mix(r2, r3, t - 2.0);
  float x = min(sh / 0.25, 1.0);
  return min(tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh, 1.0);
}
// Transmittance of the cloud deck for a directional light (L: towards the light) at P: the deck's shape where the light crosses its middle.
float cloudShadow(vec3 P, vec3 L) {
  if (!skyOn() || S[kSky + 8u].x < 0.5 || S[kSky + 9u].w <= 0.0 || L.y <= 0.02) return 1.0;
  float t = (S[kSky + 9u].x + 0.5 * S[kSky + 9u].y - P.y) / L.y;
  if (t < 0.0) return 1.0;
  vec3 p = P + L * t;
  float sh = cloudShapeN(cloudNoise(p.xz, 2.0));
  return mix(1.0, exp(-cloudColumn(sh) * S[kSky + 8u].z * S[kSky + 9u].y * 0.15), S[kSky + 9u].w);
}
// ---- the clouds in the ambient light and in reflections (SkyFrame [6].w, [7].w from sky/clouds.h cloud_sky_cover) ----
bool cloudsLit() { return skyOn() && S[kSky + 8u].x >= 0.5; }
// The cloud bases seen from below: the sky's light on the clouds (a little dimmer under them, a little brighter again by the light going back
// and forth between the ground and the deck) and the sun's or moon's light through them.
vec3 cloudBase() { return S[kSky + 11u].rgb + S[kSky + 12u].rgb * S[kSky + 7u].w; }
// The deck in a reflection towards r from P: rgb the clouds' light, a the transmittance of the sky behind them (as the layer mode, one read
// where r crosses the deck's middle; a rough surface reads a coarser mip, so it sees the clouds averaged). Far clouds fade into the haze.
vec4 cloudReflect(vec3 P, vec3 r, float rough) {
  float thick = S[kSky + 9u].y, mid = S[kSky + 9u].x + 0.5 * thick;
  if (r.y <= 0.01 || P.y >= mid) return vec4(0.0, 0.0, 0.0, 1.0);
  float t = (mid - P.y) / r.y;
  float lod = min(clamp(log2(max(t * 0.004 * S[kSky + 9u].z * 128.0, 1.0)), 2.5, 4.0) + rough * 4.0, 4.5);   // coarse, as the sky's far clouds
  vec3 p = P + r * t;
  float col = cloudColumn(cloudShapeN(cloudNoise(p.xz, lod)));
  float od = col * S[kSky + 8u].z * thick;
  float T = mix(1.0, exp(-0.5 * od / max(r.y, 0.08)), exp(-t / 20000.0));
  float cv = max(dot(r, S[kSky + 13u].xyz), 0.0);   // brighter towards the light: the silver lining
  vec3 c = cloudBase() + S[kSky + 12u].rgb * (0.3 * pow(cv, 12.0) * exp(-0.3 * od));
  return vec4(c * (1.0 - T), T);
}
// The ambient light (irradiance / pi) for normal n: the sky's, and from above, the cloud bases' instead of the sky they hide.
vec3 envDiffuse(vec3 n) {
  vec3 e = envDiffuseMap(n);
  if (!cloudsLit()) return e;
  return mix(e, cloudBase(), S[kSky + 6u].w * clamp(0.5 + 0.5 * n.y, 0.0, 1.0));
}
// The reflected light towards r from P: the environment (the sky without clouds) behind the clouds.
vec3 envSpecular(vec3 P, vec3 r, float rough) {
  vec3 e = envSpecularMap(r, rough);
  if (!cloudsLit()) return e;
  vec4 c = cloudReflect(P, r, rough);
  return e * c.a + c.rgb;
}
float shadowTile(uint tile, vec3 P, vec3 N, float ndl, uint slot) {
  vec4 tp = S[kTileParams + tile];
  vec4 rect = S[kTileRects + tile];
  uint vb = kShadowVP + tile * 4u;
  mat4 M = mat4(S[vb], S[vb + 1u], S[vb + 2u], S[vb + 3u]);
  float texel = tp.z > 0.5 ? tp.w * (M * vec4(P, 1.0)).w : tp.w;
  vec3 Po = P + N * (texel * (1.5 * (1.0 - clamp(ndl, 0.0, 1.0)) + 0.75));
  vec4 c = M * vec4(Po, 1.0);
  vec3 ndc = c.xyz / c.w;
  vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0 || ndc.z > 1.0 || ndc.z < 0.0) return 1.0;
  int tsz = int(rect.z);
  ivec2 origin = ivec2(int(rect.x), int(rect.y));
  ivec2 base = ivec2(uv * float(tsz));
  float recv = linearDepth(tp, ndc.z) - texel * 1.5;
  float soft = S[kPost].z;
  if (soft <= 0.0) {
    float lit = 0.0;
    for (int y = -1; y <= 1; ++y)
      for (int x = -1; x <= 1; ++x) {
        ivec2 p = origin + clamp(base + ivec2(x, y), ivec2(0), ivec2(tsz - 1));
        float d = texelFetch(textures[nonuniformEXT(slot)], p, 0).r;
        lit += (recv <= linearDepth(tp, d)) ? 1.0 : 0.0;
      }
    return lit / 9.0;
  }
  // PCSS: find the average blocker depth, derive the penumbra width from it, then filter with that radius.
  const bool persp = tp.z > 0.5;
  const float phi = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853;
  vec2 fuv = uv * float(tsz);
  float search = persp ? soft * 0.5 * max(recv - tp.x, 0.0) / max(recv, 1e-3) : soft * 2.0;
  float search_t = clamp(search / texel, 1.5, 16.0);
  float bsum = 0.0, bn = 0.0;
  for (int i = 0; i < 16; ++i) {
    float t = float(i) * 2.39996323 + phi;
    vec2 o = sqrt((float(i) + 0.5) / 16.0) * vec2(cos(t), sin(t)) * search_t;
    ivec2 p = origin + clamp(ivec2(floor(fuv + o)), ivec2(0), ivec2(tsz - 1));
    float d = linearDepth(tp, texelFetch(textures[nonuniformEXT(slot)], p, 0).r);
    if (d < recv) { bsum += d; bn += 1.0; }
  }
  if (bn < 0.5) return 1.0;
  float avg = bsum / bn;
  float width = persp ? soft * 0.5 * (recv - avg) / max(avg, 1e-3) : soft * 0.1 * (recv - avg);
  // a coarser cascade must not blur wider (in metres) than the finest one can: cap the world-space penumbra at 16 of its texels
  float rad = clamp(width / texel, 1.0, persp ? 16.0 : clamp(16.0 * S[kTileParams].w / texel, 1.0, 16.0));
  float lit = 0.0;
  for (int i = 0; i < 24; ++i) {
    float t = float(i) * 2.39996323 + phi;
    vec2 o = sqrt((float(i) + 0.5) / 24.0) * vec2(cos(t), sin(t)) * rad;
    ivec2 p = origin + clamp(ivec2(floor(fuv + o)), ivec2(0), ivec2(tsz - 1));
    float d = texelFetch(textures[nonuniformEXT(slot)], p, 0).r;
    lit += (recv <= linearDepth(tp, d)) ? 1.0 : 0.0;
  }
  return lit / 24.0;
}
float sunShadow(vec3 P, vec3 N, float ndl, uint slot) {
  float vd = dot(P - S[kCamera].xyz, S[kCameraFwd].xyz);
  vec4 splits = S[kSplits];
  uint count = uint(S[kShadowParams].x + 0.5);
  for (uint ci = 0u; ci < count; ++ci)
    if (vd < splits[ci]) {
      float sh = shadowTile(ci, P, N, ndl, slot);
      // blend into the next (coarser) cascade over the last 10% of this slice
      float begin = ci == 0u ? 0.0 : splits[ci - 1u];
      float fade = (vd - mix(begin, splits[ci], 0.9)) / max(splits[ci] - mix(begin, splits[ci], 0.9), 1e-4);
      if (ci + 1u < count && fade > 0.0) sh = mix(sh, shadowTile(ci + 1u, P, N, ndl, slot), clamp(fade, 0.0, 1.0));
      return sh;
    }
  return 1.0;
}
float pointShadow(uint first, vec3 lightPos, vec3 P, vec3 N, float ndl, uint slot) {
  vec3 d = P - lightPos, a = abs(d);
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
vec3 fresnel(vec3 f0, float vh) { return f0 + (1.0 - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0); }

// Texture layers (terrain, kFlagLayers): one layer's albedo and world-space normal, triplanar by world position (whiteout normal blend).
void layerSample(uint aslot, uint nslot, float sc, float nst, vec3 an, vec3 n, vec3 dp1, vec3 dp2, out vec3 alb, out vec3 nrm) {
  vec2 uy = vWorld.xz * sc, ux = vWorld.zy * sc, uz = vWorld.xy * sc;
  alb = vec3(1.0);
  if (aslot != 0xFFFFFFFFu) {
    alb = vec3(0.0);
    if (an.y > 0.01) alb += textureGrad(textures[nonuniformEXT(aslot)], uy, dp1.xz * sc, dp2.xz * sc).rgb * an.y;
    if (an.x > 0.01) alb += textureGrad(textures[nonuniformEXT(aslot)], ux, dp1.zy * sc, dp2.zy * sc).rgb * an.x;
    if (an.z > 0.01) alb += textureGrad(textures[nonuniformEXT(aslot)], uz, dp1.xy * sc, dp2.xy * sc).rgb * an.z;
    alb /= max(an.x * float(an.x > 0.01) + an.y * float(an.y > 0.01) + an.z * float(an.z > 0.01), 1e-4);
  }
  nrm = n;
  if (nslot != 0xFFFFFFFFu) {
    vec3 tx = vec3(0.0, 0.0, 1.0), ty = tx, tz = tx;
    if (an.y > 0.01) ty = textureGrad(textures[nonuniformEXT(nslot)], uy, dp1.xz * sc, dp2.xz * sc).xyz * 2.0 - 1.0;
    if (an.x > 0.01) tx = textureGrad(textures[nonuniformEXT(nslot)], ux, dp1.zy * sc, dp2.zy * sc).xyz * 2.0 - 1.0;
    if (an.z > 0.01) tz = textureGrad(textures[nonuniformEXT(nslot)], uz, dp1.xy * sc, dp2.xy * sc).xyz * 2.0 - 1.0;
    tx.xy *= nst; ty.xy *= nst; tz.xy *= nst;
    tx = vec3(tx.xy + n.zy, abs(tx.z) * n.x);
    ty = vec3(ty.xy + n.xz, abs(ty.z) * n.y);
    tz = vec3(tz.xy + n.xy, abs(tz.z) * n.z);
    nrm = normalize(tx.zyx * an.x + ty.xzy * an.y + tz.xyz * an.z);
  }
}

void main() {
  uint mb = kMaterials + pc.material * kMaterialStride;
  vec4 baseF = S[mb];
  vec4 emisN = S[mb + 1u];
  vec4 mrc = S[mb + 2u];
  uvec4 tex = floatBitsToUint(S[mb + 3u]);
  uvec4 tex2 = floatBitsToUint(S[mb + 4u]);
  uint flags = tex2.y;

  // derivatives first: they are undefined once neighbouring lanes have discarded
  vec3 dp1 = dFdx(vWorld), dp2 = dFdy(vWorld);
  vec2 du1 = dFdx(vUV), du2 = dFdy(vUV);
  vec4 base = baseF * texture(textures[nonuniformEXT(tex.x)], vUV);
  if ((flags & 8u) != 0u) {  // detail layer: four tiling patterns, triplanar by world position, weighted by the splat map
    vec4 dp = S[mb + 5u];
    vec3 an = pow(abs(normalize(vNormal)), vec3(4.0));
    an /= max(an.x + an.y + an.z, 1e-4);
    vec2 pxz = vWorld.xz * dp.x, pxy = vWorld.xy * dp.x, pzy = vWorld.zy * dp.x;
    uint ds = floatBitsToUint(S[mb + 4u]).z;
    vec4 pat = textureGrad(textures[nonuniformEXT(ds)], pxz, dp1.xz * dp.x, dp2.xz * dp.x) * an.y +
               textureGrad(textures[nonuniformEXT(ds)], pxy, dp1.xy * dp.x, dp2.xy * dp.x) * an.z +
               textureGrad(textures[nonuniformEXT(ds)], pzy, dp1.zy * dp.x, dp2.zy * dp.x) * an.x;
    vec4 w = texture(textures[nonuniformEXT(floatBitsToUint(S[mb + 4u]).w)], vUV);
    base.rgb *= max(1.0 + dp.y * (dot(pat, w) * 2.0 - 1.0), 0.0);
  }
  vec3 layerN = vec3(0.0);
  if ((flags & 128u) != 0u) {  // texture layers blended by the splat weights
    uint lt = floatBitsToUint(S[mb + 5u].w);
    uvec4 hd = floatBitsToUint(S[lt]);
    vec4 wa = texture(textures[nonuniformEXT(hd.y)], vUV);
    vec4 wb = hd.z != 0xFFFFFFFFu ? texture(textures[nonuniformEXT(hd.z)], vUV) : vec4(0.0);
    float ws[8] = float[8](wa.x, wa.y, wa.z, wa.w, wb.x, wb.y, wb.z, wb.w);
    vec3 n0 = normalize(vNormal);
    vec3 an = pow(abs(n0), vec3(4.0));
    an /= max(an.x + an.y + an.z, 1e-4);
    vec3 alb = vec3(0.0), nsum = vec3(0.0);
    float wsum = 0.0;
    uint cnt = min(hd.x, 8u);
    for (uint l = 0u; l < cnt; ++l) {
      float w = ws[l];
      if (w < 0.02) continue;
      vec4 lp = S[lt + 1u + l];
      uvec2 ls = floatBitsToUint(lp.xy);
      vec3 a, nn;
      layerSample(ls.x, ls.y, lp.z, lp.w, an, n0, dp1, dp2, a, nn);
      alb += a * w; nsum += nn * w; wsum += w;
    }
    if (wsum > 0.0) { base.rgb = baseF.rgb * alb / wsum; layerN = nsum; }
    else base.rgb = baseF.rgb;
    base.a = baseF.a;
  }
  if ((flags & 1u) != 0u && base.a < mrc.z) discard;
  if ((flags & 2u) != 0u) { outColor = base; return; }

  vec3 N = normalize(vNormal);
  if (!gl_FrontFacing) N = -N;
  if ((flags & 4u) != 0u) {
    float det = du1.x * du2.y - du2.x * du1.y;
    if (abs(det) > 1e-20) {
      vec3 T = (dp1 * du2.y - dp2 * du1.y) / det;
      T = normalize(T - N * dot(N, T));
      vec3 B = cross(N, T);
      vec3 tn = texture(textures[nonuniformEXT(tex.z)], vUV).xyz * 2.0 - 1.0;
      if (tn.z < -0.99) tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));  // BC5 (two channels, blue reads 0): rebuild z
      tn.xy *= emisN.w;
      N = normalize(mat3(T, B, N) * tn);
    }
  }
  if ((flags & 128u) != 0u && dot(layerN, layerN) > 1e-8) N = normalize(gl_FrontFacing ? layerN : -layerN);

  vec3 mr = texture(textures[nonuniformEXT(tex.y)], vUV).rgb;
  float metallic = clamp(mrc.x * mr.b, 0.0, 1.0);
  float rough = clamp(mrc.y * mr.g, 0.045, 1.0);
  float ao = 1.0 + mrc.w * (texture(textures[nonuniformEXT(tex.w)], vUV).r - 1.0);
  if (pc.aoSlot != 0xFFFFFFFFu) ao *= mix(1.0, texelFetch(textures[nonuniformEXT(pc.aoSlot)], ivec2(gl_FragCoord.xy), 0).r, S[kPost].y);
  vec3 emissive = emisN.rgb * texture(textures[nonuniformEXT(tex2.x)], vUV).rgb;

  vec3 V = normalize(S[kCamera].xyz - vWorld);
  float nv = max(dot(N, V), 1e-4);
  vec3 f0 = mix(vec3(0.04), base.rgb, metallic);
  vec3 diffuseColor = base.rgb * (1.0 - metallic);
  float a = rough * rough;

  vec3 Lo = vec3(0.0);
  uint count = floatBitsToUint(S[kCounts].x);
  uint shadowSlot = floatBitsToUint(S[kCounts].y);
  uint sunLight = floatBitsToUint(S[kCounts].z);
  bool haveShadow = shadowSlot != 0xFFFFFFFFu;
  for (uint i = 0u; i < count; ++i) {
    uint lb = kLights + i * kLightStride;
    vec4 l0 = S[lb], l1 = S[lb + 1u], l2 = S[lb + 2u], l3 = S[lb + 3u];
    uint type = uint(l1.w + 0.5);
    vec3 L;
    float att = 1.0;
    if (type == 0u) {
      L = -l1.xyz;
    } else {
      vec3 d = l0.xyz - vWorld;
      float dist2 = max(dot(d, d), 1e-4);
      L = d * inversesqrt(dist2);
      att = 1.0 / dist2;
      if (l0.w > 0.0) { float r = dist2 / (l0.w * l0.w); float w = clamp(1.0 - r * r, 0.0, 1.0); att *= w * w; }
      if (type == 2u) { float cd = dot(l1.xyz, -L); float s = clamp(cd * l3.x + l3.y, 0.0, 1.0); att *= s * s; }
    }
    float nl = dot(N, L);
    if (nl <= 0.0 || att <= 0.0) continue;
    vec3 H = normalize(L + V);
    float nh = max(dot(N, H), 0.0), vh = max(dot(V, H), 0.0);
    vec3 F = fresnel(f0, vh);
    vec3 spec = F * (distGGX(nh, a) * visSmith(nv, nl, a));
    vec3 diff = (1.0 - F) * diffuseColor / PI;
    float sh = 1.0;
    if (haveShadow) {
      if (i == sunLight) sh = sunShadow(vWorld, N, nl, shadowSlot);
      else if (l3.z >= 0.0) sh = type == 1u ? pointShadow(uint(l3.z + 0.5), l0.xyz, vWorld, N, nl, shadowSlot) : shadowTile(uint(l3.z + 0.5), vWorld, N, nl, shadowSlot);
    }
    if (type == 0u) sh *= cloudShadow(vWorld, L);
    Lo += (diff + spec) * l2.rgb * (att * nl * sh);
  }

  // ambient: procedural sky as diffuse irradiance + split-sum specular (Karis' analytic environment BRDF)
  vec3 R = reflect(-V, N);
  const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022), c1 = vec4(1.0, 0.0425, 1.04, -0.04);
  vec4 r = rough * c0 + c1;
  float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
  vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
  vec3 ambient = diffuseColor * envDiffuse(N) * ao + envSpecular(vWorld, R, rough) * (f0 * AB.x + AB.y) * ao;

  outColor = vec4(aerial(Lo + ambient + emissive, vWorld), base.a);
}
