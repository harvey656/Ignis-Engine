// Tiny integer pipeline used to verify buffer + async-compute plumbing.
[[vk::binding(0, 0)]] StructuredBuffer<uint> gIn : register(t0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> gOut : register(u0);
struct PC { uint mode; uint count; };
[[vk::push_constant]] PC pc;
[numthreads(64, 1, 1)] void main(uint3 tid : SV_DispatchThreadID) {
  uint i = tid.x;
  if (i >= pc.count) return;
  if (pc.mode == 0u) gOut[i] = i * 3u + 7u;       // generate
  else if (pc.mode == 1u) gOut[i] = gIn[i] * 2u;  // double
  else gOut[i] = gIn[i] + 1u;                     // increment
}
