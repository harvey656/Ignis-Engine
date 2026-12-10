#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Depth of field: a gather blur whose radius follows the circle of confusion of the pre-pass depth.
// Constants: tex[0] HDR colour (linear sampler), tex[1] pre-pass depth (r = clip depth); p0,p1 size in pixels, p2 near, p3 far, p4 focus (m), p5 sharp range (m), p6 max blur (px).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
float coc_at(ivec2 q, ivec2 sz) {
  float z = texelFetch(textures[nonuniformEXT(pc.u[1])], clamp(q, ivec2(0), sz - 1), 0).r;
  float n = prm(2u), f = prm(3u);
  float l = z >= 1.0 ? f : n * f / (f - z * (f - n));
  float d = abs(l - prm(4u)) - prm(5u);
  return prm(6u) * clamp(d / (0.5 * prm(4u) + 1.0), 0.0, 1.0);
}
void main() {
  ivec2 sz = ivec2(int(prm(0u)), int(prm(1u)));
  ivec2 px = ivec2(gl_FragCoord.xy);
  float c0 = coc_at(px, sz);
  vec3 sum = texelFetch(textures[nonuniformEXT(pc.u[0])], px, 0).rgb;
  if (c0 < 0.5) { outColor = vec4(sum, 1.0); return; }
  float wsum = 1.0;
  sum = textureLod(textures[nonuniformEXT(pc.u[0])], vUV, 0.0).rgb;
  const int N = 32;
  for (int i = 0; i < N; ++i) {
    float r = sqrt((float(i) + 0.5) / float(N)) * c0;
    float a = float(i) * 2.39996323;
    vec2 off = vec2(cos(a), sin(a)) * r;
    ivec2 q = clamp(px + ivec2(round(off)), ivec2(0), sz - 1);
    float cs = coc_at(q, sz);
    float w = clamp(cs - r + 1.0, 0.0, 1.0);   // a tap lands here only if its own blur reaches this far (keeps sharp foreground out of the background)
    sum += w * textureLod(textures[nonuniformEXT(pc.u[0])], (vec2(q) + 0.5) / vec2(sz), 0.0).rgb;
    wsum += w;
  }
  outColor = vec4(sum / wsum, 1.0);
}
