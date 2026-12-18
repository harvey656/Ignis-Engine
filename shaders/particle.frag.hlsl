// Particle sprite: texture (or a soft dot) x particle colour, flipbook with frame blending, soft-particle fade against the scene depth.
#include "ignis.hlsli"
#include "gi.hlsli"
struct ParticlePC {
  float3 right; float nearP;
  float3 up; float farP;
  uint4 tex;                    // sprite slot, depth slot, columns, rows
  float softD, stretchSpeed, stretchLen; uint flags;
  float4 pad0, pad1;
};
IG_PUSH(ParticlePC, pc);
static float2 vUV;
static float vFrame;
static float3 vWorld;
float linearDepth(float z) { return (pc.flags & 1u) != 0u ? pc.nearP + z * (pc.farP - pc.nearP) : pc.nearP * pc.farP / (pc.farP - z * (pc.farP - pc.nearP)); }
float4 sprite() {
  if (pc.tex.x == 0xFFFFFFFFu) {
    float2 p = vUV * 2.0 - 1.0;
    float d = (pc.flags & 16u) != 0u ? p.x * p.x : dot(p, p);  // ribbons: fade across the width only
    float a = d >= 1.0 ? 0.0 : (1.0 - d) * (1.0 - d);
    return float4(1.0, 1.0, 1.0, a);
  }
  uint cols = max(pc.tex.z, 1u), rows = max(pc.tex.w, 1u), n = cols * rows;
  if (n <= 1u) return tex_sample(pc.tex.x, vUV);
  float f0 = floor(vFrame);
  float t = vFrame - f0;
  uint a = uint(max(f0, 0.0)) % n, b = (a + 1u) % n;
  float2 cell = 1.0 / float2(cols, rows);
  float4 ca = tex_sample(pc.tex.x, (vUV + float2(a % cols, a / cols)) * cell);
  if (t <= 0.0) return ca;
  float4 cb = tex_sample(pc.tex.x, (vUV + float2(b % cols, b / cols)) * cell);
  return lerp(ca, cb, t);
}

// ---- lit particles: the quad is shaded as a sphere facing the camera (scene block layout: render/scene_view.h, same lights and ambient as mesh.frag, no shadows) ----
static const uint kCamera = 4u, kCameraFwd = 5u, kEnvTop = 6u, kEnvHorizon = 7u, kEnvGround = 8u, kCounts = 9u, kEnvParams = 12u, kEnvSH = 13u, kLights = 84u, kLightStride = 4u;
float shc(uint i, uint c) { uint k = 3u * i + c; return S(kEnvSH + (k >> 2))[k & 3u]; }
float3 shCoef(uint i) { return float3(shc(i, 0u), shc(i, 1u), shc(i, 2u)); }
float3 shIrradiance(float3 n) {
  return shCoef(0u) * 0.282095 + shCoef(1u) * (0.488603 * n.y) + shCoef(2u) * (0.488603 * n.z) + shCoef(3u) * (0.488603 * n.x) +
         shCoef(4u) * (1.092548 * n.x * n.y) + shCoef(5u) * (1.092548 * n.y * n.z) + shCoef(6u) * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
         shCoef(7u) * (1.092548 * n.x * n.z) + shCoef(8u) * (0.546274 * (n.x * n.x - n.y * n.y));
}
float3 ambientLight(float3 n) {
  if ((asuint(S(kEnvParams)).w & 1u) != 0u) {
    float rot = S(kEnvParams).z, c = cos(rot), s = sin(rot);
    return max(shIrradiance(float3(c * n.x - s * n.z, n.y, s * n.x + c * n.z)), ((float3)(0.0)));
  }
  float t = clamp(n.y, -1.0, 1.0);
  return t >= 0.0 ? lerp(S(kEnvHorizon).rgb, S(kEnvTop).rgb, sqrt(t)) : lerp(S(kEnvHorizon).rgb, S(kEnvGround).rgb, sqrt(-t));
}
float3 shade(float3 albedo, float2 uv) {
  float2 p = uv * 2.0 - 1.0;
  p.y = -p.y;
  float r2 = min(dot(p, p), 1.0);
  float3 V = (pc.flags & 1u) != 0u ? -S(kCameraFwd).xyz : normalize(S(kCamera).xyz - vWorld);
  float3 N = normalize(pc.right * p.x + pc.up * p.y + V * sqrt(1.0 - r2));
  float3 Lo = ((float3)(0.0));
  uint count = asuint(S(kCounts).x);
  for (uint i = 0u; i < count; ++i) {
    uint lb = kLights + i * kLightStride;
    float4 l0 = S(lb), l1 = S(lb + 1u), l2 = S(lb + 2u), l3 = S(lb + 3u);
    uint type = uint(l1.w + 0.5);
    float3 L;
    float att = 1.0;
    if (type == 0u) {
      L = -l1.xyz;
    } else {
      float3 d = l0.xyz - vWorld;
      float dist2 = max(dot(d, d), 1e-4);
      L = d * rsqrt(dist2);
      att = 1.0 / dist2;
      if (l0.w > 0.0) { float r = dist2 / (l0.w * l0.w); float w = clamp(1.0 - r * r, 0.0, 1.0); att *= w * w; }
      if (type == 2u) { float cd = dot(l1.xyz, -L); float s = clamp(cd * l3.x + l3.y, 0.0, 1.0); att *= s * s; }
    }
    float nl = clamp((dot(N, L) + 0.5) / 1.5, 0.0, 1.0);  // wrapped diffuse: soft volumes do not go black on their far side
    Lo += l2.rgb * (att * nl);
  }
  float giCover;
  float3 amb = ambientLight(N);
  float3 gi = giIrradiance(vWorld, N, -V, giCover);
  return albedo * (Lo / PI + lerp(amb, gi, giCover));
}
float4 main(float4 fragCoord : SV_Position, IG_LOC(0) float2 iUV : TEXCOORD0, IG_LOC(1) float4 vColor : COLOR0,
            IG_LOC(2) nointerpolation float iFrame : TEXCOORD1, IG_LOC(3) float3 iWorld : TEXCOORD2) : SV_Target {
  vUV = iUV;
  vFrame = iFrame;
  vWorld = iWorld;
  float4 c = sprite() * vColor;
  if ((pc.flags & 8u) != 0u) c.rgb = shade(c.rgb, vUV);
  float fade = 1.0;
  if (pc.softD > 0.0 && pc.tex.y != 0xFFFFFFFFu) {
    float2 uv = fragCoord.xy / ((float2)(tex_size(pc.tex.y, 0)));
    float scene = tex_sample(pc.tex.y, uv).r;
    fade = clamp((linearDepth(scene) - linearDepth(fragCoord.z)) / pc.softD, 0.0, 1.0);
  }
  return (pc.flags & 2u) != 0u ? c * fade : float4(c.rgb, c.a * fade);
}
