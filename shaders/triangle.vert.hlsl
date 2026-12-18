// Demo triangle with HDR vertex colours (>1.0) so the tonemap pass has real work to do.
struct VOut { float4 pos : SV_Position; [[vk::location(0)]] float3 color : COLOR0; };
VOut main(uint id : SV_VertexID) {
  const float2 pos[3] = {float2(0.0, -0.6), float2(0.6, 0.6), float2(-0.6, 0.6)};
  const float3 col[3] = {float3(4.0, 0.4, 0.2), float3(0.2, 3.0, 0.4), float3(0.3, 0.4, 5.0)};
  VOut o;
  o.pos = float4(pos[id], 0.0, 1.0);
  o.color = col[id];
  return o;
}
