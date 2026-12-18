// Depth pre-pass, vertex stage: positions for the jittered depth, plus this frame's and last frame's *unjittered* clip positions
// so the fragment stage can write a per-pixel motion vector. Constants: PrepassConstants (render/scene_view.h).
#include "vertex_common.hlsli"
struct PrepassPC { float4 model[3]; float4 prev[3]; uint material; uint skin; };
IG_PUSH(PrepassPC, pc);
struct VOut {
  float4 pos : SV_Position;
  IG_LOC(2) float2 uv : TEXCOORD0;
  IG_LOC(3) float4 cur : TEXCOORD1;
  IG_LOC(4) float4 prev : TEXCOORD2;
};
VOut main(VIn v) {
#ifdef SKINNED
  float3 sn;
  float3 world = skin(v, Su(148).w + pc.skin, sn);
  float3 prevWorld = skin(v, Su(148).x + pc.skin, sn);
#else
  float3 world = windSway(xform(pc.model, v.pos), v.uv, pc.material);
  float3 prevWorld = windSway(xform(pc.prev, v.pos), v.uv, pc.material);
#endif
  VOut o;
  o.uv = v.uv;
  o.cur = clip_from(149, world);
  o.prev = clip_from(153, prevWorld);
  o.pos = clip_from(0, world);
  return o;
}
