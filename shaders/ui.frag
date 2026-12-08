#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Runtime UI: rounded boxes and rings by signed distance (1 px anti-aliased edge), textured images and atlas glyphs.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC {
  vec2 screen;
  uint tex;
  uint flags;
} pc;
layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) in vec2 vPos;
layout(location = 3) flat in vec4 vBox;
layout(location = 4) flat in vec4 vParams;
layout(location = 0) out vec4 outColor;

float sdBox(vec2 p, vec2 half_extent, float r) {
  r = min(r, min(half_extent.x, half_extent.y));
  vec2 q = abs(p) - half_extent + r;
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c)); }

void main() {
  uint mode = uint(vParams.z + 0.5);
  vec4 col = vColor;
  if ((pc.flags & 1u) != 0u) col.rgb = toLinear(col.rgb);
  float cov = 1.0;
  if (mode == 0u) {
    cov = clamp(0.5 - sdBox(vPos - vBox.xy, vBox.zw, vParams.x), 0.0, 1.0);
  } else if (mode == 1u) {
    vec4 t = texture(textures[nonuniformEXT(pc.tex)], vUV);
    if ((pc.flags & 1u) != 0u) t.rgb = toLinear(t.rgb);
    col *= t;
    if (vParams.x > 0.0) cov = clamp(0.5 - sdBox(vPos - vBox.xy, vBox.zw, vParams.x), 0.0, 1.0);
  } else if (mode == 2u) {
    // glyph quads are pixel-aligned and 1:1 with the atlas: fetch the texel (exact on every rasteriser; no filtering bleed from neighbours)
    ivec2 sz = textureSize(textures[nonuniformEXT(pc.tex)], 0);
    cov = texelFetch(textures[nonuniformEXT(pc.tex)], ivec2(floor(vUV * vec2(sz))), 0).r;
  } else if (mode == 4u) {
    cov = texture(textures[nonuniformEXT(pc.tex)], vUV).r;   // world-space text: minified / sheared, so filter
  } else {
    float b = vParams.y;
    float outer = clamp(0.5 - sdBox(vPos - vBox.xy, vBox.zw, vParams.x), 0.0, 1.0);
    float inner = clamp(0.5 - sdBox(vPos - vBox.xy, max(vBox.zw - b, 0.0), max(vParams.x - b, 0.0)), 0.0, 1.0);
    cov = outer * (1.0 - inner);
  }
  outColor = vec4(col.rgb, col.a * cov);
}
