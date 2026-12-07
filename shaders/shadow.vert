#version 450
// Directional shadow pass: same vertex layout and constants as the forward pass, projected with the light matrix.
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
layout(location = 0) out vec2 vUV;
void main() {
#ifdef SKINNED
  vec3 sn;
  vec3 world = skin(floatBitsToUint(S[148].w) + pc.pad, aPos, aNormal, sn);  // pad (DrawConstants.aux) carries the palette offset here
#else
  mat3 m = mat3(pc.model[0], pc.model[1], pc.model[2], pc.model[3], pc.model[4], pc.model[5], pc.model[6], pc.model[7], pc.model[8]);
  vec3 world = m * aPos + vec3(pc.model[9], pc.model[10], pc.model[11]);
#endif
  vUV = aUV;
  uint b = 24u + pc.tile * 4u;
  gl_Position = mat4(S[b], S[b + 1u], S[b + 2u], S[b + 3u]) * vec4(world, 1.0);
}
