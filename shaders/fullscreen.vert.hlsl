#include "ignis.hlsli"
// A single oversized triangle covering the screen; uv (0,0) at the top left of the (positive-height) viewport.
struct VOut { float4 pos : SV_Position; IG_LOC(0) float2 uv : TEXCOORD0; };
VOut main(uint id : SV_VertexID) {
  float2 p = float2((id << 1) & 2, id & 2);
  VOut o;
  o.uv = p;
#if IGNIS_DXIL
  o.pos = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);   // D3D12 clip space has y up
#else
  o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);                       // Vulkan: y down in a positive-height viewport
#endif
  return o;
}
