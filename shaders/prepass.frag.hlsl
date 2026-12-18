// Depth + motion pre-pass (ambient occlusion, TAA). Writes clip depth (r) and the screen-space motion vector (gb): the uv-space
// offset from this pixel to where the same surface point was on the previous frame (both unjittered).
#include "vertex_common.hlsli"
struct PrepassPC { float4 model[3]; float4 prev[3]; uint material; uint pad; };
IG_PUSH(PrepassPC, pc);
float4 main(float4 frag : SV_Position, IG_LOC(2) float2 uv : TEXCOORD0, IG_LOC(3) float4 cur : TEXCOORD1, IG_LOC(4) float4 prev : TEXCOORD2) : SV_Target {
  alpha_test(pc.material, uv);
  float2 d = prev.xy / prev.w - cur.xy / cur.w;  // NDC delta (Y up) -> uv delta (Y down)
  return float4(frag.z, d.x * 0.5, -d.y * 0.5, 0.0);
}
