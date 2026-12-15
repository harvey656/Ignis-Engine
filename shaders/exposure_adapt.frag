#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Auto exposure, step 2 (a 1 x 1 target): the centre-weighted average of the metering grid (tex[0]) gives the exposure (log2) that
// brings the scene to the key value; it eases there from last frame's value (tex[1], valid when tex[2] != 0).
// p0 key, p1 min EV, p2 max EV, p3 bias EV, p4 seconds since the last frame (0: jump), p5 speed (1/s; brightening runs at half speed).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) out vec4 outColor;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
void main() {
  float sum = 0.0, wsum = 0.0;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      vec2 d = (vec2(x, y) + 0.5) / 64.0 - 0.5;
      float w = 1.0 - 0.75 * smoothstep(0.1, 0.7, length(d));
      sum += texelFetch(textures[nonuniformEXT(pc.u[0])], ivec2(x, y), 0).r * w;
      wsum += w;
    }
  float ev = log2(prm(0)) - sum / wsum;
  if (ev > 0.0) ev *= 0.55;   // dark scenes are lifted only part of the way: nights stay nights
  ev = clamp(ev, prm(1), prm(2)) + prm(3);
  if (pc.u[2] != 0u && prm(4) > 0.0) {
    float prev = texelFetch(textures[nonuniformEXT(pc.u[1])], ivec2(0, 0), 0).r;
    if (!isnan(prev) && !isinf(prev)) {
      float sp = ev > prev ? 0.5 * prm(5) : prm(5);
      ev = prev + (ev - prev) * (1.0 - exp(-prm(4) * sp));
    }
  }
  outColor = vec4(ev, 0.0, 0.0, 1.0);
}
