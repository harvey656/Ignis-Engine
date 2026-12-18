// What a material graph's generated ig_material() sees (render/material_graph.h, docs/MATERIALS.md). The mesh pixel shader
// (mesh.frag.hlsl) fills IgMatIn, starts IgMatOut from the material's own values, calls ig_material and shades with the result
// when it is compiled with IG_MATERIAL_GRAPH (the graph's generated source defines it and includes this file first).
#ifndef IGNIS_MATERIAL_GRAPH_HLSLI
#define IGNIS_MATERIAL_GRAPH_HLSLI
#include "ignis.hlsli"

struct IgMatIn {
  float3 world;    // position (world, metres)
  float3 normal;   // interpolated surface normal (world, unit, facing the camera)
  float2 uv;       // texture coordinates
  float3 view;     // unit vector towards the camera
  float time;      // seconds
  uint params;     // float4 index of the material's parameter block in the scene block
  uint wrap;       // the material's wrap mode (0 repeat, 1 clamp, 2 mirror)
};

struct IgMatOut {
  float3 base_color;
  float opacity;
  float metallic;
  float roughness;
  float3 normal;   // tangent space (0, 0, 1 = the surface's own)
  float ao;
  float3 emissive;
};

// parameter k of the material: a float4, or a texture's bindless slot
#define IG_PARAM(i, k) S((i).params + (k))
#define IG_TEX(i, k) asuint(S((i).params + (k)).x)

float3 ig_unpack_normal(float4 t) {
  float3 n = t.xyz * 2.0 - 1.0;
  if (n.z < -0.99) n.z = sqrt(max(1.0 - dot(n.xy, n.xy), 0.0));  // two-channel (BC5) maps read blue as 0
  return n;
}
float ig_fresnel(float3 n, float3 v, float e) { return pow(1.0 - saturate(dot(normalize(n), v)), max(e, 0.0)); }
float3 ig_blend_normals(float3 a, float3 b) { return normalize(float3(a.xy + b.xy, a.z * b.z)); }
float ig_hash3(float3 p) {
  p = frac(p * 0.3183099 + 0.1);
  p *= 17.0;
  return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}
float ig_noise(float3 x) {   // value noise, 0..1
  float3 i = floor(x), f = frac(x);
  f = f * f * (3.0 - 2.0 * f);
  return lerp(lerp(lerp(ig_hash3(i + float3(0, 0, 0)), ig_hash3(i + float3(1, 0, 0)), f.x),
                   lerp(ig_hash3(i + float3(0, 1, 0)), ig_hash3(i + float3(1, 1, 0)), f.x), f.y),
              lerp(lerp(ig_hash3(i + float3(0, 0, 1)), ig_hash3(i + float3(1, 0, 1)), f.x),
                   lerp(ig_hash3(i + float3(0, 1, 1)), ig_hash3(i + float3(1, 1, 1)), f.x), f.y), f.z);
}
float ig_fbm(float3 p, int octaves) {
  float s = 0.0, a = 0.5, w = 0.0;
  for (int k = 0; k < octaves; ++k) { s += ig_noise(p) * a; w += a; p *= 2.03; a *= 0.5; }
  return s / w;
}
#endif
