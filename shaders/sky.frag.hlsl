// Background fragment stage: HDR environment map (when set) or the procedural sky gradient, from the scene block.
#include "ignis.hlsli"
// Fullscreen constants (the renderers' PostConstants): u[0] the cloud image the sky pass reads (~0u: march the clouds here), u[1] the frame
// number, u[2] flags (1: shift the ray offsets every frame, for a temporal filter; 2: the cloud pass jitters its rays inside the pixel),
// u[3] the cloud pass's history image (~0u none), u[4], u[5] the cloud pass's size, u[8..23] the previous frame's view-projection.
IG_PUSH(PCWords, pc);
static float2 vNdc;
static float4 fragCoord;
static const uint kCamera = 4u, kSky = 161u;
// ---- physical sky (Lumina; render/scene_view.h SkyFrame) ---------------------------------------------------------------------------
bool skyOn() { return (asuint(S(kSky + 1u).w) & 1u) != 0u; }
float2 skyUV(float3 d) {
  float lat = asin(clamp(d.y, -1.0, 1.0));
  float x = sqrt(abs(lat) / (0.5 * PI));
  return float2(atan2(d.x, -d.z) / (2.0 * PI) + 0.5, 0.5 + 0.5 * (lat < 0.0 ? -x : x));
}
// Distant surfaces fade into the air: the aerial perspective table holds in-scattered light and transmittance by direction and distance.
// The table along direction `dir` (unit) at `len` world metres: rgb in-scattered light, a transmittance.
float4 aerialAlong(float3 dir, float len) {
  float dist = len * S(kSky + 4u).z;
  float2 uv = skyUV(dir);
  const float N = 32.0, SL = 16.0;
  float u = clamp(uv.x, 0.5 / N, 1.0 - 0.5 / N), w = clamp(uv.y, 0.5 / N, 1.0 - 0.5 / N);
  float sl = sqrt(min(dist / S(kSky + 4u).w, 1.0)) * SL - 1.0;
  float s0 = floor(sl), f = sl - s0;
  uint slot = asuint(S(kSky + 4u).y);
  float4 a = s0 < 0.0 ? float4(0.0, 0.0, 0.0, 1.0) : tex_level(slot, float2((s0 + u) / SL, w), 0.0);
  float4 b = tex_level(slot, float2((min(s0 + 1.0, SL - 1.0) + u) / SL, w), 0.0);
  return lerp(a, b, f);
}
float3 aerial(float3 col, float3 wpos) {
  if (!skyOn()) return col;
  float3 v = wpos - S(kCamera).xyz;
  float len = length(v);
  if (len < 1e-4) return col;
  float4 r = aerialAlong(v / len, len);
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
// `discs`: how much of the stars, moon and sun gets through (the clouds in front of them; 1 clear).
float3 skyBackground(float3 d, float discs) {
  uint vs = asuint(S(kSky + 4u).x);
  float2 uv = skyUV(d);
  uv.y = clamp(uv.y, 0.5 + 0.5 / 108.0, 1.0 - 0.5 / 108.0);  // below the horizon: the horizon colour, darkening towards the ground
  float3 col = tex_level_rep(vs, uv, 0.0).rgb * (1.0 - 0.65 * smoothstep(0.0, 0.2, -d.y));
  float horizon = smoothstep(-0.01, 0.02, d.y);
  float sb = S(kSky + 5u).w;
  if (sb > 0.0 && discs > 0.0) col += skyNight(d) * (sb * horizon * discs);
  float3 m = S(kSky + 2u).xyz;
  float mc = S(kSky + 2u).w, dm = dot(d, m);
  if (dm > mc && discs > 0.0) {  // the moon: a sphere lit by the sun, with a little earthshine
    float sr2 = 1.0 - mc * mc;
    float3 t = d - m * dm;
    float x2 = clamp(dot(t, t) / sr2, 0.0, 1.0);
    float3 n = t * rsqrt(sr2) - m * sqrt(1.0 - x2);
    col = lerp(col, col * 0.2 + S(kSky + 3u).rgb * (0.02 + max(dot(n, S(kSky).xyz), 0.0)) * horizon, discs);
  }
  float3 s = S(kSky).xyz;
  float sc = S(kSky).w, ds = dot(d, s);
  if (ds > sc && discs > 0.0) {  // the sun disc, darker at the limb
    float x2 = clamp((1.0 - ds * ds) / (1.0 - sc * sc), 0.0, 1.0);
    col += S(kSky + 1u).rgb * (1.0 - 0.6 * (1.0 - sqrt(1.0 - x2))) * (horizon * discs);
  }
  return col;
}
// ---- clouds (sky/clouds.h; SkyFrame [8..13]) ----------------------------------------------------------------------------------------
float4 cloudNoise(float2 xz, float lod) {
  return tex_level_rep(asuint(S(kSky + 8u).w), (xz + S(kSky + 10u).xy) * S(kSky + 9u).z, lod);
}
float cloudShapeN(float4 n) {
  float cov = S(kSky + 8u).y;
  return clamp((n.r - (1.0 - cov)) / max(cov, 0.05), 0.0, 1.0);
}
// The deck follows the Earth's curve, so it reaches the horizon instead of ending at a cut-off distance. Altitude above the ground under
// the camera: y + r^2 / 2R (r the horizontal distance from the camera; exact enough out to hundreds of km, and well within float precision).
static const float kEarthR = 6360000.0;
float cloudAlt(float3 p) { float2 r = p.xz - S(kCamera).xz; return p.y + dot(r, r) * (0.5 / kEarthR); }
// Distances along the ray from ro (the camera) where the altitude is H: roots of k t^2 + d.y t + (ro.y - H) = 0, k = |d.xz|^2 / 2R; the
// smaller in .x, the larger in .y; (-1, -1) none.
float2 cloudShellRoots(float3 ro, float3 d, float H) {
  float k = dot(d.xz, d.xz) * (0.5 / kEarthR), c = ro.y - H;
  if (k < 1e-12) { float t = abs(d.y) > 1e-6 ? -c / d.y : -1.0; return float2(t, t); }
  float disc = d.y * d.y - 4.0 * k * c;
  if (disc < 0.0) return ((float2)(-1.0));
  float q = sqrt(disc);
  return float2((-d.y - q) / (2.0 * k), (-d.y + q) / (2.0 * k));
}
// Where the ray meets the ground (altitude 0), or a huge distance if it does not: the curved deck goes on below the horizon, the ground hides it.
float cloudGround(float3 ro, float3 d) { float2 g = cloudShellRoots(ro, d, 0.0); return ro.y > 0.0 && g.x > 0.0 ? g.x : 1e30; }
// The part of the ray inside the deck between altitudes lo and hi (the first such span, before the ground), t0 < t1, or t1 <= t0 for none.
float2 cloudShellSpan(float3 ro, float3 d, float lo, float hi) {
  float2 a = cloudShellRoots(ro, d, lo), b = cloudShellRoots(ro, d, hi), r;
  if (ro.y < lo) r = float2(max(a.y, 0.0), b.y);                         // below: up through the base, out through the top
  else if (ro.y < hi) r = float2(0.0, a.x > 0.0 ? min(a.x, b.y) : b.y);  // inside: out through the top, or down through the base
  else if (b.x <= 0.0) r = float2(0.0, -1.0);                            // above, looking past it
  else r = float2(b.x, a.x > 0.0 ? a.x : b.y);                           // above: in through the top, out through the base or the top
  r.y = min(r.y, cloudGround(ro, d));
  return r;
}
// Cloud types (sky/clouds.cpp cloud_type_params): top_min, top_shape, billow, anvil, blended by [12].w (0 stratus .. 3 cumulonimbus).
float4 cloudType() {
  float t = clamp(S(kSky + 12u).w, 0.0, 3.0);
  const float4 r0 = float4(0.12, 0.10, 0.25, 0.0), r1 = float4(0.20, 0.30, 0.55, 0.0), r2 = float4(0.0, 1.0, 0.80, 0.0), r3 = float4(0.35, 0.65, 0.60, 1.0);
  return t < 1.0 ? lerp(r0, r1, t) : t < 2.0 ? lerp(r1, r2, t - 1.0) : lerp(r2, r3, t - 2.0);
}
// How much of the deck's thickness the cloud fills over a point of shape `sh` (sky/clouds.cpp cloud_column).
float cloudColumn(float sh) {
  if (sh <= 0.0) return 0.0;
  float4 tp = cloudType();
  float x = min(sh / 0.25, 1.0);
  return min(tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh, 1.0);
}
// The tileable 3D noise (sky/clouds.h cloud_detail_noise): 32^3 in an 8 x 4 atlas of 34^2 slices whose borders wrap. p in periods.
bool cloud3DOn() { return asuint(S(kSky + 11u).w) != 0xFFFFFFFFu; }
float4 cloud3D(float3 p) {
  uint slot = asuint(S(kSky + 11u).w);
  float3 q = frac(p) * 32.0;
  float zf = q.z - 0.5, z0 = floor(zf), fz = zf - z0;
  int s0 = int(z0) & 31, s1 = (int(z0) + 1) & 31;
  const float2 inv = float2(1.0 / 272.0, 1.0 / 136.0);
  float2 a = (float2(float(s0 % 8), float(s0 / 8)) * 34.0 + 1.0 + q.xy) * inv;
  float2 b = (float2(float(s1 % 8), float(s1 / 8)) * 34.0 + 1.0 + q.xy) * inv;
  return lerp(tex_level(slot, a, 0.0), tex_level(slot, b, 0.0), fz);
}
// Extinction per metre inside the deck. The type sets the top over each point (top_min + top_shape * shape); under it the cloud is dense, and
// within a quarter of the deck of its surface the 3D noise carves billows and frays the edges (`full`: the view march; the light march reads
// the shape alone). Storm clouds spread out under the top (the anvil, from a blurred read of the shape). The 3D noise fades out with `lod`
// (it has no mips): far clouds keep their shape and lose the small billows.
float cloudSigma(float3 p, float lod, bool full) {
  float base = S(kSky + 9u).x, thick = S(kSky + 9u).y;
  float h = (cloudAlt(p) - base) / thick;
  if (h <= 0.0 || h >= 1.0) return 0.0;
  float4 tp = cloudType();
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  float x = min(sh / 0.25, 1.0);   // the type's minimum height grows in over the edge (no walls)
  float d = sh > 0.0 ? (tp.x * x * x * (3.0 - 2.0 * x) + tp.y * sh - h) * 4.0 : -1.0;
  float an = tp.w * smoothstep(0.6, 0.85, h) * (1.0 - smoothstep(0.92, 1.0, h));
  if (an > 0.0) d = max(d, an * smoothstep(0.0, 0.3, cloudShapeN(cloudNoise(p.xz, lod + 2.5))) * 1.5);
  if (d <= 0.0) return 0.0;
  d *= smoothstep(0.0, 0.08, h);
  if (full && cloud3DOn()) {
    float3 q = float3(p.x + S(kSky + 10u).x, p.y, p.z + S(kSky + 10u).y) * (S(kSky + 9u).z * 12.0);
    float fb = (1.0 - smoothstep(1.5, 3.0, lod)) * tp.z;
    if (fb > 0.0 && d < 1.6) d -= (1.0 - cloud3D(q).r) * fb * 1.5;   // billows: carve the surface
    d = clamp(d, 0.0, 1.0);
    float det = S(kSky + 10u).z * (1.0 - smoothstep(0.5, 2.0, lod));
    if (d > 0.0 && d < 1.0 && det > 0.0) {   // fine detail frays the thin edges
      float4 e = cloud3D(q * 4.3 + float3(0.0, -0.4 * h, 0.0));
      d = clamp(d - det * 0.45 * (0.6 * e.g + 0.4 * e.b) * (1.0 - d), 0.0, 1.0);
    }
  }
  return clamp(d, 0.0, 1.0) * S(kSky + 8u).z;
}
float hgPhase(float c, float g) { float g2 = g * g; return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5)); }
// A strong forward lobe (the silver lining round a cloud in front of the sun), a broad one and a little back-scatter. k < 1 widens the
// lobes for the higher orders of scattering, which spread the light out.
float cloudPhase(float c, float k) { return 0.4 * hgPhase(c, 0.85 * k) + 0.3 * hgPhase(c, 0.35 * k) + 0.3 * hgPhase(c, -0.25 * k); }
float3 cloudPhases(float c) { return float3(cloudPhase(c, 1.0), cloudPhase(c, 0.5), 0.08); }   // the third order: about isotropic (1 / 4 pi)
// Light scattered towards the eye per unit of extinction, at a point with `od` of cloud towards the light, at height h (0 base .. 1 top), of
// local density dn (0..1 of the full density), seen at cos `cv` from the light:
// - the direct light in three orders of scattering (each weaker, through less of the optical depth, with a wider phase: the light that
//   wanders through a cloud lights its inside and its shaded side);
// - powder: the sunlit skin of a dense cloud is darker than just inside it, where scattered light has built up (not seen against the light);
// - the sky's light from above, dimmer towards the base and inside dense cloud, and a little light bounced up from the ground below.
float3 cloudLight(float od, float h, float dn, float3 ph, float cv) {
  float direct = ph.x * exp(-od) + 0.5 * ph.y * exp(-0.5 * od) + ph.z * exp(-0.25 * od);
  float pw = 1.0 - exp(-1.5 * od - 6.0 * dn);
  direct *= lerp(1.0, 0.7 + 0.3 * pw, 1.0 - smoothstep(-0.3, 0.7, cv));
  float3 Lc = S(kSky + 12u).rgb;
  float3 amb = S(kSky + 11u).rgb * (lerp(0.45, 1.0, pow(clamp(h, 0.0, 1.0), 0.7)) * (1.0 - 0.2 * dn));
  float3 bounce = Lc * (0.02 * max(S(kSky + 13u).y, 0.0) * (1.0 - 0.6 * S(kSky + 8u).y) * (1.0 - h) * (1.0 - h));   // the ground under a deck is in shade
  return Lc * direct + amb + bounce;
}
// Steps along the view ray and towards the light by quality ([10].w: 0 low .. 3 epic).
int cloudSteps() { int q = int(S(kSky + 10u).w + 0.5); return q <= 0 ? 32 : q == 1 ? 48 : q == 2 ? 64 : 128; }
int cloudLightSteps() { int q = int(S(kSky + 10u).w + 0.5); return q <= 0 ? 2 : q == 1 ? 3 : q == 2 ? 3 : 5; }
// Interleaved gradient noise: a per-pixel offset whose neighbours differ evenly (far less visible than white noise).
float cloudIGN(float2 px) { return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715)))); }
// The start offset of a pixel's ray: interleaved gradient noise, moved on by the golden ratio every frame when something averages frames
// (TAA, or the clouds' own temporal filter), so the remaining pattern turns into noise that averages away instead of standing still.
float cloudJitter(float2 px) {
  float j = cloudIGN(px);
  return (PCU(pc, 2) & 1u) != 0u ? frac(j + 0.618034 * float(PCU(pc, 1) & 1023u)) : j;
}
// Mip level whose texels are about `len` metres (the pattern is 128 texels per tile).
float cloudLod(float len) { return clamp(log2(max(len * S(kSky + 9u).z * 128.0, 1.0)), 0.0, 5.0); }
// Where the view ray crosses the middle of the deck: the deck's coarse shape there (0 none), for hiding stars, moon and sun smoothly.
float cloudCoarse(float3 ro, float3 d) {
  float2 r = cloudShellRoots(ro, d, S(kSky + 9u).x + 0.5 * S(kSky + 9u).y);
  float t = ro.y < S(kSky + 9u).x + 0.5 * S(kSky + 9u).y ? r.y : r.x;
  if (t <= 0.0 || t > 400000.0 || t > cloudGround(ro, d)) return 0.0;
  return cloudShapeN(cloudNoise((ro + d * t).xz, max(cloudLod(t * 0.004), 2.5)));
}
// Both return rgb = light the clouds send towards the eye, a = transmittance of what is behind them (T, the same), and in `tm` the
// distance to the cloud (transmittance-weighted), where skyWithClouds puts the air in front of it.
// The cheap layer: one plane through the middle of the clouds, read a few times. The type's column gives the cloud's depth there (how
// much it hides); the detail channels fray the thin edges and make the light lumpy (cauliflower tops) instead of flat; two reads towards the
// light along its path up through the cloud shade the side away from it and the thick middle, so a cloud has a bright rim on the lit side
// and a darker base, lit like the volume (cloudLight).
float4 cloudLayer(float3 ro, float3 d, out float T, out float tm) {
  T = 1.0;
  tm = 0.0;
  float base = S(kSky + 9u).x, thick = S(kSky + 9u).y;
  float4 tp = cloudType();
  float hm = 0.5 * min(tp.x + tp.y, 1.0);
  float2 rr = cloudShellRoots(ro, d, base + hm * thick);
  float t = ro.y < base + hm * thick ? rr.y : rr.x;
  if (t <= 0.0 || t > 400000.0 || t > cloudGround(ro, d)) return float4(0.0, 0.0, 0.0, 1.0);
  tm = t;
  float3 p = ro + d * t;
  float lod = max(clamp(log2(t / 4000.0 + 1.0), 0.0, 4.0), cloudLod(t * 0.002 / max(abs(d.y), 0.05)));
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  if (sh <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);
  float det = S(kSky + 10u).z * (1.0 - smoothstep(1.0, 3.5, lod));
  float lump = 0.5;
  if (det > 0.0) {
    float4 e = cloudNoise(p.xz * 5.3 + float2(0.37, 0.71) * thick, lod);
    lump = 0.6 * e.b + 0.4 * e.a;
    sh = clamp(sh - det * 0.6 * lump * (1.0 - sh), 0.0, 1.0);
    if (sh <= 0.0) return float4(0.0, 0.0, 0.0, 1.0);
  }
  float sg = S(kSky + 8u).z, col = cloudColumn(sh);
  float3 L = S(kSky + 13u).xyz;
  // the light's path from the plane up and out of the cloud, sideways: read the shape a third and all the way along it
  float2 run = L.xz / max(L.y, 0.15) * (max(tp.x + tp.y - hm, 0.1) * thick);
  float l1 = cloudColumn(cloudShapeN(cloudNoise(p.xz + run * 0.35, lod + 0.5)));
  float l2 = cloudColumn(cloudShapeN(cloudNoise(p.xz + run, lod + 1.0)));
  // looking up, the base shows: lit through the whole column; low over the horizon, the sides: lit along the path towards the light
  float up = smoothstep(0.08, 0.5, abs(d.y));
  float od = lerp(0.6 * l1 + 0.4 * l2 + 0.2 * col, col, up) * sg * thick * 0.25 * (0.6 + 0.8 * det * lump);
  float cv = dot(d, L);
  float h = d.y > 0.0 ? lerp(0.5, 0.1 + 0.4 * (1.0 - col), up) : 0.85;
  float3 c = cloudLight(od, h, min(col * 1.5, 1.0), cloudPhases(cv), cv);
  T = exp(-col * sg * thick * 0.5 / max(abs(d.y), 0.08));
  return float4(c * (1.0 - T), T);
}
float4 cloudVolume(float3 ro, float3 d, out float T, out float tm) {
  T = 1.0;
  tm = 0.0;
  float base = S(kSky + 9u).x, thick = S(kSky + 9u).y;
  float2 sp = cloudShellSpan(ro, d, base, base + thick);
  float t0 = sp.x, t1 = min(sp.y, min(t0 + 120000.0, 400000.0));   // towards the horizon the path through the deck is long: march its first 120 km
  if (t1 <= t0) return float4(0.0, 0.0, 0.0, 1.0);
  // Steps grow with distance (t = t0 + len u^2): short near the camera, where detail shows, long far away, where the noise is read at a coarser
  // mip that matches the step (so a long step averages the cloud instead of landing in or out of it).
  int N = cloudSteps(), NL = cloudLightSteps();
  float len = t1 - t0, j = cloudJitter(fragCoord.xy);
  float3 L = S(kSky + 13u).xyz;
  float cv = dot(d, L), ls = thick * 0.4 / (exp2(float(NL)) - 1.0);   // first light step; each next one twice as long
  float3 ph = cloudPhases(cv);
  float isg = 1.0 / max(S(kSky + 8u).z, 1e-6);
  float3 acc = ((float3)(0.0));
  float wt = 0.0, wsum = 0.0;
  for (int i = 0; i < N && T > 0.01; ++i) {
    float u = (float(i) + j) / float(N);
    float t = t0 + len * u * u, dt = len * 2.0 * u / float(N) + len / float(N * N);
    float3 p = ro + d * t;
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
  return float4(acc, T);
}
// The clouds towards d: rgb the light they send to the eye with the air in front of them, a their transmittance. The air: the aerial
// perspective table to its range, then beyond it the clouds sink into the sky's own colour (which is the light of the whole path through
// the air), so a deck reaching the horizon fades into the haze there.
static float cloudDist = 0.0;   // cloudTerm's distance to the clouds, for the cloud pass's reprojection
float4 cloudTerm(float3 ro, float3 d) {
  float T, tm;
  float4 c = S(kSky + 8u).x < 1.5 ? cloudLayer(ro, d, T, tm) : cloudVolume(ro, d, T, tm);
  cloudDist = tm;
  if (T >= 1.0) return float4(0.0, 0.0, 0.0, 1.0);
  float4 ap = aerialAlong(d, tm);
  float3 cl = c.rgb * ap.a + ap.rgb * (1.0 - T);
  float range = S(kSky + 4u).w / max(S(kSky + 4u).z, 1e-9);   // the table's range in world metres
  float far = 1.0 - exp(-max(tm - range, 0.0) / (2.0 * range));
  return float4(lerp(cl, skyBackground(d, 0.0) * (1.0 - T), far), T);
}
// The sky with its clouds (marched here, or read from the cloud pass's image at uv): the stars, moon and sun are hidden by the clouds'
// transmittance and by the deck's coarse shape (smooth, so a noisy edge never lets a star through), then the cloud light is added.
float3 skyWithClouds(float3 d, float2 uv) {
  float m = S(kSky + 8u).x;
  if (m < 0.5) return skyBackground(d, 1.0);
  float3 ro = S(kCamera).xyz;
  uint ct = PCU(pc, 0);
  float4 c = ct != 0xFFFFFFFFu ? tex_level(ct, uv, 0.0) : cloudTerm(ro, d);
  float T = clamp(c.a, 0.0, 1.0);
  float discs = T * T * (1.0 - smoothstep(0.0, 0.35, cloudCoarse(ro, d)));
  return skyBackground(d, discs) * T + c.rgb;
}
// The cloud image is drawn by a fullscreen pass. Vulkan draws it in a positive-height viewport, so its rows run along clip y; D3D12's clip
// space has y up, so they run against it. kImgY maps clip-space xy to the image's uv either way.
#if IGNIS_DXIL
static const float2 kImgY = float2(1.0, -1.0);
#else
static const float2 kImgY = float2(1.0, 1.0);
#endif
#ifdef CLOUD_PASS
// The cloud pass: the clouds alone into their own image (full, half or quarter size), then the sky pass reads it. With a history it is a
// temporal filter: each frame's rays start at another offset and sit at another point inside the pixel, and the result is blended with
// last frame's, found where the cloud was (by the transmittance-weighted distance; along the direction when there is none).
float4 main(float4 iFrag : SV_Position, IG_LOC(0) float2 iNdc : TEXCOORD0) : SV_Target {
  vNdc = iNdc;
  fragCoord = iFrag;
  float2 size = float2(float(PCU(pc, 4)), float(PCU(pc, 5)));
  float2 ndc = vNdc;
  if ((PCU(pc, 2) & 2u) != 0u) ndc += (frac(float2(0.7548777, 0.5698403) * float(PCU(pc, 1) & 1023u) + 0.5) - 0.5) * 2.0 * kImgY / size;   // R2 sequence
  float4 w = mulc(S(20), S(21), S(22), S(23), float4(ndc, 1.0, 1.0));
  float3 ro = S(kCamera).xyz;
  float3 d = normalize(w.xyz / w.w - ro);
  float4 cur = skyOn() && S(kSky + 8u).x >= 0.5 ? cloudTerm(ro, d) : float4(0.0, 0.0, 0.0, 1.0);
  uint hs = PCU(pc, 3);
  if (hs != 0xFFFFFFFFu && all(cur == cur)) {
    float4 p0 = asfloat(pc.w[2]), p1 = asfloat(pc.w[3]), p2 = asfloat(pc.w[4]), p3 = asfloat(pc.w[5]);   // columns
    // where the clouds were: the distance to them, kept in the history's alpha would cost a channel, so take this frame's (they move slowly)
    float tm = cur.a < 0.999 ? cloudDist : 0.0;
    float4 hp = tm > 0.0 ? mulc(p0, p1, p2, p3, float4(ro + d * tm, 1.0)) : mulc(p0, p1, p2, p3, float4(d, 0.0));
    if (hp.w > 1e-6) {
      float2 uv = hp.xy / hp.w * kImgY * 0.5 + 0.5;
      if (all(uv >= 0.0) && all(uv <= 1.0)) {
        float4 h = tex_level(hs, uv, 0.0);
        if (all(h == h)) cur = lerp(h, cur, 0.1);
      }
    }
  }
  return cur;
}
#else
float4 main(float4 iFrag : SV_Position, IG_LOC(0) float2 iNdc : TEXCOORD0) : SV_Target {
  vNdc = iNdc;
  fragCoord = iFrag;
  float4 w = mulc(S(20), S(21), S(22), S(23), float4(vNdc, 1.0, 1.0));
  float3 d = normalize(w.xyz / w.w - S(4).xyz);
  uint4 ep = asuint(S(12));
  float3 col;
  if (skyOn()) {
    col = skyWithClouds(d, vNdc * kImgY * 0.5 + 0.5);
  } else if ((ep.w & 1u) != 0u) {
    float rot = S(12).z, c = cos(rot), s = sin(rot);
    float3 r = float3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
    float2 uv = float2(atan2(r.x, -r.z) / (2.0 * PI) + 0.5, acos(clamp(r.y, -1.0, 1.0)) / PI);
    col = tex_level_rep(ep.x, uv, 0.0).rgb * S(5).w;
  } else {
    float t = clamp(d.y, -1.0, 1.0);
    col = t >= 0.0 ? lerp(S(7).rgb, S(6).rgb, sqrt(t)) : lerp(S(7).rgb, S(8).rgb, sqrt(-t));
  }
  return float4(col, 1.0);
}
#endif
