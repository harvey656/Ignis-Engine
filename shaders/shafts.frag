#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Light shafts (crepuscular rays): the bright sky around the sun or moon, blurred along lines towards it, so gaps in the clouds and the
// edges of what stands in front of it throw rays across the picture. Two modes (u[3]):
// 0, the rays (half size): tex[0] the lit image (linear), tex[1] the depth (1 = sky); p0,p1 the light's position (uv), p2 strength,
//    p3 how far off screen the light is (0 on screen .. 1 too far: none), p4 aspect (w / h), p5..p7 the brightest a sky sample counts (rgb,
//    so the disc itself does not swamp the rays); u[4] the frame (moves the samples' start).
// 1, composite (full size): tex[0] the lit image + tex[1] the rays (linear, scaled up).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
void main() {
  if (pc.u[3] == 1u) {
    outColor = vec4(textureLod(textures[nonuniformEXT(pc.u[0])], vUV, 0.0).rgb + textureLod(textures[nonuniformEXT(pc.u[1])], vUV, 0.0).rgb, 1.0);
    return;
  }
  const int N = 48;
  vec2 sun = vec2(prm(0u), prm(1u));
  vec2 dlt = (sun - vUV) * (0.85 / float(N));
  float j = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))) + 0.618034 * float(pc.u[4] & 1023u));
  vec2 uv = vUV + dlt * j;
  vec3 cap = vec3(prm(5u), prm(6u), prm(7u));
  vec3 acc = vec3(0.0);
  float w = 1.0;
  for (int i = 0; i < N; ++i) {
    if (textureLod(textures[nonuniformEXT(pc.u[1])], uv, 0.0).r >= 1.0) {
      vec2 o = (uv - sun) * vec2(prm(4u), 1.0);
      acc += min(textureLod(textures[nonuniformEXT(pc.u[0])], uv, 0.0).rgb, cap) * (w * exp(-dot(o, o) * 8.0));
    }
    w *= 0.96;
    uv += dlt;
  }
  outColor = vec4(acc * (prm(2u) * (1.0 - prm(3u)) / float(N)), 1.0);
}
