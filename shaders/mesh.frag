#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Forward mesh pass, fragment stage: base colour (factor * bindless texture), one directional light + hemisphere
// ambient, optional alpha mask and unlit. Output is linear HDR; a later pass tone-maps it.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC {
  mat4 mvp;
  vec4 color;
  float nm[9];
  uint tex;
  uint flags;
  float cutoff;
} pc;
layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec2 vUV;
layout(location = 0) out vec4 outColor;
void main() {
  vec4 base = pc.color * texture(textures[nonuniformEXT(pc.tex)], vUV);
  if ((pc.flags & 1u) != 0u && base.a < pc.cutoff) discard;
  if ((pc.flags & 2u) != 0u) { outColor = vec4(base.rgb, base.a); return; }
  vec3 n = normalize(vNormal);
  if (!gl_FrontFacing) n = -n;
  const vec3 L = normalize(vec3(0.4, 0.8, 0.5));
  float ndl = max(dot(n, L), 0.0);
  vec3 ambient = mix(vec3(0.10, 0.09, 0.08), vec3(0.22, 0.27, 0.36), 0.5 + 0.5 * n.y);
  outColor = vec4(base.rgb * (vec3(1.5, 1.4, 1.25) * ndl + ambient), base.a);
}
