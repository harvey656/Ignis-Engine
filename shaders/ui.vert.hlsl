// Runtime UI quads (engine/ui/draw.h UiVertex): device-pixel positions -> clip space. The box / mode data is flat across the quad.
#include "ignis.hlsli"
struct UiPC { float2 screen; uint tex; uint flags; };   // tex: bindless slot of the batch's texture; flags bit 0: the target is sRGB
IG_PUSH(UiPC, pc);
struct VIn {
  IG_LOC(0) float4 posUV : POSITION;   // x, y (device px), u, v
  IG_LOC(1) float4 color : COLOR0;
  IG_LOC(2) float4 box : TEXCOORD0;    // centre x, y, half extents
  IG_LOC(3) float4 params : TEXCOORD1; // radius, border, mode, pad
  IG_LOC(4) float4 proj : TEXCOORD2;   // projected screen x, y (device px), clip w; w == 0: not projected (world-space panels)
};
struct VOut {
  float4 pos : SV_Position;
  IG_LOC(0) float2 uv : TEXCOORD0;
  IG_LOC(1) float4 color : COLOR0;
  IG_LOC(2) float2 px : TEXCOORD1;
  IG_LOC(3) nointerpolation float4 box : TEXCOORD2;
  IG_LOC(4) nointerpolation float4 params : TEXCOORD3;
};
VOut main(VIn v) {
  VOut o;
  o.uv = v.posUV.zw;
  o.color = v.color;
  o.px = v.posUV.xy;
  o.box = v.box;
  o.params = v.params;
#if IGNIS_DXIL
  const float2 ys = float2(1.0, -1.0);   // D3D12 clip space has y up; device pixels have y down
#else
  const float2 ys = float2(1.0, 1.0);
#endif
  if (v.proj.z > 0.0)
    o.pos = float4((v.proj.xy / pc.screen * 2.0 - 1.0) * ys * v.proj.z, 0.0, v.proj.z);   // perspective-correct varyings follow from w
  else
    o.pos = float4((v.posUV.xy / pc.screen * 2.0 - 1.0) * ys, 0.0, 1.0);
  return o;
}
