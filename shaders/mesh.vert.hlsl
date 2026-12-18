// Forward mesh pass, vertex stage. Per-draw data arrives as the 96-byte DrawConstants block (render/scene_view.h); the
// per-frame scene block (view-projection, lights, materials) is the storage buffer at set 1.
#include "vertex_common.hlsli"
IG_PUSH(DrawPC, pc);
struct VOut {
  float4 pos : SV_Position;
  IG_LOC(0) float3 world : TEXCOORD0;
  IG_LOC(1) float3 normal : TEXCOORD1;
  IG_LOC(2) float2 uv : TEXCOORD2;
};
VOut main(VIn v) {
  VOut o;
#ifdef SKINNED
  float3 sn;
  float3 world = skin(v, Su(148).w + pc.tile, sn);
  o.normal = sn;
#else
  float3 world = windSway(xform(pc.model, v.pos), v.uv, pc.material);
  o.normal = normal_xform(pc, v.normal);
#endif
  o.world = world;
  o.uv = v.uv;
  o.pos = clip_from(0, world);
  return o;
}
