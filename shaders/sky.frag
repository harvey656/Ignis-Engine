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
void main() {
  mat4 inv = mat4(S[20], S[21], S[22], S[23]);
  vec4 w = inv * vec4(vNdc, 1.0, 1.0);
  vec3 d = normalize(w.xyz / w.w - S[4].xyz);
  uvec4 ep = floatBitsToUint(S[12]);
  vec3 col;
  if (skyOn()) {
    col = skyBackground(d);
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
