#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Auto exposure, step 1: the HDR image (tex[0]) metered into a 64 x 64 grid of average log2 luminance (16 taps a cell).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
void main() {
  const float cell = 1.0 / 64.0;
  vec2 base = (floor(vUV * 64.0)) * cell;
  float s = 0.0;
  for (int y = 0; y < 4; ++y)
    for (int x = 0; x < 4; ++x) {
      vec3 c = textureLod(textures[nonuniformEXT(pc.u[0])], base + (vec2(x, y) + 0.5) * (0.25 * cell), 0.0).rgb;
      float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
      s += log2(clamp(l, 1e-5, 6.0e4));   // also maps NaN / Inf to the range
    }
  outColor = vec4(s / 16.0, 0.0, 0.0, 1.0);
}
