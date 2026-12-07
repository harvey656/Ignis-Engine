#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Temporal anti-aliasing resolve. Constants: tex[0] current HDR, tex[1] history, tex[2] depth + motion vectors (rgb: depth, uv delta to
// the previous frame, from the pre-pass: camera and object motion), tex[4] history valid (0/1), tex[5] blend factor (float bits); p[0..15] the camera-only reprojection matrix (current unjittered clip -> previous clip), used for background pixels.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out vec4 outColor;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
void main() {
  ivec2 px = ivec2(gl_FragCoord.xy);
  ivec2 sz = textureSize(textures[nonuniformEXT(pc.u[0])], 0);
  vec3 cur = texelFetch(textures[nonuniformEXT(pc.u[0])], px, 0).rgb;
  if (pc.u[4] == 0u) { outColor = vec4(cur, 1.0); return; }
  vec3 lo = cur, hi = cur;
  vec3 zv = texelFetch(textures[nonuniformEXT(pc.u[2])], px, 0).rgb;
  vec2 mv = zv.yz;
  float z = zv.x;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) {
      ivec2 q = clamp(px + ivec2(x, y), ivec2(0), sz - 1);
      vec3 s = texelFetch(textures[nonuniformEXT(pc.u[0])], q, 0).rgb;
      lo = min(lo, s);
      hi = max(hi, s);
      vec3 n = texelFetch(textures[nonuniformEXT(pc.u[2])], q, 0).rgb;
      if (n.x < z) { z = n.x; mv = n.yz; }  // closest surface in the neighbourhood
    }
  // motion vector of the closest surface in the neighbourhood (sharp edges of moving objects), in uv units
  vec2 puv = (vec2(px) + 0.5) / vec2(sz) + mv;
  if (z >= 1.0) {  // background: nothing wrote a motion vector, so reproject with the camera matrices (p[]: unjittered clip -> previous clip)
    vec2 ndc = vec2((float(px.x) + 0.5) / float(sz.x) * 2.0 - 1.0, 1.0 - (float(px.y) + 0.5) / float(sz.y) * 2.0);
    mat4 M = mat4(vec4(prm(0u), prm(1u), prm(2u), prm(3u)), vec4(prm(4u), prm(5u), prm(6u), prm(7u)),
                  vec4(prm(8u), prm(9u), prm(10u), prm(11u)), vec4(prm(12u), prm(13u), prm(14u), prm(15u)));
    vec4 c4 = M * vec4(ndc, 1.0, 1.0);
    if (c4.w <= 0.0) { outColor = vec4(cur, 1.0); return; }
    puv = vec2(c4.x / c4.w * 0.5 + 0.5, 0.5 - c4.y / c4.w * 0.5);
  }
  if (puv.x < 0.0 || puv.y < 0.0 || puv.x > 1.0 || puv.y > 1.0) { outColor = vec4(cur, 1.0); return; }
  vec3 hist = texture(textures[nonuniformEXT(pc.u[1])], puv).rgb;
  hist = clamp(hist, lo, hi);
  outColor = vec4(mix(hist, cur, uintBitsToFloat(pc.u[5])), 1.0);
}
