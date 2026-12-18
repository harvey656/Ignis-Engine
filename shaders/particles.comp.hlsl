// Particle demo (samples/common/demo_renderer.h): points on a spiral.
[[vk::binding(0, 0)]] RWStructuredBuffer<float4> gPos : register(u0);
struct PC { float time; uint count; };
[[vk::push_constant]] PC pc;
[numthreads(64, 1, 1)] void main(uint3 tid : SV_DispatchThreadID) {
  uint i = tid.x;
  if (i >= pc.count) return;
  float t = float(i) / float(pc.count);
  float a = t * 40.0 + pc.time;
  float r = 0.15 + 0.7 * t;
  gPos[i] = float4(r * cos(a), r * sin(a), 0.0, t);
}
