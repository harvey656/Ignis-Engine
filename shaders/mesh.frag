#version 450
#extension GL_EXT_nonuniform_qualifier : require
// Forward PBR fragment stage (metallic-roughness, GGX). Lights, materials and the procedural sky come from the scene block
// (layout: render/scene_view.h, namespace sceneblock). Output is linear HDR; a later pass tone-maps it.
layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 1, binding = 0, std430) readonly buffer Scene { vec4 S[]; };
layout(push_constant) uniform PC {
  float model[12];
  float nm[9];
  uint material;
  uint pad0, pad1;
} pc;
layout(location = 0) in vec3 vWorld;
layout(location = 1) in vec3 vNormal;
layout(location = 2) in vec2 vUV;
layout(location = 0) out vec4 outColor;

const float PI = 3.14159265359;
const uint kCamera = 4u, kEnvTop = 5u, kEnvHorizon = 6u, kEnvGround = 7u, kShadowVP = 8u, kCounts = 12u, kShadowParams = 13u,
           kLights = 14u, kLightStride = 4u, kMaterials = 80u, kMaterialStride = 5u;

vec3 sky(vec3 d, float rough) {
  float t = clamp(d.y, -1.0, 1.0);
  vec3 g = t >= 0.0 ? mix(S[kEnvHorizon].rgb, S[kEnvTop].rgb, sqrt(t)) : mix(S[kEnvHorizon].rgb, S[kEnvGround].rgb, sqrt(-t));
  vec3 avg = (S[kEnvTop].rgb + S[kEnvHorizon].rgb + S[kEnvGround].rgb) * (1.0 / 3.0);
  return mix(g, avg, rough * rough);
}

float shadow(vec3 P, vec3 N, float ndl) {
  uint slot = floatBitsToUint(S[kCounts].y);
  if (slot == 0xFFFFFFFFu) return 1.0;
  vec4 sp = S[kShadowParams];
  vec3 Po = P + N * (sp.z * (1.0 - clamp(ndl, 0.0, 1.0) + 0.25));
  vec4 c = mat4(S[kShadowVP], S[kShadowVP + 1u], S[kShadowVP + 2u], S[kShadowVP + 3u]) * vec4(Po, 1.0);
  vec3 ndc = c.xyz / c.w;
  vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
  if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0 || ndc.z > 1.0) return 1.0;
  int size = int(sp.w);
  ivec2 base = ivec2(uv * sp.w);
  float lit = 0.0;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) {
      ivec2 p = clamp(base + ivec2(x, y), ivec2(0), ivec2(size - 1));
      float d = texelFetch(textures[nonuniformEXT(slot)], p, 0).r;
      lit += (ndc.z - sp.y <= d) ? 1.0 : 0.0;
    }
  return lit / 9.0;
}

float distGGX(float nh, float a) { float a2 = a * a; float d = nh * nh * (a2 - 1.0) + 1.0; return a2 / (PI * d * d); }
float visSmith(float nv, float nl, float a) {  // height-correlated, already divided by 4 nv nl
  float a2 = a * a;
  float gv = nl * sqrt(nv * nv * (1.0 - a2) + a2);
  float gl = nv * sqrt(nl * nl * (1.0 - a2) + a2);
  return 0.5 / max(gv + gl, 1e-5);
}
vec3 fresnel(vec3 f0, float vh) { return f0 + (1.0 - f0) * pow(clamp(1.0 - vh, 0.0, 1.0), 5.0); }

void main() {
  uint mb = kMaterials + pc.material * kMaterialStride;
  vec4 baseF = S[mb];
  vec4 emisN = S[mb + 1u];
  vec4 mrc = S[mb + 2u];
  uvec4 tex = floatBitsToUint(S[mb + 3u]);
  uvec4 tex2 = floatBitsToUint(S[mb + 4u]);
  uint flags = tex2.y;

  // derivatives first: they are undefined once neighbouring lanes have discarded
  vec3 dp1 = dFdx(vWorld), dp2 = dFdy(vWorld);
  vec2 du1 = dFdx(vUV), du2 = dFdy(vUV);
  vec4 base = baseF * texture(textures[nonuniformEXT(tex.x)], vUV);
  if ((flags & 1u) != 0u && base.a < mrc.z) discard;
  if ((flags & 2u) != 0u) { outColor = base; return; }

  vec3 N = normalize(vNormal);
  if (!gl_FrontFacing) N = -N;
  if ((flags & 4u) != 0u) {
    float det = du1.x * du2.y - du2.x * du1.y;
    if (abs(det) > 1e-20) {
      vec3 T = (dp1 * du2.y - dp2 * du1.y) / det;
      T = normalize(T - N * dot(N, T));
      vec3 B = cross(N, T);
      vec3 tn = texture(textures[nonuniformEXT(tex.z)], vUV).xyz * 2.0 - 1.0;
      tn.xy *= emisN.w;
      N = normalize(mat3(T, B, N) * tn);
    }
  }
  vec3 mr = texture(textures[nonuniformEXT(tex.y)], vUV).rgb;
  float metallic = clamp(mrc.x * mr.b, 0.0, 1.0);
  float rough = clamp(mrc.y * mr.g, 0.045, 1.0);
  float ao = 1.0 + mrc.w * (texture(textures[nonuniformEXT(tex.w)], vUV).r - 1.0);
  vec3 emissive = emisN.rgb * texture(textures[nonuniformEXT(tex2.x)], vUV).rgb;

  vec3 V = normalize(S[kCamera].xyz - vWorld);
  float nv = max(dot(N, V), 1e-4);
  vec3 f0 = mix(vec3(0.04), base.rgb, metallic);
  vec3 diffuseColor = base.rgb * (1.0 - metallic);
  float a = rough * rough;

  vec3 Lo = vec3(0.0);
  uint count = floatBitsToUint(S[kCounts].x);
  uint shadowLight = floatBitsToUint(S[kCounts].z);
  bool haveShadow = floatBitsToUint(S[kCounts].y) != 0xFFFFFFFFu;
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
    float nl = dot(N, L);
    if (nl <= 0.0 || att <= 0.0) continue;
    vec3 H = normalize(L + V);
    float nh = max(dot(N, H), 0.0), vh = max(dot(V, H), 0.0);
    vec3 F = fresnel(f0, vh);
    vec3 spec = F * (distGGX(nh, a) * visSmith(nv, nl, a));
    vec3 diff = (1.0 - F) * diffuseColor / PI;
    float sh = (haveShadow && i == shadowLight) ? shadow(vWorld, N, nl) : 1.0;
    Lo += (diff + spec) * l2.rgb * (att * nl * sh);
  }

  // ambient: procedural sky as diffuse irradiance + split-sum specular (Karis' analytic environment BRDF)
  vec3 R = reflect(-V, N);
  const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022), c1 = vec4(1.0, 0.0425, 1.04, -0.04);
  vec4 r = rough * c0 + c1;
  float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
  vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
  vec3 ambient = diffuseColor * sky(N, 1.0) * ao + sky(R, rough) * (f0 * AB.x + AB.y) * ao;

  outColor = vec4(Lo + ambient + emissive, base.a);
}
