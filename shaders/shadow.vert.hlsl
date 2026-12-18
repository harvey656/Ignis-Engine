// Shadow map pass, vertex stage: the light's view-projection of the draw's tile (scene block 24 + 4 * tile).
#include "vertex_common.hlsli"
IG_PUSH(DrawPC, pc);
struct VOut { float4 pos : SV_Position; IG_LOC(0) float2 uv : TEXCOORD0; };
VOut main(VIn v) {
#ifdef SKINNED
  float3 sn;
  float3 world = skin(v, Su(148).w + pc.pad, sn);  // pad (DrawConstants.aux) carries the palette offset here
#else
  float3 world = windSway(xform(pc.model, v.pos), v.uv, pc.material);
#endif
  VOut o;
  o.uv = v.uv;
  o.pos = clip_from(24u + pc.tile * 4u, world);
  return o;
}
