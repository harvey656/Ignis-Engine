#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Bloom downsample (13-tap). Constants: tex[0] source; p0,p1 source texel size; p2 threshold (< 0: no prefilter), p3 soft knee.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
void main() {
  vec2 t = vec2(prm(0u), prm(1u));
  float thr = prm(2u), knee = prm(3u);

  vec3 a = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(-2.0, -2.0)).rgb, b = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(0.0, -2.0)).rgb, c = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(2.0, -2.0)).rgb;
  vec3 d = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(-2.0, 0.0)).rgb, e = texture(textures[nonuniformEXT(pc.u[0])], vUV).rgb, f = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(2.0, 0.0)).rgb;
  vec3 g = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(-2.0, 2.0)).rgb, h = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(0.0, 2.0)).rgb, i = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(2.0, 2.0)).rgb;
  vec3 j = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(-1.0, -1.0)).rgb, k = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(1.0, -1.0)).rgb;
  vec3 l = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(-1.0, 1.0)).rgb, m = texture(textures[nonuniformEXT(pc.u[0])], vUV + t * vec2(1.0, 1.0)).rgb;
  vec3 col = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
  if (thr >= 0.0) {
    float br = max(max(col.r, col.g), col.b);
    float kk = clamp(br - thr + knee, 0.0, 2.0 * knee);
    float soft = kk * kk / (4.0 * knee + 1e-4);
    col *= max(soft, br - thr) / max(br, 1e-4);
  }
  outColor = vec4(col, 1.0);
}
