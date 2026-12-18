// Screen-space ambient occlusion from the clip-depth pre-pass. Constants: tex[0] depth; p0,p1 target size, p2 world radius (m).
#include "ignis.hlsli"
IG_PUSH(PCWords, pc);
float prm(uint i) { return PCF(pc, 8u + i); }
static int2 isize;
float depthAt(int2 p) { return tex_load(PCU(pc, 0), clamp(p, int2(0, 0), isize - 1)).r; }
float3 worldAt(int2 p, float d) {
  float2 uv = (float2(p) + 0.5) / float2(isize);
  float4 w = mulc(S(20), S(21), S(22), S(23), float4(uv.x * 2.0 - 1.0, 1.0 - 2.0 * uv.y, d, 1.0));
  return w.xyz / w.w;
}
float main(float4 frag : SV_Position) : SV_Target {
  isize = int2(int(prm(0u)), int(prm(1u)));
  float radius = prm(2u);
  int2 px = int2(frag.xy);
  float d = depthAt(px);
  if (d >= 1.0) return 1.0;
  float3 cam = S(4).xyz;
  float3 p = worldAt(px, d);
  float dr = depthAt(px + int2(1, 0)), dl = depthAt(px - int2(1, 0)), du = depthAt(px - int2(0, 1)), dd = depthAt(px + int2(0, 1));
  float3 ex = abs(dr - d) < abs(d - dl) ? worldAt(px + int2(1, 0), dr) - p : p - worldAt(px - int2(1, 0), dl);
  float3 ey = abs(dd - d) < abs(d - du) ? worldAt(px + int2(0, 1), dd) - p : p - worldAt(px - int2(0, 1), du);
  float3 N = normalize(cross(ex, ey));
  if (dot(N, cam - p) < 0.0) N = -N;
  float3 T = normalize(cross(N, abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
  float3 B = cross(N, T);
  float phi = frac(52.9829189 * frac(dot(frag.xy, float2(0.06711056, 0.00583715)))) * 6.2831853;
  float dp = distance(cam, p);
  float bias = 0.01 + 0.05 * radius;
  float occ = 0.0;
  const int kN = 12;
  for (int i = 0; i < kN; ++i) {
    float s = (float(i) + 0.5) / float(kN);
    float t = float(i) * 2.39996323 + phi;
    float z = 0.25 + 0.75 * frac(s * 7.0 + 0.37);   // elevation above the surface
    float r = sqrt(1.0 - z * z);
    float3 dir = T * (r * cos(t)) + B * (r * sin(t)) + N * z;
    float3 sp = p + dir * (radius * lerp(0.1, 1.0, s * s));
    float4 c = mulc(S(0), S(1), S(2), S(3), float4(sp, 1.0));
    if (c.w <= 1e-4) continue;
    float2 uv = float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x >= 1.0 || uv.y >= 1.0) continue;
    int2 q = int2(uv * float2(isize));
    float d2 = depthAt(q);
    if (d2 >= 1.0) continue;
    float dscene = distance(cam, worldAt(q, d2));
    float dsample = distance(cam, sp);
    if (dscene < dsample - bias) occ += smoothstep(0.0, 1.0, radius / max(abs(dp - dscene), 1e-4));
  }
  return saturate(1.0 - occ / float(kN));
}
