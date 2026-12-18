// Morph targets on the GPU: dst[v] = base[v] + sum_t w[t] * delta[t][v]. Vertices are 8 floats (pos, normal, uv); deltas are 6 floats
// (dpos, dnorm) per vertex and target, laid out [target][vertex]. Every buffer is reached through the bindless table.
#include "ignis.hlsli"
#if IGNIS_DXIL
// D3D12: the weights ride in the root constants (at most 24 targets), not in a buffer
struct PC { uint dst, base, delta, nv, nt, flags, pad0, pad1; float4 w[6]; };
float weight(uint t);
#else
struct PC { uint dst, base, delta, weights, nv, nt, flags; };
#endif
IG_PUSH(PC, pc);
#if IGNIS_DXIL
float weight(uint t) { return pc.w[t >> 2][t & 3u]; }
#else
float weight(uint t) { return buf_f(pc.weights, t); }
#endif
float3 f3(uint b, uint i) { return asfloat(IG_BUF(b).Load3(i * 4)); }
[numthreads(64, 1, 1)] void main(uint3 tid : SV_DispatchThreadID) {
  uint v = tid.x;
  if (v >= pc.nv) return;
  uint o = v * 8u;
  float3 p = f3(pc.base, o), n = f3(pc.base, o + 3u);
  for (uint t = 0u; t < pc.nt; ++t) {
    float w = weight(t);
    if (w == 0.0) continue;
    uint k = (t * pc.nv + v) * 6u;
    p += w * f3(pc.delta, k);
    n += w * f3(pc.delta, k + 3u);
  }
  if ((pc.flags & 1u) != 0u) {  // some target carries normals: renormalise like the CPU path
    float l = length(n);
    n = l > 1e-8 ? n / l : float3(0.0, 1.0, 0.0);
  }
  IG_BUF(pc.dst).Store3(o * 4, asuint(p));
  IG_BUF(pc.dst).Store3((o + 3u) * 4, asuint(n));
  IG_BUF(pc.dst).Store2((o + 6u) * 4, IG_BUF(pc.base).Load2((o + 6u) * 4));
}
