// A single oversized triangle covering the screen; uv (0,0) at the top left of the (positive-height) viewport.
struct VOut { float4 pos : SV_Position; [[vk::location(0)]] float2 uv : TEXCOORD0; };
VOut main(uint id : SV_VertexID) {
  float2 p = float2((id << 1) & 2, id & 2);
  VOut o;
  o.uv = p;
  o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
  return o;
}
