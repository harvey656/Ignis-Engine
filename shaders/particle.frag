#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Particle sprite: texture (or a soft dot) x particle colour, flipbook with frame blending, soft-particle fade against the scene depth.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  vec3 right; float nearP;
  vec3 up; float farP;
  uvec4 tex;
  float softD, stretchSpeed, stretchLen; uint flags;
  vec4 pad0, pad1;
} pc;
layout(location = 0) in vec2 vUV;
layout(location = 1) in vec4 vColor;
layout(location = 2) flat in float vFrame;
layout(location = 3) in vec3 vWorld;
layout(location = 0) out vec4 outColor;
float linearDepth(float z) { return (pc.flags & 1u) != 0u ? pc.nearP + z * (pc.farP - pc.nearP) : pc.nearP * pc.farP / (pc.farP - z * (pc.farP - pc.nearP)); }
vec4 sprite() {
  if (pc.tex.x == 0xFFFFFFFFu) {
    vec2 p = vUV * 2.0 - 1.0;
    float d = (pc.flags & 16u) != 0u ? p.x * p.x : dot(p, p);  // ribbons: fade across the width only
    float a = d >= 1.0 ? 0.0 : (1.0 - d) * (1.0 - d);
    return vec4(1.0, 1.0, 1.0, a);
  }
  uint cols = max(pc.tex.z, 1u), rows = max(pc.tex.w, 1u), n = cols * rows;
  if (n <= 1u) return texture(textures[nonuniformEXT(pc.tex.x)], vUV);
  float f0 = floor(vFrame);
  float t = vFrame - f0;
  uint a = uint(max(f0, 0.0)) % n, b = (a + 1u) % n;
  vec2 cell = 1.0 / vec2(cols, rows);
  vec4 ca = texture(textures[nonuniformEXT(pc.tex.x)], (vUV + vec2(a % cols, a / cols)) * cell);
  if (t <= 0.0) return ca;
  vec4 cb = texture(textures[nonuniformEXT(pc.tex.x)], (vUV + vec2(b % cols, b / cols)) * cell);
  return mix(ca, cb, t);
}

// ---- lit particles: the quad is shaded as a sphere facing the camera (scene block layout: render/scene_view.h, same lights and ambient as mesh.frag, no shadows) ----
const float PI = 3.14159265359;
const uint kCamera = 4u, kCameraFwd = 5u, kEnvTop = 6u, kEnvHorizon = 7u, kEnvGround = 8u, kCounts = 9u, kEnvParams = 12u, kEnvSH = 13u, kLights = 84u, kLightStride = 4u;
float shc(uint i, uint c) { uint k = 3u * i + c; return S[kEnvSH + (k >> 2)][k & 3u]; }
vec3 shCoef(uint i) { return vec3(shc(i, 0u), shc(i, 1u), shc(i, 2u)); }
vec3 shIrradiance(vec3 n) {
  return shCoef(0u) * 0.282095 + shCoef(1u) * (0.488603 * n.y) + shCoef(2u) * (0.488603 * n.z) + shCoef(3u) * (0.488603 * n.x) +
         shCoef(4u) * (1.092548 * n.x * n.y) + shCoef(5u) * (1.092548 * n.y * n.z) + shCoef(6u) * (0.315392 * (3.0 * n.z * n.z - 1.0)) +
         shCoef(7u) * (1.092548 * n.x * n.z) + shCoef(8u) * (0.546274 * (n.x * n.x - n.y * n.y));
}
vec3 ambientLight(vec3 n) {
  if ((floatBitsToUint(S[kEnvParams]).w & 1u) != 0u) {
    float rot = S[kEnvParams].z, c = cos(rot), s = sin(rot);
    return max(shIrradiance(vec3(c * n.x - s * n.z, n.y, s * n.x + c * n.z)), vec3(0.0));
  }
  float t = clamp(n.y, -1.0, 1.0);
  return t >= 0.0 ? mix(S[kEnvHorizon].rgb, S[kEnvTop].rgb, sqrt(t)) : mix(S[kEnvHorizon].rgb, S[kEnvGround].rgb, sqrt(-t));
}
vec3 shade(vec3 albedo, vec2 uv) {
  vec2 p = uv * 2.0 - 1.0;
  p.y = -p.y;
  float r2 = min(dot(p, p), 1.0);
  vec3 V = (pc.flags & 1u) != 0u ? -S[kCameraFwd].xyz : normalize(S[kCamera].xyz - vWorld);
  vec3 N = normalize(pc.right * p.x + pc.up * p.y + V * sqrt(1.0 - r2));
  vec3 Lo = vec3(0.0);
  uint count = floatBitsToUint(S[kCounts].x);
  for (uint i = 0u; i < count; ++i) {
    uint lb = kLights + i * kLightStride;
    vec4 l0 = S[lb], l1 = S[lb + 1u], l2 = S[lb + 2u], l3 = S[lb + 3u];
    uint type = uint(l1.w + 0.5);
    vec3 L;
    float att = 1.0;
    if (type == 0u) {
      L = -l1.xyz;
    } else {
      vec3 d = l0.xyz - vWorld;
      float dist2 = max(dot(d, d), 1e-4);
      L = d * inversesqrt(dist2);
      att = 1.0 / dist2;
      if (l0.w > 0.0) { float r = dist2 / (l0.w * l0.w); float w = clamp(1.0 - r * r, 0.0, 1.0); att *= w * w; }
      if (type == 2u) { float cd = dot(l1.xyz, -L); float s = clamp(cd * l3.x + l3.y, 0.0, 1.0); att *= s * s; }
    }
    float nl = clamp((dot(N, L) + 0.5) / 1.5, 0.0, 1.0);  // wrapped diffuse: soft volumes do not go black on their far side
    Lo += l2.rgb * (att * nl);
  }
  return albedo * (Lo / PI + ambientLight(N));
}
void main() {
  vec4 c = sprite() * vColor;
  if ((pc.flags & 8u) != 0u) c.rgb = shade(c.rgb, vUV);
  float fade = 1.0;
  if (pc.softD > 0.0 && pc.tex.y != 0xFFFFFFFFu) {
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(textures[nonuniformEXT(pc.tex.y)], 0));
    float scene = texture(textures[nonuniformEXT(pc.tex.y)], uv).r;
    fade = clamp((linearDepth(scene) - linearDepth(gl_FragCoord.z)) / pc.softD, 0.0, 1.0);
  }
  outColor = (pc.flags & 2u) != 0u ? c * fade : vec4(c.rgb, c.a * fade);
}
