// Temporal anti-aliasing resolve. Constants: tex[0] current HDR, tex[1] history, tex[2] depth + motion vectors (rgb: depth, uv delta to
// the previous frame, from the pre-pass: camera and object motion), tex[4] history valid (0/1), tex[5] blend factor (float bits); p[0..15] the camera-only reprojection matrix (current unjittered clip -> previous clip), used for background pixels.
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
float4 main(float4 frag : SV_Position) : SV_Target {
  int2 px = int2(frag.xy);
  int2 sz = tex_size(PCU(pc, 0));
  float3 cur = tex_load(PCU(pc, 0), px).rgb;
  if (PCU(pc, 4) == 0u) return float4(cur, 1.0);
  float3 lo = cur, hi = cur;
  float3 zv = tex_load(PCU(pc, 2), px).rgb;
  float2 mv = zv.yz;
  float z = zv.x;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) {
      int2 q = clamp(px + int2(x, y), int2(0, 0), sz - 1);
      float3 s = tex_load(PCU(pc, 0), q).rgb;
      lo = min(lo, s);
      hi = max(hi, s);
      float3 n = tex_load(PCU(pc, 2), q).rgb;
      if (n.x < z) { z = n.x; mv = n.yz; }  // closest surface in the neighbourhood
    }
  // motion vector of the closest surface in the neighbourhood (sharp edges of moving objects), in uv units
  float2 puv = (float2(px) + 0.5) / float2(sz) + mv;
  if (z >= 1.0) {  // background: nothing wrote a motion vector, so reproject with the camera matrices (p[]: unjittered clip -> previous clip)
    float2 ndc = float2((float(px.x) + 0.5) / float(sz.x) * 2.0 - 1.0, 1.0 - (float(px.y) + 0.5) / float(sz.y) * 2.0);
    float4 c4 = mulc(float4(prm(0u), prm(1u), prm(2u), prm(3u)), float4(prm(4u), prm(5u), prm(6u), prm(7u)),
                     float4(prm(8u), prm(9u), prm(10u), prm(11u)), float4(prm(12u), prm(13u), prm(14u), prm(15u)), float4(ndc, 1.0, 1.0));
    if (c4.w <= 0.0) return float4(cur, 1.0);
    puv = float2(c4.x / c4.w * 0.5 + 0.5, 0.5 - c4.y / c4.w * 0.5);
  }
  if (puv.x < 0.0 || puv.y < 0.0 || puv.x > 1.0 || puv.y > 1.0) return float4(cur, 1.0);
  float3 hist = tex_sample(PCU(pc, 1), puv).rgb;
  hist = clamp(hist, lo, hi);
  return float4(lerp(hist, cur, PCF(pc, 5)), 1.0);
}
