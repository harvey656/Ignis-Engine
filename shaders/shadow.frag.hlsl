// Writes clip depth into an R32F target (alpha-masked materials are tested against their base colour alpha).
#include "vertex_common.hlsli"
IG_PUSH(DrawPC, pc);
float main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  alpha_test(pc.material, uv);
  return frag.z;
}
