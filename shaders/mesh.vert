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
layout(location = 0) out vec3 vWorld;
layout(location = 1) out vec3 vNormal;
layout(location = 2) out vec2 vUV;
void main() {
  mat3 m = mat3(pc.model[0], pc.model[1], pc.model[2], pc.model[3], pc.model[4], pc.model[5], pc.model[6], pc.model[7], pc.model[8]);
  vec3 world = m * aPos + vec3(pc.model[9], pc.model[10], pc.model[11]);
  mat3 n = mat3(pc.nm[0], pc.nm[1], pc.nm[2], pc.nm[3], pc.nm[4], pc.nm[5], pc.nm[6], pc.nm[7], pc.nm[8]);
  vWorld = world;
  vNormal = n * aNormal;
  vUV = aUV;
  gl_Position = mat4(S[0], S[1], S[2], S[3]) * vec4(world, 1.0);
}
