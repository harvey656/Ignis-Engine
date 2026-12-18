// Shared declarations for the engine's HLSL shaders (docs/SHADERS.md): the bindless resource model of both backends, push constants,
// and GLSL-compatible helpers. Compiled by DXC to SPIR-V (IGNIS_SPIRV) for Vulkan and to DXIL (IGNIS_DXIL) for Direct3D 12.
#ifndef IGNIS_HLSLI
#define IGNIS_HLSLI

#if IGNIS_SPIRV
#define IG_BIND(b, s) [[vk::binding(b, s)]]
#define IG_LOC(n) [[vk::location(n)]]
#else
#define IG_BIND(b, s)
#define IG_LOC(n)
#endif

static const float PI = 3.14159265359;
#define IG_MAX_TEXTURES 4096   // the bindless capacity of both backends (vk_backend.cpp, d3d12_backend.cpp)
#define IG_MAX_BUFFERS 4096

// ---- textures: set 0 binding 0 (Vulkan: combined image samplers, each with its slot's sampler; D3D12: t0..t4095 space0 + s0..s2) ----
#if IGNIS_SPIRV
// a sized array: DXC v1.10 emits invalid SPIR-V for an unbounded array of vk::SampledTexture2D (no RuntimeDescriptorArray capability)
IG_BIND(0, 0) vk::SampledTexture2D<float4> gTextures[IG_MAX_TEXTURES];
#define IG_TEX(i) gTextures[NonUniformResourceIndex(i)]
float4 tex_sample(uint i, float2 uv) { return IG_TEX(i).Sample(uv); }
float4 tex_level(uint i, float2 uv, float lod) { return IG_TEX(i).SampleLevel(uv, lod); }
float4 tex_grad(uint i, float2 uv, float2 dx, float2 dy) { return IG_TEX(i).SampleGrad(uv, dx, dy); }
float4 tex_bias(uint i, float2 uv, float bias) { return IG_TEX(i).SampleBias(uv, bias); }
// Vulkan: the slot's own sampler already has the right addressing; these exist for D3D12, which picks the sampler per call.
float4 tex_wrap(uint i, float2 uv, uint wrap) { return tex_sample(i, uv); }
float4 tex_level_rep(uint i, float2 uv, float lod) { return tex_level(i, uv, lod); }
float4 tex_grad_rep(uint i, float2 uv, float2 dx, float2 dy) { return tex_grad(i, uv, dx, dy); }
#else
Texture2D<float4> gTextures[IG_MAX_TEXTURES] : register(t0, space0);
SamplerState sClamp : register(s0);
SamplerState sRepeat : register(s1);
SamplerState sMirror : register(s2);
#define IG_TEX(i) gTextures[NonUniformResourceIndex(i)]
// D3D12 has three static samplers, chosen per call: the plain helpers clamp (render targets, LUTs, UI, sprites), the _rep ones repeat
// (environment maps, tiling layers), and tex_wrap follows a material's wrap mode (0 repeat, 1 clamp, 2 mirror).
float4 tex_sample(uint i, float2 uv) { return IG_TEX(i).Sample(sClamp, uv); }
float4 tex_level(uint i, float2 uv, float lod) { return IG_TEX(i).SampleLevel(sClamp, uv, lod); }
float4 tex_grad(uint i, float2 uv, float2 dx, float2 dy) { return IG_TEX(i).SampleGrad(sClamp, uv, dx, dy); }
float4 tex_bias(uint i, float2 uv, float bias) { return IG_TEX(i).SampleBias(sClamp, uv, bias); }
float4 tex_wrap(uint i, float2 uv, uint wrap) {
  if (wrap == 1u) return IG_TEX(i).Sample(sClamp, uv);
  if (wrap == 2u) return IG_TEX(i).Sample(sMirror, uv);
  return IG_TEX(i).Sample(sRepeat, uv);
}
float4 tex_level_rep(uint i, float2 uv, float lod) { return IG_TEX(i).SampleLevel(sRepeat, uv, lod); }
float4 tex_grad_rep(uint i, float2 uv, float2 dx, float2 dy) { return IG_TEX(i).SampleGrad(sRepeat, uv, dx, dy); }
#endif
float4 tex_load(uint i, int2 p, int lod = 0) { return IG_TEX(i).Load(int3(p, lod)); }
int2 tex_size(uint i, uint lod = 0) {
  uint w, h, levels;
  IG_TEX(i).GetDimensions(lod, w, h, levels);
  return int2(w, h);
}
int tex_levels(uint i) {
  uint w, h, levels;
  IG_TEX(i).GetDimensions(0, w, h, levels);
  return int(levels);
}

// ---- storage buffers: set 0 binding 1 (D3D12: u0..u4095 space1) ----
#if IGNIS_SPIRV
IG_BIND(1, 0) RWByteAddressBuffer gBuf[];
#else
RWByteAddressBuffer gBuf[IG_MAX_BUFFERS] : register(u0, space1);   // sized: the root signature's table is (an unbounded array would not fit it)
#endif
#define IG_BUF(i) gBuf[NonUniformResourceIndex(i)]
uint buf_u(uint b, uint i) { return IG_BUF(b).Load(i * 4); }
float buf_f(uint b, uint i) { return asfloat(IG_BUF(b).Load(i * 4)); }
void buf_set_u(uint b, uint i, uint v) { IG_BUF(b).Store(i * 4, v); }
void buf_set_f(uint b, uint i, float v) { IG_BUF(b).Store(i * 4, asuint(v)); }

// ---- the scene block: set 1 binding 0, float4 records (layout: render/scene_view.h, namespace sceneblock) ----
IG_BIND(0, 1) ByteAddressBuffer gScene : register(t0, space1);
float4 S(uint i) { return asfloat(gScene.Load4(i * 16)); }
uint4 Su(uint i) { return gScene.Load4(i * 16); }

// ---- push constants: one block per shader, IG_PUSH(Struct, name); (D3D12: root constants at b0) ----
#if IGNIS_SPIRV
#define IG_PUSH(T, name) [[vk::push_constant]] T name
#else
#define IG_PUSH(T, name) ConstantBuffer<T> name : register(b0)
#endif
// The common post-process block: 24 words, read as words, floats or packed in float4s.
struct PCWords { uint4 w[6]; };
#define PCU(pc, i) ((pc).w[(i) >> 2][(i) & 3])
#define PCF(pc, i) asfloat(PCU(pc, i))

// ---- GLSL-compatible helpers ----
float gmod(float x, float y) { return x - y * floor(x / y); }
float2 gmod(float2 x, float2 y) { return x - y * floor(x / y); }
float3 gmod(float3 x, float3 y) { return x - y * floor(x / y); }
float4 gmod(float4 x, float4 y) { return x - y * floor(x / y); }
// mat4(c0, c1, c2, c3) * v with columns c0..c3
float4 mulc(float4 c0, float4 c1, float4 c2, float4 c3, float4 v) { return c0 * v.x + c1 * v.y + c2 * v.z + c3 * v.w; }

#endif
