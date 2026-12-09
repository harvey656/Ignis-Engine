#version 450
// Depth pre-pass, vertex stage: positions for the jittered depth, plus this frame's and last frame's *unjittered* clip positions
// so the fragment stage can write a per-pixel motion vector. Constants: PrepassConstants (render/scene_view.h).
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  float model[12];
  float prev[12];
  uint material;
  uint skin;
} pc;
#ifdef SKINNED
// Linear-blend skinning: the palette (scene block, 3 float4 per joint = rows of the 3x4 matrix jointWorld * inverseBind) starts at
// float4 `base`. Returns the world position; `n` receives the blended normal (rotation part only).
layout(location = 3) in uvec4 aJoints;
layout(location = 4) in vec4 aWeights;
vec3 skin(uint base, vec3 p, vec3 normal, out vec3 n) {
  vec4 ph = vec4(p, 1.0);
  vec3 w = vec3(0.0);
  n = vec3(0.0);
  for (int i = 0; i < 4; ++i) {
    uint j = base + aJoints[i] * 3u;
    float wt = aWeights[i];
    w += wt * vec3(dot(S[j], ph), dot(S[j + 1u], ph), dot(S[j + 2u], ph));
    n += wt * vec3(dot(S[j].xyz, normal), dot(S[j + 1u].xyz, normal), dot(S[j + 2u].xyz, normal));
  }
  return w;
}
#endif
#define kWindBase 157u
#define kMat0 161u
// Vertex sway in the global wind (see WindFrame in render/scene_view.h; mirrored in the D3D12 HLSL and terrain::wind_at): uv.y = stiffness,
// uv.x inside its 8-texel palette block = per-instance phase. Only materials with the wind flag and wind_strength > 0 move.
vec3 windSway(vec3 world, vec2 uv, uint material) {
  uint mb = kMat0 + material * 6u;
  float k = S[mb + 5u].z;
  if ((floatBitsToUint(S[mb + 4u]).y & 64u) == 0u || k <= 0.0) return world;
  vec4 w0 = S[kWindBase], w1 = S[kWindBase + 1u], w2 = S[kWindBase + 2u];
  float t = w1.w;
  float stiff = clamp((uv.y * 8.0 - 0.5) / 7.0, 0.0, 1.0);
  float phase = clamp((fract(uv.x * 8.0) * 8.0 - 1.0) / 6.0, 0.0, 1.0);
  vec4 w3 = S[kWindBase + 3u];
  vec2 d = w0.xy;
  float s = w0.w;
  float g = 0.5 + 0.5 * sin(dot(d, world.xz) * w1.z - t * w1.y);
  g *= g;
  float tm = 1.0;
  uint mnx = floatBitsToUint(w2.z), mnz = floatBitsToUint(w2.w);
  if (mnx != 0u && mnz != 0u) {  // shelter map: the flow around the terrain (per unit free stream) replaces the free-stream direction
    uint mbase = floatBitsToUint(w3.w);
    vec2 q = clamp((world.xz - w3.xy) / w3.z - 0.5, vec2(0.0), vec2(float(mnx - 1u), float(mnz - 1u)));
    uvec2 i0 = uvec2(floor(q));
    vec2 fr = q - vec2(i0);
    uvec2 i1 = min(i0 + 1u, uvec2(mnx - 1u, mnz - 1u));
    uint a = i0.y * mnx + i0.x, b = i0.y * mnx + i1.x, c = i1.y * mnx + i0.x, e = i1.y * mnx + i1.x;
    vec4 va = S[mbase + (a >> 1u)], vb = S[mbase + (b >> 1u)], vc = S[mbase + (c >> 1u)], ve = S[mbase + (e >> 1u)];
    vec2 ma = (a & 1u) == 0u ? va.xy : va.zw, mb2 = (b & 1u) == 0u ? vb.xy : vb.zw, mc = (c & 1u) == 0u ? vc.xy : vc.zw, me = (e & 1u) == 0u ? ve.xy : ve.zw;
    d = mix(mix(ma, mb2, fr.x), mix(mc, me, fr.x), fr.y);
    tm = length(d);
  }
  vec2 w = d * s * (1.0 + w1.x * (g * 2.0 - 1.0));
  vec2 tp = world.xz * w2.y;
  float ph = phase * 6.2831853;
  w += vec2(sin(tp.x * 1.7 + t * 1.9 + ph + sin(tp.y)), sin(tp.y * 1.3 - t * 1.4 + ph + sin(tp.x * 0.8))) * w2.x * s * tm;
  float f = stiff * stiff * k;
  return world + vec3(w.x * f, -0.2 * length(w) * f, w.y * f);
}
layout(location = 2) out vec2 vUV;
layout(location = 3) out vec4 vCur;
layout(location = 4) out vec4 vPrev;
vec3 xform(float m[12], vec3 p) {
  return mat3(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8]) * p + vec3(m[9], m[10], m[11]);
}
void main() {
#ifdef SKINNED
  vec3 sn;
  vec3 world = skin(floatBitsToUint(S[148].w) + pc.skin, aPos, aNormal, sn);
  vec3 prevWorld = skin(floatBitsToUint(S[148].x) + pc.skin, aPos, aNormal, sn);
#else
  vec3 world = windSway(xform(pc.model, aPos), aUV, pc.material);
  vec3 prevWorld = windSway(xform(pc.prev, aPos), aUV, pc.material);
#endif
  vUV = aUV;
  vCur = mat4(S[149], S[150], S[151], S[152]) * vec4(world, 1.0);
  vPrev = mat4(S[153], S[154], S[155], S[156]) * vec4(prevWorld, 1.0);
  gl_Position = mat4(S[0], S[1], S[2], S[3]) * vec4(world, 1.0);
}
