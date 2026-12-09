#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Depth + motion pre-pass (ambient occlusion, TAA). Writes clip depth (r) and the screen-space motion vector (gb): the uv-space
// offset from this pixel to where the same surface point was on the previous frame (both unjittered).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  float model[12];
  float prev[12];
  uint material;
  uint pad;
} pc;
layout(location = 2) in vec2 vUV;
layout(location = 3) in vec4 vCur;
layout(location = 4) in vec4 vPrev;
layout(location = 0) out vec4 outDepth;
void main() {
  uint mb = 161u + pc.material * 6u;
  uvec4 tex = floatBitsToUint(S[mb + 3u]);
  uint flags = floatBitsToUint(S[mb + 4u].y);
  if ((flags & 1u) != 0u) {
    float a = S[mb].a * texture(textures[nonuniformEXT(tex.x)], vUV).a;
    if (a < S[mb + 2u].z) discard;
  }
  vec2 d = vPrev.xy / vPrev.w - vCur.xy / vCur.w;  // NDC delta (Y up) -> uv delta (Y down)
  outDepth = vec4(gl_FragCoord.z, d.x * 0.5, -d.y * 0.5, 0.0);
}
