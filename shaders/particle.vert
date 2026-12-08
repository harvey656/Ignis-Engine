#version 450
// Particle quads: one instance per particle (render/particle_view.h ParticleInstance), six vertices per instance generated here.
// Billboards face the camera and rotate by `rot`; stretched billboards extend along the particle's velocity and turn their width toward the camera.
layout(location = 0) in vec4 aPosSize;   // xyz position, w size
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec4 aVelRot;    // xyz velocity, w rotation
layout(location = 3) in vec4 aFrame;     // x flipbook frame
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  vec3 right; float nearP;
  vec3 up; float farP;
  uvec4 tex;                    // sprite slot, depth slot, columns, rows
  float softD, stretchSpeed, stretchLen; uint flags;
  vec4 pad0, pad1;
} pc;
layout(location = 0) out vec2 vUV;
layout(location = 1) out vec4 vColor;
layout(location = 2) flat out float vFrame;
layout(location = 3) out vec3 vWorld;
const vec2 kCorner[6] = vec2[6](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
void main() {
  vec2 q = kCorner[gl_VertexIndex];
  vec3 center = aPosSize.xyz;
  float size = aPosSize.w;
  vec3 offs;
  if ((pc.flags & 4u) != 0u) {
    vec3 v = aVelRot.xyz;
    float sp = length(v);
    vec3 axis = sp > 1e-4 ? v / sp : pc.up;
    vec3 toCam = (pc.flags & 1u) != 0u ? S[5].xyz : center - S[4].xyz;
    vec3 side = cross(axis, toCam);
    float sl = length(side);
    side = sl > 1e-6 ? side / sl : pc.right;
    float len = size * pc.stretchLen + sp * pc.stretchSpeed;
    offs = axis * (q.y * 0.5 * len) + side * (q.x * 0.5 * size);
  } else {
    float c = cos(aVelRot.w), s = sin(aVelRot.w);
    vec2 r = vec2(c * q.x - s * q.y, s * q.x + c * q.y) * (0.5 * size);
    offs = pc.right * r.x + pc.up * r.y;
  }
  vWorld = center + offs;
  gl_Position = mat4(S[0], S[1], S[2], S[3]) * vec4(vWorld, 1.0);
  vUV = vec2(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
  vColor = aColor;
  vFrame = aFrame.x;
}
