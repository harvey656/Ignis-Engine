#version 450
// Forward mesh pass, vertex stage. Per-draw data arrives as the 96-byte DrawConstants block (render/scene_view.h); the
// per-frame scene block (view-projection, lights, materials) is the storage buffer at set 1.
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  float model[12];
  float nm[9];
  uint material;
  uint tile;
  uint pad;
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
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vUV;
void main() {
#ifdef SKINNED
  vec3 sn;
  vec3 world = skin(floatBitsToUint(S[148].w) + pc.tile, aPos, aNormal, sn);
  vWorld = world;
  vNormal = sn;
  vUV = aUV;
  gl_Position = mat4(S[0], S[1], S[2], S[3]) * vec4(world, 1.0);
#else
  mat3 m = mat3(pc.model[0], pc.model[1], pc.model[2], pc.model[3], pc.model[4], pc.model[5], pc.model[6], pc.model[7], pc.model[8]);
  vec3 world = windSway(m * aPos + vec3(pc.model[9], pc.model[10], pc.model[11]), aUV, pc.material);
  mat3 n = mat3(pc.nm[0], pc.nm[1], pc.nm[2], pc.nm[3], pc.nm[4], pc.nm[5], pc.nm[6], pc.nm[7], pc.nm[8]);
  vWorld = world;
  vNormal = n * aNormal;
  vUV = aUV;
  gl_Position = mat4(S[0], S[1], S[2], S[3]) * vec4(world, 1.0);
#endif
}
