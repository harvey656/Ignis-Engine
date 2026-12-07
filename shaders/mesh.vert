#version 450
// Forward mesh pass, vertex stage. Per-draw data arrives as the 128-byte DrawConstants block (see render/scene_view.h).
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUV;
layout(push_constant) uniform PC {
  mat4 mvp;
  vec4 color;
  float nm[9];
  uint tex;
  uint flags;
  float cutoff;
} pc;
layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec2 vUV;
void main() {
  mat3 n = mat3(pc.nm[0], pc.nm[1], pc.nm[2], pc.nm[3], pc.nm[4], pc.nm[5], pc.nm[6], pc.nm[7], pc.nm[8]);
  vNormal = n * aNormal;
  vUV = aUV;
  gl_Position = pc.mvp * vec4(aPos, 1.0);
}
