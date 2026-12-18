// Particle quads: one instance per particle (render/particle_view.h ParticleInstance), six vertices per instance generated here.
// Billboards face the camera and rotate by `rot`; stretched billboards extend along the particle's velocity and turn their width toward the camera.
#include "ignis.hlsli"
struct ParticlePC {
  float3 right; float nearP;
  float3 up; float farP;
  uint4 tex;                    // sprite slot, depth slot, columns, rows
  float softD, stretchSpeed, stretchLen; uint flags;
  float4 pad0, pad1;
};
IG_PUSH(ParticlePC, pc);
struct VIn {
  IG_LOC(0) float4 posSize : POSITION;   // xyz position, w size
  IG_LOC(1) float4 color : COLOR0;
  IG_LOC(2) float4 velRot : TEXCOORD0;   // xyz velocity, w rotation
  IG_LOC(3) float4 frame : TEXCOORD1;    // x flipbook frame
};
struct VOut {
  float4 pos : SV_Position;
  IG_LOC(0) float2 uv : TEXCOORD0;
  IG_LOC(1) float4 color : COLOR0;
  IG_LOC(2) nointerpolation float frame : TEXCOORD1;
  IG_LOC(3) float3 world : TEXCOORD2;
};
static const float2 kCorner[6] = {float2(-1, -1), float2(1, -1), float2(1, 1), float2(-1, -1), float2(1, 1), float2(-1, 1)};
VOut main(VIn i, uint vid : SV_VertexID) {
  VOut o;
  float2 q = kCorner[vid];
  float3 center = i.posSize.xyz;
  float size = i.posSize.w;
  float3 offs;
  if ((pc.flags & 4u) != 0u) {
    float3 v = i.velRot.xyz;
    float sp = length(v);
    float3 axis = sp > 1e-4 ? v / sp : pc.up;
    float3 toCam = (pc.flags & 1u) != 0u ? S(5).xyz : center - S(4).xyz;
    float3 side = cross(axis, toCam);
    float sl = length(side);
    side = sl > 1e-6 ? side / sl : pc.right;
    float len = size * pc.stretchLen + sp * pc.stretchSpeed;
    offs = axis * (q.y * 0.5 * len) + side * (q.x * 0.5 * size);
  } else {
    float c = cos(i.velRot.w), s = sin(i.velRot.w);
    float2 r = float2(c * q.x - s * q.y, s * q.x + c * q.y) * (0.5 * size);
    offs = pc.right * r.x + pc.up * r.y;
  }
  o.world = center + offs;
  o.pos = mulc(S(0), S(1), S(2), S(3), float4(o.world, 1.0));
  o.uv = float2(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
  o.color = i.color;
  o.frame = i.frame.x;
  return o;
}
