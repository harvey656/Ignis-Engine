// Bindless demo: every resource is reached through one global set by integer index (push constants).
// dst[i] = a[i] + b[i]; then dst[count..count+3] = texel (0,0) of the indexed texture, as float bits.
#include "ignis.hlsli"
struct PC { uint a, b, dst, tex, count; };
IG_PUSH(PC, pc);
[numthreads(64, 1, 1)] void main(uint3 tid : SV_DispatchThreadID) {
  uint i = tid.x;
  if (i < pc.count) buf_set_u(pc.dst, i, buf_u(pc.a, i) + buf_u(pc.b, i));
  if (i == 0u) {
    float4 t = tex_load(pc.tex, int2(0, 0));
    for (uint k = 0u; k < 4u; ++k) buf_set_u(pc.dst, pc.count + k, asuint(t[k]));
  }
}
