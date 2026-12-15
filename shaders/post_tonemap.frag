#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Tone mapping + bloom composite. Constants: tex[0] HDR scene, tex[1..4] bloom levels (~0 = none), p0 bloom intensity, p1 exposure, p2 contrast, p3 saturation, p4 vignette,
// tex[5] the auto exposure (log2, 1 x 1; ~0 = none).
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
  float exposure = uintBitsToFloat(pc.u[9]), contrast = uintBitsToFloat(pc.u[10]), saturation = uintBitsToFloat(pc.u[11]), vignette = uintBitsToFloat(pc.u[12]);
  if (pc.u[5] != 0xFFFFFFFFu) exposure *= exp2(texelFetch(textures[nonuniformEXT(pc.u[5])], ivec2(0, 0), 0).r);
  if (exposure != 1.0) col *= exposure;
  col = aces(col);
  if (saturation != 1.0) { float l = dot(col, vec3(0.2126, 0.7152, 0.0722)); col = max(mix(vec3(l), col, saturation), 0.0); }
  if (contrast != 1.0) col = clamp(0.18 * pow(col / 0.18, vec3(contrast)), 0.0, 1.0);   // about mid grey (linear)
  if (vignette > 0.0) { vec2 d = (vUV - 0.5) * 1.4142; col *= 1.0 - vignette * smoothstep(0.35, 1.2, length(d)); }
  outColor = vec4(col, 1.0);
}
