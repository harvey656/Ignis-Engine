// Background: one fullscreen triangle at the far plane; the fragment stage turns the pixel into a world-space view ray.
#include "ignis.hlsli"
struct VOut { float4 pos : SV_Position; IG_LOC(0) float2 ndc : TEXCOORD0; };
VOut main(uint id : SV_VertexID) {
  float2 ndc = float2(float((id << 1) & 2), float(id & 2)) * 2.0 - 1.0;
  VOut o;
  o.ndc = ndc;
  o.pos = float4(ndc, 1.0, 1.0);
  return o;
}
