#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Particle sprite: texture (or a soft dot) x particle colour, flipbook with frame blending, soft-particle fade against the scene depth.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC {
  vec3 right; float nearP;
  vec3 up; float farP;
  uvec4 tex;
  float softD, stretchSpeed, stretchLen; uint flags;
  vec4 pad0, pad1;
} pc;
layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) flat in float vFrame;
layout(location = 0) out vec4 outColor;
float linearDepth(float z) { return (pc.flags & 1u) != 0u ? pc.nearP + z * (pc.farP - pc.nearP) : pc.nearP * pc.farP / (pc.farP - z * (pc.farP - pc.nearP)); }
vec4 sprite() {
  if (pc.tex.x == 0xFFFFFFFFu) {
    vec2 p = vUV * 2.0 - 1.0;
    float d = dot(p, p);
    float a = d >= 1.0 ? 0.0 : (1.0 - d) * (1.0 - d);
    return vec4(1.0, 1.0, 1.0, a);
  }
  uint cols = max(pc.tex.z, 1u), rows = max(pc.tex.w, 1u), n = cols * rows;
  if (n <= 1u) return texture(textures[nonuniformEXT(pc.tex.x)], vUV);
  float f0 = floor(vFrame);
  float t = vFrame - f0;
  uint a = uint(max(f0, 0.0)) % n, b = (a + 1u) % n;
  vec2 cell = 1.0 / vec2(cols, rows);
  vec4 ca = texture(textures[nonuniformEXT(pc.tex.x)], (vUV + vec2(a % cols, a / cols)) * cell);
  if (t <= 0.0) return ca;
  vec4 cb = texture(textures[nonuniformEXT(pc.tex.x)], (vUV + vec2(b % cols, b / cols)) * cell);
  return mix(ca, cb, t);
}
void main() {
  vec4 c = sprite() * vColor;
  float fade = 1.0;
  if (pc.softD > 0.0 && pc.tex.y != 0xFFFFFFFFu) {
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(textures[nonuniformEXT(pc.tex.y)], 0));
    float scene = texture(textures[nonuniformEXT(pc.tex.y)], uv).r;
    fade = clamp((linearDepth(scene) - linearDepth(gl_FragCoord.z)) / pc.softD, 0.0, 1.0);
  }
  outColor = (pc.flags & 2u) != 0u ? c * fade : vec4(c.rgb, c.a * fade);
}
