#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Depth pre-pass for ambient occlusion: writes clip depth into an R32F target (alpha-masked materials are tested).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  float model[12];
  float nm[9];
  uint material;
  uint tile;
  uint pad;
} pc;
layout(location = 2) in vec2 vUV;
layout(location = 0) out float outDepth;
void main() {
  uint mb = 149u + pc.material * 5u;
  uvec4 tex = floatBitsToUint(S[mb + 3u]);
  uint flags = floatBitsToUint(S[mb + 4u].y);
  if ((flags & 1u) != 0u) {
    float a = S[mb].a * texture(textures[nonuniformEXT(tex.x)], vUV).a;
    if (a < S[mb + 2u].z) discard;
  }
  outDepth = gl_FragCoord.z;
}
