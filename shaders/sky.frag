#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Background fragment stage: HDR environment map (when set) or the procedural sky gradient, from the scene block.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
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
vec3 skyStars(vec3 e) {
  vec3 q = e * 180.0, c = floor(q);
  if (skyHash(c) > 0.03) return vec3(0.0);
  vec3 o = vec3(skyHash(c + 17.1), skyHash(c + 41.7), skyHash(c + 73.3)) * 0.6 + 0.2;
  vec3 p = normalize(c + o);
  vec3 dv = e - p;
  float b = exp(-dot(dv, dv) / (0.0011 * 0.0011));
  float mag = pow(skyHash(c + 5.3), 10.0) * 30.0 + 0.3;
  vec3 tint = mix(vec3(1.0, 0.82, 0.62), vec3(0.72, 0.82, 1.0), skyHash(c + 9.9));
  return tint * (b * mag * 0.01);
}
vec3 skyBackground(vec3 d) {
  uint vs = floatBitsToUint(S[kSky + 4u].x);
  vec2 uv = skyUV(d);
  uv.y = clamp(uv.y, 0.5 + 0.5 / 108.0, 1.0 - 0.5 / 108.0);  // below the horizon: the horizon colour, darkening towards the ground
  vec3 col = textureLod(textures[nonuniformEXT(vs)], uv, 0.0).rgb * (1.0 - 0.65 * smoothstep(0.0, 0.2, -d.y));
  float horizon = smoothstep(-0.01, 0.02, d.y);
  float sb = S[kSky + 5u].w;
  if (sb > 0.0) col += skyStars(vec3(dot(S[kSky + 5u].xyz, d), dot(S[kSky + 6u].xyz, d), dot(S[kSky + 7u].xyz, d))) * (sb * horizon);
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
// ---- clouds (sky/clouds.h; SkyFrame [8..13]) ----------------------------------------------------------------------------------------
vec4 cloudNoise(vec2 xz, float lod) {
  return textureLod(textures[nonuniformEXT(floatBitsToUint(S[kSky + 8u].w))], (xz + S[kSky + 10u].xy) * S[kSky + 9u].z, lod);
}
float cloudShapeN(vec4 n) {
  float cov = S[kSky + 8u].y;
  return clamp((n.r - (1.0 - cov)) / max(cov, 0.05), 0.0, 1.0);
}
// Extinction per metre inside the deck: rises from the base to `shape` of the thickness, edges eroded by the detail channels.
float cloudSigma(vec3 p, float lod) {
  float base = S[kSky + 9u].x, thick = S[kSky + 9u].y;
  float h = (p.y - base) / thick;
  if (h <= 0.0 || h >= 1.0) return 0.0;
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  if (sh <= 0.0) return 0.0;
  float d = clamp((sh - h) * 4.0, 0.0, 1.0) * smoothstep(0.0, 0.08, h);   // the top follows the shape: domes
  float det = S[kSky + 10u].z;
  if (d > 0.0 && det > 0.0) {
    vec4 e = cloudNoise(p.xz * 4.7 + vec2(0.7, 0.4) * (h * thick * 4.7), lod);
    d = clamp(d - det * 0.45 * (0.6 * e.b + 0.4 * e.a) * (1.0 - d), 0.0, 1.0);
  }
  return d * S[kSky + 8u].z;
}
float hgPhase(float c, float g) { float g2 = g * g; return (1.0 - g2) / (4.0 * PI * pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5)); }
float cloudPhase(float c) { return mix(hgPhase(c, 0.6), hgPhase(c, -0.25), 0.3); }
// Light scattered towards the eye per unit of extinction: the light through `od` of cloud (single scattering plus a soft multiple-scattering
// term) and the sky's light, less near the base.
vec3 cloudLight(float od, float h, float ph) {
  return S[kSky + 12u].rgb * (ph * exp(-od) + 0.08 * exp(-0.25 * od)) + S[kSky + 11u].rgb * (0.5 + 0.5 * h);
}
// Both return rgb = light added, a = transmittance of what is behind.
vec4 cloudLayer(vec3 ro, vec3 d) {
  float thick = S[kSky + 9u].y;
  if (abs(d.y) < 1e-4) return vec4(0.0, 0.0, 0.0, 1.0);
  float t = (S[kSky + 9u].x + 0.5 * thick - ro.y) / d.y;
  if (t <= 0.0 || t > 60000.0) return vec4(0.0, 0.0, 0.0, 1.0);
  vec3 p = ro + d * t;
  float lod = clamp(log2(t / 4000.0 + 1.0), 0.0, 4.0);
  float sh = cloudShapeN(cloudNoise(p.xz, lod));
  if (sh <= 0.0) return vec4(0.0, 0.0, 0.0, 1.0);
  float sg = S[kSky + 8u].z;
  vec3 L = S[kSky + 13u].xyz;
  float shl = cloudShapeN(cloudNoise(p.xz + L.xz * (thick * 0.6), lod + 1.0));   // towards the light: self-shadowing
  vec3 c = cloudLight(shl * sg * thick * 0.35, 0.6, cloudPhase(dot(d, L)));
  float tr = exp(-sh * sg * thick * 0.5 / max(abs(d.y), 0.08));
  float fade = exp(-t / 30000.0);   // far clouds sink into the haze
  return vec4(c * (1.0 - tr) * fade, mix(1.0, tr, fade));
}
vec4 cloudVolume(vec3 ro, vec3 d) {
  float base = S[kSky + 9u].x, thick = S[kSky + 9u].y;
  if (abs(d.y) < 1e-4) return vec4(0.0, 0.0, 0.0, 1.0);
  float ta = (base - ro.y) / d.y, tb = (base + thick - ro.y) / d.y;
  float t0 = max(min(ta, tb), 0.0), t1 = min(max(ta, tb), 60000.0);
  if (t1 <= t0) return vec4(0.0, 0.0, 0.0, 1.0);
  const int N = 40;
  float dt = (t1 - t0) / float(N);
  float t = t0 + dt * skyHash(vec3(gl_FragCoord.xy, 7.0));
  vec3 L = S[kSky + 13u].xyz;
  float ph = cloudPhase(dot(d, L)), lod = clamp(log2(t0 / 4000.0 + 1.0), 0.0, 4.0), ls = thick * 0.12;
  vec3 acc = vec3(0.0);
  float T = 1.0;
  for (int i = 0; i < N && T > 0.01; ++i) {
    vec3 p = ro + d * t;
    t += dt;
    float sg = cloudSigma(p, lod);
    if (sg <= 0.0) continue;
    float od = 0.0;
    for (int j = 0; j < 3; ++j) od += cloudSigma(p + L * (ls * (float(j) + 0.5)), lod + 1.0) * ls;
    float tr = exp(-sg * dt);
    acc += T * cloudLight(od, (p.y - base) / thick, ph) * (1.0 - tr);
    T *= tr;
  }
  float fade = exp(-t0 / 30000.0);
  return vec4(acc * fade, mix(1.0, T, fade));
}
vec3 skyClouds(vec3 col, vec3 d) {
  float m = S[kSky + 8u].x;
  if (m < 0.5) return col;
  vec4 c = m < 1.5 ? cloudLayer(S[kCamera].xyz, d) : cloudVolume(S[kCamera].xyz, d);
  return col * c.a + c.rgb;
}
void main() {
  mat4 inv = mat4(S[20], S[21], S[22], S[23]);
  vec4 w = inv * vec4(vNdc, 1.0, 1.0);
  vec3 d = normalize(w.xyz / w.w - S[4].xyz);
  uvec4 ep = floatBitsToUint(S[12]);
  vec3 col;
  if (skyOn()) {
    col = skyClouds(skyBackground(d), d);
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
