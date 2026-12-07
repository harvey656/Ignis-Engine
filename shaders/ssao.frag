#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Screen-space ambient occlusion from the clip-depth pre-pass. Constants: tex[0] depth; p0,p1 target size, p2 world radius (m).
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC { uint u[24]; } pc;
layout(location = 0) in vec2 vUV;
layout(location = 0) out float outAO;
float prm(uint i) { return uintBitsToFloat(pc.u[8u + i]); }
ivec2 isize;
float depthAt(ivec2 p) { return texelFetch(textures[nonuniformEXT(pc.u[0])], clamp(p, ivec2(0), isize - 1), 0).r; }
vec3 worldAt(ivec2 p, float d) {
  vec2 uv = (vec2(p) + 0.5) / vec2(isize);
  vec4 w = mat4(S[20], S[21], S[22], S[23]) * vec4(uv.x * 2.0 - 1.0, 1.0 - 2.0 * uv.y, d, 1.0);
  return w.xyz / w.w;
}
void main() {
  isize = ivec2(int(prm(0u)), int(prm(1u)));
  float radius = prm(2u);
  ivec2 px = ivec2(gl_FragCoord.xy);
  float d = depthAt(px);
  if (d >= 1.0) { outAO = 1.0; return; }
  vec3 cam = S[4].xyz;
  vec3 p = worldAt(px, d);
  float dr = depthAt(px + ivec2(1, 0)), dl = depthAt(px - ivec2(1, 0)), du = depthAt(px - ivec2(0, 1)), dd = depthAt(px + ivec2(0, 1));
  vec3 ex = abs(dr - d) < abs(d - dl) ? worldAt(px + ivec2(1, 0), dr) - p : p - worldAt(px - ivec2(1, 0), dl);
  vec3 ey = abs(dd - d) < abs(d - du) ? worldAt(px + ivec2(0, 1), dd) - p : p - worldAt(px - ivec2(0, 1), du);
  vec3 N = normalize(cross(ex, ey));
  if (dot(N, cam - p) < 0.0) N = -N;
  vec3 T = normalize(cross(N, abs(N.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0)));
  vec3 B = cross(N, T);
  float phi = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) * 6.2831853;
  mat4 VP = mat4(S[0], S[1], S[2], S[3]);
  float dp = distance(cam, p);
  float bias = 0.01 + 0.05 * radius;
  float occ = 0.0;
  const int kN = 12;
  for (int i = 0; i < kN; ++i) {
    float s = (float(i) + 0.5) / float(kN);
    float t = float(i) * 2.39996323 + phi;
    float z = 0.25 + 0.75 * fract(s * 7.0 + 0.37);   // elevation above the surface
    float r = sqrt(1.0 - z * z);
    vec3 dir = T * (r * cos(t)) + B * (r * sin(t)) + N * z;
    vec3 sp = p + dir * (radius * mix(0.1, 1.0, s * s));
    vec4 c = VP * vec4(sp, 1.0);
    if (c.w <= 1e-4) continue;
    vec2 uv = vec2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) continue;
    ivec2 q = ivec2(uv * vec2(isize));
    float d2 = depthAt(q);
    if (d2 >= 1.0) continue;
    float dscene = distance(cam, worldAt(q, d2));
    float dsample = distance(cam, sp);
    if (dscene < dsample - bias) occ += smoothstep(0.0, 1.0, radius / max(abs(dp - dscene), 1e-4));
  }
  outAO = clamp(1.0 - occ / float(kN), 0.0, 1.0);
}
