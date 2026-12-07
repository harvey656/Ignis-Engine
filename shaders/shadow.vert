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
layout(location = 0) out vec2 vUV;
void main() {
  mat3 m = mat3(pc.model[0], pc.model[1], pc.model[2], pc.model[3], pc.model[4], pc.model[5], pc.model[6], pc.model[7], pc.model[8]);
  vec3 world = m * aPos + vec3(pc.model[9], pc.model[10], pc.model[11]);
  vUV = aUV;
  uint b = 24u + pc.tile * 4u;
  gl_Position = mat4(S[b], S[b + 1u], S[b + 2u], S[b + 3u]) * vec4(world, 1.0);
}
