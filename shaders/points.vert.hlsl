// Particle demo points (samples/common/demo_renderer.h): positions from the compute pass in particles.comp.
[[vk::binding(0, 0)]] StructuredBuffer<float4> gPos : register(t0);
struct VOut { float4 pos : SV_Position; [[vk::location(0)]] float3 color : COLOR0; [[vk::builtin("PointSize")]] float size : PSIZE; };
VOut main(uint id : SV_VertexID) {
  float4 p = gPos[id];
  VOut o;
  o.pos = float4(p.xy, 0.0, 1.0);
  o.size = 3.0;
  o.color = lerp(float3(0.2, 0.6, 2.0), float3(2.0, 1.2, 0.3), p.w) * 0.6;
  return o;
}
