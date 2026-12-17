#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Background fragment stage: HDR environment map (when set) or the procedural sky gradient, from the scene block.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
// Fullscreen constants (the renderers' PostConstants): u[0] the cloud image the sky pass reads (~0u: march the clouds here), u[1] the frame
// number, u[2] flags (1: shift the ray offsets every frame, for a temporal filter; 2: the cloud pass jitters its rays inside the pixel),
// u[3] the cloud pass's history image (~0u none), u[4], u[5] the cloud pass's size, u[8..23] the previous frame's view-projection.
layout(push_constant) uniform PC { uint u[24]; } pc;
const float PI = 3.14159265359;
const uint kCamera = 4u, kSky = 161u;
// ---- physical sky (Lumina; render/scene_view.h SkyFrame) ---------------------------------------------------------------------------
bool skyOn() { return (floatBitsToUint(S[kSky + 1u].w) & 1u) != 0u; }
vec2 skyUV(vec3 d) {
  float lat = asin(clamp(d.y, -1.0, 1.0));
  float x = sqrt(abs(lat) / (0.5 * PI));
  return vec2(atan(d.x, -d.z) / (2.0 * PI) + 0.5, 0.5 + 0.5 * (lat < 0.0 ? -x : x));
}
// Distant surfaces fade into the air: the aerial perspective table holds in-scattered light and transmittance by direction and distance.
// The table along direction `dir` (unit) at `len` world metres: rgb in-scattered light, a transmittance.
vec4 aerialAlong(vec3 dir, float len) {
  float dist = len * S[kSky + 4u].z;
  vec2 uv = skyUV(dir);
  const float N = 32.0, SL = 16.0;
  float u = clamp(uv.x, 0.5 / N, 1.0 - 0.5 / N), w = clamp(uv.y, 0.5 / N, 1.0 - 0.5 / N);
  float sl = sqrt(min(dist / S[kSky + 4u].w, 1.0)) * SL - 1.0;
  float s0 = floor(sl), f = sl - s0;
  uint slot = floatBitsToUint(S[kSky + 4u].y);
  vec4 a = s0 < 0.0 ? vec4(0.0, 0.0, 0.0, 1.0) : textureLod(textures[nonuniformEXT(slot)], vec2((s0 + u) / SL, w), 0.0);
  vec4 b = textureLod(textures[nonuniformEXT(slot)], vec2((min(s0 + 1.0, SL - 1.0) + u) / SL, w), 0.0);
  return mix(a, b, f);
}
vec3 aerial(vec3 col, vec3 wpos) {
  if (!skyOn()) return col;
  vec3 v = wpos - S[kCamera].xyz;
  float len = length(v);
  if (len < 1e-4) return col;
  vec4 r = aerialAlong(v / len, len);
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
// `discs`: how much of the stars, moon and sun gets through (the clouds in front of them; 1 clear).
vec3 skyBackground(vec3 d, float discs) {
  uint vs = floatBitsToUint(S[kSky + 4u].x);
  vec2 uv = skyUV(d);
  uv.y = clamp(uv.y, 0.5 + 0.5 / 108.0, 1.0 - 0.5 / 108.0);  // below the horizon: the horizon colour, darkening towards the ground
  vec3 col = textureLod(textures[nonuniformEXT(vs)], uv, 0.0).rgb * (1.0 - 0.65 * smoothstep(0.0, 0.2, -d.y));
  float horizon = smoothstep(-0.01, 0.02, d.y);
  float sb = S[kSky + 5u].w;
  if (sb > 0.0 && discs > 0.0) col += skyNight(d) * (sb * horizon * discs);
  vec3 m = S[kSky + 2u].xyz;
  float mc = S[kSky + 2u].w, dm = dot(d, m);
  if (dm > mc && discs > 0.0) {  // the moon: a sphere lit by the sun, with a little earthshine
    float sr2 = 1.0 - mc * mc;
    vec3 t = d - m * dm;
    float x2 = clamp(dot(t, t) / sr2, 0.0, 1.0);
    vec3 n = t * inversesqrt(sr2) - m * sqrt(1.0 - x2);
    col = mix(col, col * 0.2 + S[kSky + 3u].rgb * (0.02 + max(dot(n, S[kSky].xyz), 0.0)) * horizon, discs);
  }
  vec3 s = S[kSky].xyz;
  float sc = S[kSky].w, ds = dot(d, s);
  if (ds > sc && discs > 0.0) {  // the sun disc, darker at the limb
    float x2 = clamp((1.0 - ds * ds) / (1.0 - sc * sc), 0.0, 1.0);
    col += S[kSky + 1u].rgb * (1.0 - 0.6 * (1.0 - sqrt(1.0 - x2))) * (horizon * discs);
  }
  return col;
}
// ---- clouds (sky/clouds.h; SkyFrame [8..13]) ----------------------------------------------------------------------------------------
vec4 cloudNoise(vec2 xz, float lod) {
  return textureLod(textures[nonuniformEXT(floatBitsToUint(S[kSky + 8u].w))], (xz + S[kSky + 10u].xy) * S[kSky + 9u].z, lod);
}
float cloudShapeN(vec4 n) {
  float cov = S[kSky + 8u].y;
  return clamp((n.r - (1.0 - cov)) / max(cov, 0.05), 0.0, 1.0);
}
// The deck follows the Earth's curve, so it reaches the horizon instead of ending at a cut-off distance. Altitude above the ground under
// the camera: y + r^2 / 2R (r the horizontal distance from the camera; exact enough out to hundreds of km, and well within float precision).
const float kEarthR = 6360000.0;
float cloudAlt(vec3 p) { vec2 r = p.xz - S[kCamera].xz; return p.y + dot(r, r) * (0.5 / kEarthR); }
// Distances along the ray from ro (the camera) where the altitude is H: roots of k t^2 + d.y t + (ro.y - H) = 0, k = |d.xz|^2 / 2R; the
// smaller in .x, the larger in .y; (-1, -1) none.
vec2 cloudShellRoots(vec3 ro, vec3 d, float H) {
  float k = dot(d.xz, d.xz) * (0.5 / kEarthR), c = ro.y - H;
  if (k < 1e-12) { float t = abs(d.y) > 1e-6 ? -c / d.y : -1.0; return vec2(t, t); }
  float disc = d.y * d.y - 4.0 * k * c;
  if (disc < 0.0) return vec2(-1.0);
  float q = sqrt(disc);
  return vec2((-d.y - q) / (2.0 * k), (-d.y + q) / (2.0 * k));
}
// Where the ray meets the ground (altitude 0), or a huge distance if it does not: the curved deck goes on below the horizon, the ground hides it.
float cloudGround(vec3 ro, vec3 d) { vec2 g = cloudShellRoots(ro, d, 0.0); return ro.y > 0.0 && g.x > 0.0 ? g.x : 1e30; }
// The part of the ray inside the deck between altitudes lo and hi (the first such span, before the ground), t0 < t1, or t1 <= t0 for none.
vec2 cloudShellSpan(vec3 ro, vec3 d, float lo, float hi) {
  vec2 a = cloudShellRoots(ro, d, lo), b = cloudShellRoots(ro, d, hi), r;
  if (ro.y < lo) r = vec2(max(a.y, 0.0), b.y);                         // below: up through the base, out through the top
  else if (ro.y < hi) r = vec2(0.0, a.x > 0.0 ? min(a.x, b.y) : b.y);  // inside: out through the top, or down through the base
  else if (b.x <= 0.0) r = vec2(0.0, -1.0);                            // above, looking past it
  else r = vec2(b.x, a.x > 0.0 ? a.x : b.y);                           // above: in through the top, out through the base or the top
  r.y = min(r.y, cloudGround(ro, d));
  return r;
}
// Cloud types (sky/clouds.cpp cloud_type_params): top_min, top_shape, billow, anvil, blended by [12].w (0 stratus .. 3 cumulonimbus).
vec4 cloudType() {
  float t = clamp(S[kSky + 12u].w, 0.0, 3.0);
  const vec4 r0 = vec4(0.12, 0.10, 0.25, 0.0), r1 = vec4(0.20, 0.30, 0.55, 0.0), r2 = vec4(0.0, 1.0, 0.80, 0.0), r3 = vec4(0.35, 0.65, 0.60, 1.0);
  return t < 1.0 ? mix(r0, r1, t) : t < 2.0 ? mix(r1, r2, t - 1.0) : mix(r2, r3, t - 2.0);
}
// How much of the deck's thickness the cloud fills over a point of shape `sh` (sky/clouds.cpp cloud_column).
float cloudColumn(float sh) {
  if (sh <= 0.0) return 0.0;
  vec4 tp = cloudType();
  float x = min(sh / 0.25, 1.0);
  return min(tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh, 1.0);
}
// The tileable 3D noise (sky/clouds.h cloud_detail_noise): 32^3 in an 8 x 4 atlas of 34^2 slices whose borders wrap. p in periods.
bool cloud3DOn() { return floatBitsToUint(S[kSky + 11u].w) != 0xFFFFFFFFu; }
vec4 cloud3D(vec3 p) {
  uint slot = floatBitsToUint(S[kSky + 11u].w);
  vec3 q = fract(p) * 32.0;
  float zf = q.z - 0.5, z0 = floor(zf), fz = zf - z0;
  int s0 = int(z0) & 31, s1 = (int(z0) + 1) & 31;
  const vec2 inv = vec2(1.0 / 272.0, 1.0 / 136.0);
  vec2 a = (vec2(float(s0 % 8), float(s0 / 8)) * 34.0 + 1.0 + q.xy) * inv;
  vec2 b = (vec2(float(s1 % 8), float(s1 / 8)) * 34.0 + 1.0 + q.xy) * inv;
  return mix(textureLod(textures[nonuniformEXT(slot)], a, 0.0), textureLod(textures[nonuniformEXT(slot)], b, 0.0), fz);
}
// Extinction per metre inside the deck. The type sets the top over each point (top_min + top_shape * shape); under it the cloud is dense, and
// within a quarter of the deck of its surface the 3D noise carves billows and frays the edges (`full`: the view march; the light march reads
// the shape alone). Storm clouds spread out under the top (the anvil, from a blurred read of the shape). The 3D noise fades out with `lod`
// (it has no mips): far clouds keep their shape and lose the small billows.
float cloudSigma(vec3 p, float lod, bool full) {
  float base = S[kSky + 9u].x, thick = S[kSky + 9u].y;
  float h = (cloudAlt(p) - base) / thick;
  if (h <= 0.0 || h >= 1.0) return 0.0;
  vec4 tp = cloudType();
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  float x = min(sh / 0.25, 1.0);   // the type's minimum height grows in over the edge (no walls)
  float d = sh > 0.0 ? (tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh - h) * 4.0 : -1.0;
  float an = tp.w * smoothstep(0.6, 0.85, h) * (1.0 - smoothstep(0.92, 1.0, h));
  if (an > 0.0) d = max(d, an * smoothstep(0.0, 0.3, cloudShapeN(cloudNoise(p.xz, lod + 2.5))) * 1.5);
  if (d <= 0.0) return 0.0;
  d *= smoothstep(0.0, 0.08, h);
  if (full && cloud3DOn()) {
    vec3 q = vec3(p.x + S[kSky + 10u].x, p.y, p.z + S[kSky + 10u].y) * (S[kSky + 9u].z * 12.0);
    float fb = (1.0 - smoothstep(1.5, 3.0, lod)) * tp.z;
    if (fb > 0.0 && d < 1.6) d -= (1.0 - cloud3D(q).r) * fb * 1.5;   // billows: carve the surface
    d = clamp(d, 0.0, 1.0);
    float det = S[kSky + 10u].z * (1.0 - smoothstep(0.5, 2.0, lod));
    if (d > 0.0 && d < 1.0 && det > 0.0) {   // fine detail frays the thin edges
      vec4 e = cloud3D(q * 4.3 + vec3(0.0, -0.4 * h, 0.0));
      d = clamp(d - det * 0.45 * (0.6 * e.g + 0.4 * e.b) * (1.0 - d), 0.0, 1.0);
    }
  }
  return clamp(d, 0.0, 1.0) * S[kSky + 8u].z;
}
float hgPhase(float c, float g) { float g2 = g * g; return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5)); }
// A strong forward lobe (the silver lining round a cloud in front of the sun), a broad one and a little back-scatter. k < 1 widens the
// lobes for the higher orders of scattering, which spread the light out.
float cloudPhase(float c, float k) { return 0.4 * hgPhase(c, 0.85 * k) + 0.3 * hgPhase(c, 0.35 * k) + 0.3 * hgPhase(c, -0.25 * k); }
vec3 cloudPhases(float c) { return vec3(cloudPhase(c, 1.0), cloudPhase(c, 0.5), 0.08); }   // the third order: about isotropic (1 / 4 pi)
// Light scattered towards the eye per unit of extinction, at a point with `od` of cloud towards the light, at height h (0 base .. 1 top), of
// local density dn (0..1 of the full density), seen at cos `cv` from the light:
// - the direct light in three orders of scattering (each weaker, through less of the optical depth, with a wider phase: the light that
//   wanders through a cloud lights its inside and its shaded side);
// - powder: the sunlit skin of a dense cloud is darker than just inside it, where scattered light has built up (not seen against the light);
// - the sky's light from above, dimmer towards the base and inside dense cloud, and a little light bounced up from the ground below.
vec3 cloudLight(float od, float h, float dn, vec3 ph, float cv) {
  float direct = ph.x * exp(-od) + 0.5 * ph.y * exp(-0.5 * od) + ph.z * exp(-0.25 * od);
  float pw = 1.0 - exp(-1.5 * od - 6.0 * dn);
  direct *= mix(1.0, 0.7 + 0.3 * pw, 1.0 - smoothstep(-0.3, 0.7, cv));
  vec3 Lc = S[kSky + 12u].rgb;
  vec3 amb = S[kSky + 11u].rgb * (mix(0.45, 1.0, pow(clamp(h, 0.0, 1.0), 0.7)) * (1.0 - 0.2 * dn));
  vec3 bounce = Lc * (0.02 * max(S[kSky + 13u].y, 0.0) * (1.0 - 0.6 * S[kSky + 8u].y) * (1.0 - h) * (1.0 - h));   // the ground under a deck is in shade
  return Lc * direct + amb + bounce;
}
// Steps along the view ray and towards the light by quality ([10].w: 0 low .. 3 epic).
int cloudSteps() { int q = int(S[kSky + 10u].w + 0.5); return q <= 0 ? 32 : q == 1 ? 48 : q == 2 ? 64 : 128; }
int cloudLightSteps() { int q = int(S[kSky + 10u].w + 0.5); return q <= 0 ? 2 : q == 1 ? 3 : q == 2 ? 3 : 5; }
// Interleaved gradient noise: a per-pixel offset whose neighbours differ evenly (far less visible than white noise).
float cloudIGN(vec2 px) { return fract(52.9829189 * fract(dot(px, vec2(0.06711056, 0.00583715)))); }
// The start offset of a pixel's ray: interleaved gradient noise, moved on by the golden ratio every frame when something averages frames
// (TAA, or the clouds' own temporal filter), so the remaining pattern turns into noise that averages away instead of standing still.
float cloudJitter(vec2 px) {
  float j = cloudIGN(px);
  return (pc.u[2] & 1u) != 0u ? fract(j + 0.618034 * float(pc.u[1] & 1023u)) : j;
}
// Mip level whose texels are about `len` metres (the pattern is 128 texels per tile).
float cloudLod(float len) { return clamp(log2(max(len * S[kSky + 9u].z * 128.0, 1.0)), 0.0, 5.0); }
// Where the view ray crosses the middle of the deck: the deck's coarse shape there (0 none), for hiding stars, moon and sun smoothly.
float cloudCoarse(vec3 ro, vec3 d) {
  vec2 r = cloudShellRoots(ro, d, S[kSky + 9u].x + 0.5 * S[kSky + 9u].y);
  float t = ro.y < S[kSky + 9u].x + 0.5 * S[kSky + 9u].y ? r.y : r.x;
  if (t <= 0.0 || t > 400000.0 || t > cloudGround(ro, d)) return 0.0;
  return cloudShapeN(cloudNoise((ro + d * t).xz, max(cloudLod(t * 0.004), 2.5)));
}
// Both return rgb = light the clouds send towards the eye, a = transmittance of what is behind them (T, the same), and in `tm` the
// distance to the cloud (transmittance-weighted), where skyWithClouds puts the air in front of it.
// The cheap layer: one plane through the middle of the clouds, read a few times. The type's column gives the cloud's depth there (how
// much it hides); the detail channels fray the thin edges and make the light lumpy (cauliflower tops) instead of flat; two reads towards the
// light along its path up through the cloud shade the side away from it and the thick middle, so a cloud has a bright rim on the lit side
// and a darker base, lit like the volume (cloudLight).
vec4 cloudLayer(vec3 ro, vec3 d, out float T, out float tm) {
  T = 1.0;
  tm = 0.0;
  float base = S[kSky + 9u].x, thick = S[kSky + 9u].y;
  vec4 tp = cloudType();
  float hm = 0.5 * min(tp.x + tp.y, 1.0);
  vec2 rr = cloudShellRoots(ro, d, base + hm * thick);
  float t = ro.y < base + hm * thick ? rr.y : rr.x;
  if (t <= 0.0 || t > 400000.0 || t > cloudGround(ro, d)) return vec4(0.0, 0.0, 0.0, 1.0);
  tm = t;
  vec3 p = ro + d * t;
  float lod = max(clamp(log2(t / 4000.0 + 1.0), 0.0, 4.0), cloudLod(t * 0.002 / max(abs(d.y), 0.05)));
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  if (sh <= 0.0) return vec4(0.0, 0.0, 0.0, 1.0);
  float det = S[kSky + 10u].z * (1.0 - smoothstep(1.0, 3.5, lod));
  float lump = 0.5;
  if (det > 0.0) {
    vec4 e = cloudNoise(p.xz * 5.3 + vec2(0.37, 0.71) * thick, lod);
    lump = 0.6 * e.b + 0.4 * e.a;
    sh = clamp(sh - det * 0.6 * lump * (1.0 - sh), 0.0, 1.0);
    if (sh <= 0.0) return vec4(0.0, 0.0, 0.0, 1.0);
  }
  float sg = S[kSky + 8u].z, col = cloudColumn(sh);
  vec3 L = S[kSky + 13u].xyz;
  // the light's path from the plane up and out of the cloud, sideways: read the shape a third and all the way along it
  vec2 run = L.xz / max(L.y, 0.15) * (max(tp.x + tp.y - hm, 0.1) * thick);
  float l1 = cloudColumn(cloudShapeN(cloudNoise(p.xz + run * 0.35, lod + 0.5)));
  float l2 = cloudColumn(cloudShapeN(cloudNoise(p.xz + run, lod + 1.0)));
  // looking up, the base shows: lit through the whole column; low over the horizon, the sides: lit along the path towards the light
  float up = smoothstep(0.08, 0.5, abs(d.y));
  float od = mix(0.6 * l1 + 0.4 * l2 + 0.2 * col, col, up) * sg * thick * 0.25 * (0.6 + 0.8 * det * lump);
  float cv = dot(d, L);
  float h = d.y > 0.0 ? mix(0.5, 0.1 + 0.4 * (1.0 - col), up) : 0.85;
  vec3 c = cloudLight(od, h, min(col * 1.5, 1.0), cloudPhases(cv), cv);
  T = exp(-col * sg * thick * 0.5 / max(abs(d.y), 0.08));
  return vec4(c * (1.0 - T), T);
}
vec4 cloudVolume(vec3 ro, vec3 d, out float T, out float tm) {
  T = 1.0;
  tm = 0.0;
  float base = S[kSky + 9u].x, thick = S[kSky + 9u].y;
  vec2 sp = cloudShellSpan(ro, d, base, base + thick);
  float t0 = sp.x, t1 = min(sp.y, min(t0 + 120000.0, 400000.0));   // towards the horizon the path through the deck is long: march its first 120 km
  if (t1 <= t0) return vec4(0.0, 0.0, 0.0, 1.0);
  // Steps grow with distance (t = t0 + len u^2): short near the camera, where detail shows, long far away, where the noise is read at a coarser
  // mip that matches the step (so a long step averages the cloud instead of landing in or out of it).
  int N = cloudSteps(), NL = cloudLightSteps();
  float len = t1 - t0, j = cloudJitter(gl_FragCoord.xy);
  vec3 L = S[kSky + 13u].xyz;
  float cv = dot(d, L), ls = thick * 0.4 / (exp2(float(NL)) - 1.0);   // first light step; each next one twice as long
  vec3 ph = cloudPhases(cv);
  float isg = 1.0 / max(S[kSky + 8u].z, 1e-6);
  vec3 acc = vec3(0.0);
  float wt = 0.0, wsum = 0.0;
  for (int i = 0; i < N && T > 0.01; ++i) {
    float u = (float(i) + j) / float(N);
    float t = t0 + len * u * u, dt = len * 2.0 * u / float(N) + len / float(N * N);
    vec3 p = ro + d * t;
    float lod = max(clamp(log2(t / 4000.0 + 1.0), 0.0, 4.0), cloudLod(dt * 0.5));
    float sg = cloudSigma(p, lod, true);
    if (sg <= 0.0) continue;
    float od = 0.0;
    // towards the light: short steps first (the lit surface of a dense cloud is resolved), doubling outwards
    for (int k = 0; k < NL; ++k) {
      float l = ls * exp2(float(k));
      od += cloudSigma(p + L * (ls * (exp2(float(k)) - 1.0) + 0.5 * l), lod + min(float(k), 2.0), false) * l;
    }
    float tr = exp(-min(sg * dt, 1.5));   // a dense surface spreads over a few steps instead of the step that hits it
    acc += T * cloudLight(od, (cloudAlt(p) - base) / thick, min(sg * isg, 1.0), ph, cv) * (1.0 - tr);
    wt += T * (1.0 - tr) * t;
    wsum += T * (1.0 - tr);
    T *= tr;
  }
  tm = wsum > 0.0 ? wt / wsum : t0;
  return vec4(acc, T);
}
// The clouds towards d: rgb the light they send to the eye with the air in front of them, a their transmittance. The air: the aerial
// perspective table to its range, then beyond it the clouds sink into the sky's own colour (which is the light of the whole path through
// the air), so a deck reaching the horizon fades into the haze there.
float cloudDist = 0.0;   // cloudTerm's distance to the clouds, for the cloud pass's reprojection
vec4 cloudTerm(vec3 ro, vec3 d) {
  float T, tm;
  vec4 c = S[kSky + 8u].x < 1.5 ? cloudLayer(ro, d, T, tm) : cloudVolume(ro, d, T, tm);
  cloudDist = tm;
  if (T >= 1.0) return vec4(0.0, 0.0, 0.0, 1.0);
  vec4 ap = aerialAlong(d, tm);
  vec3 cl = c.rgb * ap.a + ap.rgb * (1.0 - T);
  float range = S[kSky + 4u].w / max(S[kSky + 4u].z, 1e-9);   // the table's range in world metres
  float far = 1.0 - exp(-max(tm - range, 0.0) / (2.0 * range));
  return vec4(mix(cl, skyBackground(d, 0.0) * (1.0 - T), far), T);
}
// The sky with its clouds (marched here, or read from the cloud pass's image at uv): the stars, moon and sun are hidden by the clouds'
// transmittance and by the deck's coarse shape (smooth, so a noisy edge never lets a star through), then the cloud light is added.
vec3 skyWithClouds(vec3 d, vec2 uv) {
  float m = S[kSky + 8u].x;
  if (m < 0.5) return skyBackground(d, 1.0);
  vec3 ro = S[kCamera].xyz;
  uint ct = pc.u[0];
  vec4 c = ct != 0xFFFFFFFFu ? textureLod(textures[nonuniformEXT(ct)], uv, 0.0) : cloudTerm(ro, d);
  float T = clamp(c.a, 0.0, 1.0);
  float discs = T * T * (1.0 - smoothstep(0.0, 0.35, cloudCoarse(ro, d)));
  return skyBackground(d, discs) * T + c.rgb;
}
#ifdef CLOUD_PASS
// The cloud pass: the clouds alone into their own image (full, half or quarter size), then the sky pass reads it. With a history it is a
// temporal filter: each frame's rays start at another offset and sit at another point inside the pixel, and the result is blended with
// last frame's, found where the cloud was (by the transmittance-weighted distance; along the direction when there is none).
void main() {
  vec2 size = vec2(float(pc.u[4]), float(pc.u[5]));
  vec2 ndc = vNdc;
  if ((pc.u[2] & 2u) != 0u) ndc += (fract(vec2(0.7548777, 0.5698403) * float(pc.u[1] & 1023u) + 0.5) - 0.5) * 2.0 / size;   // R2 sequence
  mat4 inv = mat4(S[20], S[21], S[22], S[23]);
  vec4 w = inv * vec4(ndc, 1.0, 1.0);
  vec3 ro = S[kCamera].xyz;
  vec3 d = normalize(w.xyz / w.w - ro);
  vec4 cur = skyOn() && S[kSky + 8u].x >= 0.5 ? cloudTerm(ro, d) : vec4(0.0, 0.0, 0.0, 1.0);
  uint hs = pc.u[3];
  if (hs != 0xFFFFFFFFu && cur == cur) {
    mat4 pvp;
    for (int k = 0; k < 4; ++k) pvp[k] = uintBitsToFloat(uvec4(pc.u[8 + 4 * k], pc.u[9 + 4 * k], pc.u[10 + 4 * k], pc.u[11 + 4 * k]));
    // where the clouds were: the distance to them, kept in the history's alpha would cost a channel, so take this frame's (they move slowly)
    float tm = cur.a < 0.999 ? cloudDist : 0.0;
    vec4 hp = tm > 0.0 ? pvp * vec4(ro + d * tm, 1.0) : pvp * vec4(d, 0.0);
    if (hp.w > 1e-6) {
      vec2 uv = hp.xy / hp.w * 0.5 + 0.5;
      if (all(greaterThanEqual(uv, vec2(0.0))) && all(lessThanEqual(uv, vec2(1.0)))) {
        vec4 h = textureLod(textures[nonuniformEXT(hs)], uv, 0.0);
        if (h == h) cur = mix(h, cur, 0.1);
      }
    }
  }
  outColor = cur;
}
#else
void main() {
  mat4 inv = mat4(S[20], S[21], S[22], S[23]);
  vec4 w = inv * vec4(vNdc, 1.0, 1.0);
  vec3 d = normalize(w.xyz / w.w - S[4].xyz);
  uvec4 ep = floatBitsToUint(S[12]);
  vec3 col;
  if (skyOn()) {
    col = skyWithClouds(d, vNdc * 0.5 + 0.5);
  } else if ((ep.w & 1u) != 0u) {
    float rot = S[12].z, c = cos(rot), s = sin(rot);
    vec3 r = vec3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
    vec2 uv = vec2(atan(r.x, -r.z) / (2.0 * PI) + 0.5, acos(clamp(r.y, -1.0, 1.0)) / PI);
    col = textureLod(textures[nonuniformEXT(ep.x)], uv, 0.0).rgb * S[5].w;
  } else {
    float t = clamp(d.y, -1.0, 1.0);
    col = t >= 0.0 ? mix(S[7].rgb, S[6].rgb, sqrt(t)) : mix(S[7].rgb, S[8].rgb, sqrt(-t));
  }
  outColor = vec4(col, 1.0);
}
#endif
