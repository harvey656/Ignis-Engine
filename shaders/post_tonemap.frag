#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Tone mapping + bloom composite. Constants: tex[0] HDR scene, tex[1..4] bloom levels (~0 = none), p0 bloom intensity.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
// ACES filmic (Narkowicz fit). Output is linear; the sRGB target applies the OETF.
vec3 aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }
void main() {
  vec3 col = texture(textures[nonuniformEXT(pc.u[0])], vUV).rgb;
  if (pc.u[1] != 0xFFFFFFFFu) {
    vec3 b = vec3(0.0);
    for (uint i = 1u; i <= 4u; ++i) b += texture(textures[nonuniformEXT(pc.u[i])], vUV).rgb;
    col += b * (0.25 * uintBitsToFloat(pc.u[8]));
  }
  outColor = vec4(aces(col), 1.0);
}
