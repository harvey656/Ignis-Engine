// Auto exposure, step 2 (a 1 x 1 target): the centre-weighted average of the metering grid (tex[0]) gives the exposure (log2) that
// brings the scene to the key value; it eases there from last frame's value (tex[1], valid when tex[2] != 0).
// p0 key, p1 min EV, p2 max EV, p3 bias EV, p4 seconds since the last frame (0: jump), p5 speed (1/s; brightening runs at half speed).
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
float4 main(float4 frag : SV_Position, IG_LOC(0) float2 uv : TEXCOORD0) : SV_Target {
  float sum = 0.0, wsum = 0.0;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      float2 d = (float2(x, y) + 0.5) / 64.0 - 0.5;
      float w = 1.0 - 0.75 * smoothstep(0.1, 0.7, length(d));
      sum += tex_load(PCU(pc, 0), int2(x, y)).r * w;
      wsum += w;
    }
  float ev = log2(prm(0)) - sum / wsum;
  if (ev > 0.0) ev *= 0.55;   // dark scenes are lifted only part of the way: nights stay nights
  ev = clamp(ev, prm(1), prm(2)) + prm(3);
  if (PCU(pc, 2) != 0u && prm(4) > 0.0) {
    float prev = tex_load(PCU(pc, 1), int2(0, 0)).r;
    if (!isnan(prev) && !isinf(prev)) {
      float sp = ev > prev ? 0.5 * prm(5) : prm(5);
      ev = prev + (ev - prev) * (1.0 - exp(-prm(4) * sp));
    }
  }
  return float4(ev, 0.0, 0.0, 1.0);
}
