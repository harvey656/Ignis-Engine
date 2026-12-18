// Runtime UI: rounded boxes and rings by signed distance (1 px anti-aliased edge), textured images and atlas glyphs.
#include "ignis.hlsli"
struct UiPC { float2 screen; uint tex; uint flags; };
IG_PUSH(UiPC, pc);
struct PIn {
  float4 pos : SV_Position;
  IG_LOC(0) float2 uv : TEXCOORD0;
  IG_LOC(1) float4 color : COLOR0;
  IG_LOC(2) float2 px : TEXCOORD1;
  IG_LOC(3) nointerpolation float4 box : TEXCOORD2;
  IG_LOC(4) nointerpolation float4 params : TEXCOORD3;
};
float sdBox(float2 p, float2 half_extent, float r) {
  r = min(r, min(half_extent.x, half_extent.y));
  float2 q = abs(p) - half_extent + r;
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
float3 toLinear(float3 c) { return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4.xxx), step(0.04045, c)); }
float4 main(PIn i) : SV_Target {
  uint mode = uint(i.params.z + 0.5);
  float4 col = i.color;
  if ((pc.flags & 1u) != 0u) col.rgb = toLinear(col.rgb);
  float cov = 1.0;
  if (mode == 0u) {
    cov = saturate(0.5 - sdBox(i.px - i.box.xy, i.box.zw, i.params.x));
  } else if (mode == 1u) {
    float4 t = tex_sample(pc.tex, i.uv);
    if ((pc.flags & 1u) != 0u) t.rgb = toLinear(t.rgb);
    col *= t;
    if (i.params.x > 0.0) cov = saturate(0.5 - sdBox(i.px - i.box.xy, i.box.zw, i.params.x));
  } else if (mode == 2u) {
    // glyph quads are pixel-aligned and 1:1 with the atlas: fetch the texel (exact on every rasteriser; no filtering bleed from neighbours)
    int2 sz = tex_size(pc.tex);
    cov = tex_load(pc.tex, int2(floor(i.uv * float2(sz)))).r;
  } else if (mode == 4u) {
    cov = tex_sample(pc.tex, i.uv).r;   // world-space text: minified / sheared, so filter
  } else {
    float b = i.params.y;
    float outer = saturate(0.5 - sdBox(i.px - i.box.xy, i.box.zw, i.params.x));
    float inner = saturate(0.5 - sdBox(i.px - i.box.xy, max(i.box.zw - b, 0.0), max(i.params.x - b, 0.0)));
    cov = outer * (1.0 - inner);
  }
  return float4(col.rgb, col.a * cov);
}
