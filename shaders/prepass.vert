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
  vec3 world = xform(pc.model, aPos);
  vec3 prevWorld = xform(pc.prev, aPos);
#endif
  vUV = aUV;
  vCur = mat4(S[149], S[150], S[151], S[152]) * vec4(world, 1.0);
  vPrev = mat4(S[153], S[154], S[155], S[156]) * vec4(prevWorld, 1.0);
  gl_Position = mat4(S[0], S[1], S[2], S[3]) * vec4(world, 1.0);
}
