#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Background fragment stage: HDR environment map (when set) or the procedural sky gradient, from the scene block.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(location = 0) in vec2 vNdc;
layout(location = 0) out vec4 outColor;
const float PI = 3.14159265359;
void main() {
  mat4 inv = mat4(S[20], S[21], S[22], S[23]);
  vec4 w = inv * vec4(vNdc, 1.0, 1.0);
  vec3 d = normalize(w.xyz / w.w - S[4].xyz);
  uvec4 ep = floatBitsToUint(S[12]);
  vec3 col;
  if ((ep.w & 1u) != 0u) {
    float rot = S[12].z, c = cos(rot), s = sin(rot);
    vec3 r = vec3(c * d.x - s * d.z, d.y, s * d.x + c * d.z);
    vec2 uv = vec2(atan(r.x, -r.z) / (2.0 * PI) + 0.5, acos(clamp(r.y, -1.0, 1.0)) / PI);
    col = textureLod(textures[nonuniformEXT(ep.x)], uv, 0.0).rgb * S[5].w;
  } else {
    float t = clamp(d.y, -1.0, 1.0);
    col = t >= 0.0 ? mix(S[7].rgb, S[6].rgb, sqrt(t)) : mix(S[7].rgb, S[8].rgb, sqrt(-t));
  }
  outColor = vec4(col, 1.0);
}
