// Shared by the mesh, shadow and pre-pass vertex stages: vertex input, per-draw constants, skinning and wind sway.
#ifndef IGNIS_VERTEX_COMMON
#define IGNIS_VERTEX_COMMON
#include "ignis.hlsli"

struct VIn {
  IG_LOC(0) float3 pos : POSITION;
  IG_LOC(1) float3 normal : NORMAL;
  IG_LOC(2) float2 uv : TEXCOORD0;
#ifdef SKINNED
  IG_LOC(3) uint4 joints : BLENDINDICES;
  IG_LOC(4) float4 weights : BLENDWEIGHT;
#endif
};

// The 96-byte DrawConstants block (render/scene_view.h): float model[12] (3x4, columns), float nm[9] (3x3 normal matrix, columns),
// material, tile, pad.
struct DrawPC {
  float4 model[3];
  float4 nm01[2];
  float nm8;
  uint material;
  uint tile;
  uint pad;
};
// 3x4 affine transform stored as 12 floats in columns (m0..m8 the 3x3 part, m9..m11 the translation)
float3 xform(float4 m[3], float3 p) {
  float3 c0 = m[0].xyz, c1 = float3(m[0].w, m[1].xy), c2 = float3(m[1].zw, m[2].x);
  return c0 * p.x + c1 * p.y + c2 * p.z + m[2].yzw;
}
float3 normal_xform(DrawPC pc, float3 n) {
  float3 c0 = pc.nm01[0].xyz, c1 = float3(pc.nm01[0].w, pc.nm01[1].xy), c2 = float3(pc.nm01[1].zw, pc.nm8);
  return c0 * n.x + c1 * n.y + c2 * n.z;
}
float4 clip_from(uint first, float3 w) { return mulc(S(first), S(first + 1), S(first + 2), S(first + 3), float4(w, 1.0)); }

#ifdef SKINNED
// Linear-blend skinning: the palette (scene block, 3 float4 per joint = rows of the 3x4 matrix jointWorld * inverseBind) starts at
// float4 `base`. Returns the world position; `n` receives the blended normal (rotation part only).
float3 skin(VIn v, uint base, out float3 n) {
  float4 ph = float4(v.pos, 1.0);
  float3 w = 0.0;
  n = 0.0;
  for (int i = 0; i < 4; ++i) {
    uint j = base + v.joints[i] * 3u;
    float wt = v.weights[i];
    float4 r0 = S(j), r1 = S(j + 1u), r2 = S(j + 2u);
    w += wt * float3(dot(r0, ph), dot(r1, ph), dot(r2, ph));
    n += wt * float3(dot(r0.xyz, v.normal), dot(r1.xyz, v.normal), dot(r2.xyz, v.normal));
  }
  return w;
}
#endif

#define kWindBase 157u
#define kMat0 179u
// Vertex sway in the global wind (see WindFrame in render/scene_view.h; mirrored in terrain::wind_at): uv.y = stiffness,
// uv.x inside its 8-texel palette block = per-instance phase. Only materials with the wind flag and wind_strength > 0 move.
float3 windSway(float3 world, float2 uv, uint material) {
  uint mb = kMat0 + material * 7u;
  float k = S(mb + 5u).z;
  if ((Su(mb + 4u).y & 64u) == 0u || k <= 0.0) return world;
  float4 w0 = S(kWindBase), w1 = S(kWindBase + 1u), w2 = S(kWindBase + 2u);
  float t = w1.w;
  float stiff = saturate((uv.y * 8.0 - 0.5) / 7.0);
  float phase = saturate((frac(uv.x * 8.0) * 8.0 - 1.0) / 6.0);
  float4 w3 = S(kWindBase + 3u);
  float2 d = w0.xy;
  float s = w0.w;
  float g = 0.5 + 0.5 * sin(dot(d, world.xz) * w1.z - t * w1.y);
  g *= g;
  float tm = 1.0;
  uint mnx = asuint(w2.z), mnz = asuint(w2.w);
  if (mnx != 0u && mnz != 0u) {  // shelter map: the flow around the terrain (per unit free stream) replaces the free-stream direction
    uint mbase = asuint(w3.w);
    float2 q = clamp((world.xz - w3.xy) / w3.z - 0.5, float2(0.0, 0.0), float2(float(mnx - 1u), float(mnz - 1u)));
    uint2 i0 = uint2(floor(q));
    float2 fr = q - float2(i0);
    uint2 i1 = min(i0 + 1u, uint2(mnx - 1u, mnz - 1u));
    uint a = i0.y * mnx + i0.x, b = i0.y * mnx + i1.x, c = i1.y * mnx + i0.x, e = i1.y * mnx + i1.x;
    float4 va = S(mbase + (a >> 1u)), vb = S(mbase + (b >> 1u)), vc = S(mbase + (c >> 1u)), ve = S(mbase + (e >> 1u));
    float2 ma = (a & 1u) == 0u ? va.xy : va.zw, mb2 = (b & 1u) == 0u ? vb.xy : vb.zw, mc = (c & 1u) == 0u ? vc.xy : vc.zw, me = (e & 1u) == 0u ? ve.xy : ve.zw;
    d = lerp(lerp(ma, mb2, fr.x), lerp(mc, me, fr.x), fr.y);
    tm = length(d);
  }
  float2 w = d * s * (1.0 + w1.x * (g * 2.0 - 1.0));
  float2 tp = world.xz * w2.y;
  float ph = phase * 6.2831853;
  w += float2(sin(tp.x * 1.7 + t * 1.9 + ph + sin(tp.y)), sin(tp.y * 1.3 - t * 1.4 + ph + sin(tp.x * 0.8))) * w2.x * s * tm;
  float f = stiff * stiff * k;
  return world + float3(w.x * f, -0.2 * length(w) * f, w.y * f);
}

// Alpha-masked materials: discard below the cutoff (depth-only passes).
void alpha_test(uint material, float2 uv) {
  uint mb = kMat0 + material * 7u;
  uint4 tex = Su(mb + 3u);
  uint flags = Su(mb + 4u).y;
  if ((flags & 1u) != 0u) {
    float a = S(mb).a * tex_wrap(tex.x, uv, (flags >> 4) & 3u).a;
#if defined(IG_MATERIAL_GRAPH) && defined(IG_MAT_OPACITY)
    {  // a material graph's Opacity (depth passes only know the uv: world position, normal and view direction read as zero / up)
      IgMatOut mo;
      mo.base_color = (float3)(1.0);
      mo.opacity = a;
      mo.metallic = 0.0;
      mo.roughness = 1.0;
      mo.normal = float3(0.0, 0.0, 1.0);
      mo.ao = 1.0;
      mo.emissive = (float3)(0.0);
      IgMatIn mi;
      mi.world = (float3)(0.0);
      mi.normal = float3(0.0, 1.0, 0.0);
      mi.uv = uv;
      mi.view = float3(0.0, 1.0, 0.0);
      mi.time = S(kWindBase + 1u).w;
      mi.params = Su(mb + 6u).x;
      mi.wrap = (flags >> 4) & 3u;
      ig_material(mi, mo);
      a = mo.opacity;
    }
#endif
    if (a < S(mb + 2u).z) discard;
  }
}
#endif
