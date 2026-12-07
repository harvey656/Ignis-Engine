#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Depth-aware 5x5 blur of the raw occlusion. Constants: tex[0] ao, tex[1] depth; p0,p1 size, p2 near, p3 far.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out float outAO;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
void main() {
  ivec2 sz = ivec2(int(prm(0u)), int(prm(1u)));
  float n = prm(2u), f = prm(3u);
  ivec2 px = ivec2(gl_FragCoord.xy);
  float zc = texelFetch(textures[nonuniformEXT(pc.u[1])], px, 0).r;
  float lc = n * f / (f - zc * (f - n));
  float sum = 0.0, wsum = 0.0;
  for (int y = -2; y <= 2; ++y)
    for (int x = -2; x <= 2; ++x) {
      ivec2 q = clamp(px + ivec2(x, y), ivec2(0), sz - 1);
      float z = texelFetch(textures[nonuniformEXT(pc.u[1])], q, 0).r;
      float l = n * f / (f - z * (f - n));
      float w = abs(l - lc) < 0.03 * lc + 0.02 ? 1.0 : 0.0;
      sum += w * texelFetch(textures[nonuniformEXT(pc.u[0])], q, 0).r;
      wsum += w;
    }
  outAO = wsum > 0.0 ? sum / wsum : 1.0;
}
