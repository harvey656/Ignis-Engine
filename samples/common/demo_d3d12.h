// D3D12 counterparts of demo_renderer.h / compute_ops.h: the same render graphs, HLSL (SM 5.1) shaders compiled
// at startup. Resource binding convention is the backend's universal root signature (see BindTable).
#pragma once
#include "render/d3d12/d3d12_backend.h"
#include "render/render_graph.h"

namespace ignis {

namespace hlsl {

inline const char* kCommon = R"(
Texture2D<float4> gTex : register(t0);
ByteAddressBuffer gIn : register(t1);
RWByteAddressBuffer gOut : register(u0);
SamplerState gSamp : register(s0);
cbuffer C : register(b0) { uint4 gC; };
)";

inline const char* kTriangle = R"(
struct VOut { float4 pos : SV_Position; float3 col : COLOR; };
VOut VSMain(uint id : SV_VertexID) {
  static const float2 p[3] = { float2(0.0, 0.6), float2(0.6, -0.6), float2(-0.6, -0.6) };
  static const float3 c[3] = { float3(4.0, 0.4, 0.2), float3(0.2, 3.0, 0.4), float3(0.3, 0.4, 5.0) };
  VOut o; o.pos = float4(p[id], 0.0, 1.0); o.col = c[id]; return o;
}
float4 PSMain(VOut i) : SV_Target { return float4(i.col, 1.0); }
)";

inline const char* kTonemap = R"(
struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VOut VSMain(uint id : SV_VertexID) {
  float2 uv = float2((id << 1) & 2, id & 2);
  VOut o; o.uv = uv; o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); return o;
}
float3 aces(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }
float4 PSMain(VOut i) : SV_Target { return float4(aces(gTex.Sample(gSamp, i.uv).rgb), 1.0); }
)";

inline const char* kOps = R"(
[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  uint i = id.x;
  if (i >= gC.y) return;
  if (gC.x == 0)      gOut.Store(i * 4, i * 3 + 7);
  else if (gC.x == 1) gOut.Store(i * 4, gIn.Load(i * 4) * 2);
  else                gOut.Store(i * 4, gIn.Load(i * 4) + 1);
}
)";

inline const char* kProbe = R"(
[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) { gOut.Store(0, asuint(gTex.Load(int3(0, 0, 0)).r)); }
)";

inline const char* kParticlesSim = R"(
[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  uint i = id.x;
  if (i >= gC.y) return;
  float t = float(i) / float(gC.y);
  float a = t * 40.0 + asfloat(gC.x);
  float r = 0.15 + 0.7 * t;
  gOut.Store4(i * 16, asuint(float4(r * cos(a), r * sin(a), 0.0, t)));
}
)";

inline const char* kParticlesDraw = R"(
struct VOut { float4 pos : SV_Position; float3 col : COLOR; };
VOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
  static const float2 corner[6] = { float2(-1,-1), float2(1,-1), float2(-1,1), float2(-1,1), float2(1,-1), float2(1,1) };
  float4 p = asfloat(gIn.Load4(iid * 16));
  float2 half_px = asfloat(gC.xy);                      // 1.5 px in NDC
  VOut o;
  o.pos = float4(p.xy + corner[vid] * half_px, 0.0, 1.0);
  o.col = lerp(float3(0.2, 0.6, 2.0), float3(2.0, 1.2, 0.3), p.w) * 0.6;
  return o;
}
float4 PSMain(VOut i) : SV_Target { return float4(i.col, 1.0); }
)";

// Bindless: matches the backend's bindless root signature (tables at t0/space0 and u0/space1, 8 root constants at b0).
// Buffers are UAV views, so passes using them declare StorageWrite. SM 5.1 is required for register spaces.
inline const char* kBindless = R"(
Texture2D<float4> gTextures[4096] : register(t0, space0);
RWByteAddressBuffer gBufs[4096] : register(u0, space1);
cbuffer PC : register(b0) { uint pcA; uint pcB; uint pcDst; uint pcTex; uint pcCount; };
[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
  uint i = id.x;
  if (i < pcCount)
    gBufs[NonUniformResourceIndex(pcDst)].Store(i * 4, gBufs[NonUniformResourceIndex(pcA)].Load(i * 4) + gBufs[NonUniformResourceIndex(pcB)].Load(i * 4));
  if (i == 0) {
    float4 t = gTextures[NonUniformResourceIndex(pcTex)].Load(int3(0, 0, 0));
    gBufs[NonUniformResourceIndex(pcDst)].Store4(pcCount * 4, asuint(t));
  }
}
)";

}  // namespace hlsl

class D3D12Pipelines {
public:
  static ComPtr<ID3D12PipelineState> graphics(D3D12Backend& be, const wchar_t* name, const char* src, DXGI_FORMAT rtv, bool additive = false) {
    std::string full = std::string(hlsl::kCommon) + src;
    auto vs = D3D12Backend::compile_hlsl(full.c_str(), "VSMain", "vs_5_1");
    auto ps = D3D12Backend::compile_hlsl(full.c_str(), "PSMain", "ps_5_1");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature = be.root_signature();
    d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
    D3D12_RENDER_TARGET_BLEND_DESC bd{};
    bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    bd.LogicOp = D3D12_LOGIC_OP_NOOP;
    if (additive) {
      bd.BlendEnable = TRUE;
      bd.SrcBlend = bd.DestBlend = bd.SrcBlendAlpha = bd.DestBlendAlpha = D3D12_BLEND_ONE;
      bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    } else {
      bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
      bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
      bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    d.BlendState.RenderTarget[0] = bd;
    d.SampleMask = UINT_MAX;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = rtv;
    d.SampleDesc = {1, 0};
    ComPtr<ID3D12PipelineState> pso;
    return be.create_graphics_pso(name, d);  // goes through the pipeline library when available
  }
  static ComPtr<ID3D12PipelineState> compute(D3D12Backend& be, const wchar_t* name, const char* src, ID3D12RootSignature* root = nullptr) {
    std::string full = std::string(hlsl::kCommon) + src;
    auto cs = D3D12Backend::compile_hlsl(full.c_str(), "CSMain", "cs_5_1");
    D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
    d.pRootSignature = root ? root : be.root_signature();
    d.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    return be.create_compute_pso(name, d);
  }
};

// Compute helper for tests: ops (generate / double / increment) over raw buffers.
class D3D12ComputeOps {
public:
  explicit D3D12ComputeOps(D3D12Backend& be) : pso_(D3D12Pipelines::compute(be, L"ops", hlsl::kOps)), probe_(D3D12Pipelines::compute(be, L"probe", hlsl::kProbe)) {}
  // mode 0: out[i] = i*3+7   1: out = in*2   2: out = in+1
  void dispatch(D3D12Backend& be, uint32_t mode, D3D12BufferRef in, D3D12BufferRef out, uint32_t count) {
    BindTable t = be.new_bind_table();
    if (in.resource != out.resource) be.set_srv(t, 1, in);
    be.set_uav(t, 0, out);
    be.bind_compute(t);
    auto* c = be.cmd();
    c->SetPipelineState(pso_.Get());
    uint32_t k[4] = {mode, count, 0, 0};
    c->SetComputeRoot32BitConstants(1, 4, k, 0);
    c->Dispatch((count + 63) / 64, 1, 1);
  }
  // out[0] = bits of image(0,0).r
  void probe(D3D12Backend& be, D3D12ImageRef img, D3D12BufferRef out) {
    BindTable t = be.new_bind_table();
    be.set_srv(t, 0, img);
    be.set_uav(t, 0, out);
    be.bind_compute(t);
    auto* c = be.cmd();
    c->SetPipelineState(probe_.Get());
    c->Dispatch(1, 1, 1);
  }

private:
  ComPtr<ID3D12PipelineState> pso_, probe_;
};

// Bindless demo: dst[i] = a[i] + b[i]; then dst[count..count+3] = texel (0,0) of the indexed texture.
class D3D12BindlessOps {
public:
  explicit D3D12BindlessOps(D3D12Backend& be)
      : pso_(D3D12Pipelines::compute(be, L"bindless", hlsl::kBindless, be.bindless_root_signature())) {}
  void dispatch(D3D12Backend& be, uint32_t a, uint32_t b, uint32_t dst, uint32_t tex, uint32_t count) {
    uint32_t k[5] = {a, b, dst, tex, count};
    be.bind_bindless_compute(k, 5);
    auto* c = be.cmd();
    c->SetPipelineState(pso_.Get());
    c->Dispatch((count + 63) / 64, 1, 1);
  }

private:
  ComPtr<ID3D12PipelineState> pso_;
};

struct D3D12DemoOptions {
  bool particles = false;
  bool async_compute = true;
};

class D3D12Demo {
public:
  static constexpr uint32_t kParticles = 4096;

  explicit D3D12Demo(D3D12Backend& be, D3D12DemoOptions opts = {}) : opts_(opts) {
    scene_ = D3D12Pipelines::graphics(be, L"triangle", hlsl::kTriangle, DXGI_FORMAT_R16G16B16A16_FLOAT);
    tone_ = D3D12Pipelines::graphics(be, L"tonemap", hlsl::kTonemap, D3D12Backend::kBackbufferFormat);
    if (opts_.particles) {
      sim_ = D3D12Pipelines::compute(be, L"particles_sim", hlsl::kParticlesSim);
      draw_ = D3D12Pipelines::graphics(be, L"particles_draw", hlsl::kParticlesDraw, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    }
  }

  void render(D3D12Backend& be, uint32_t frame_counter = 0) {
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    auto hdr = g.create_image("hdr", {be.width(), be.height(), Format::RGBA16_FLOAT});

    g.add_pass("scene", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); },
               [&, hdr](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 begin_draw(d, d.image(hdr), true, 0.02f, 0.02f, 0.04f);
                 auto* cl = d.cmd();
                 cl->SetPipelineState(scene_.Get());
                 cl->DrawInstanced(3, 1, 0, 0);
               });
    if (opts_.particles) {
      auto parts = g.create_buffer("particles", uint64_t(kParticles) * 16);
      g.add_pass("particle_sim", opts_.async_compute ? QueueType::AsyncCompute : QueueType::Graphics,
                 [&](PassBuilder& b) { b.write(parts, Usage::StorageWrite); },
                 [&, parts](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   BindTable t = d.new_bind_table();
                   d.set_uav(t, 0, d.buffer(parts));
                   d.bind_compute(t);
                   auto* cl = d.cmd();
                   cl->SetPipelineState(sim_.Get());
                   float time = float(frame_counter) * 0.02f;
                   uint32_t k[4] = {*reinterpret_cast<uint32_t*>(&time), kParticles, 0, 0};
                   cl->SetComputeRoot32BitConstants(1, 4, k, 0);
                   cl->Dispatch((kParticles + 63) / 64, 1, 1);
                 });
      g.add_pass("particle_draw", QueueType::Graphics,
                 [&](PassBuilder& b) { b.read(parts, Usage::StorageRead); b.write(hdr, Usage::ColorTarget); },
                 [&, parts, hdr](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   D3D12ImageRef img = d.image(hdr);
                   begin_draw(d, img, false, 0, 0, 0, parts.id, /*bind_buffer=*/true, &parts);
                   auto* cl = d.cmd();
                   cl->SetPipelineState(draw_.Get());
                   float hx = 3.0f / float(img.width), hy = 3.0f / float(img.height);  // 1.5 px half-size in NDC
                   uint32_t k[4] = {*reinterpret_cast<uint32_t*>(&hx), *reinterpret_cast<uint32_t*>(&hy), 0, 0};
                   cl->SetGraphicsRoot32BitConstants(1, 4, k, 0);
                   cl->DrawInstanced(6, kParticles, 0, 0);
                 });
    }
    g.add_pass("tonemap", QueueType::Graphics, [&](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.write(bb, Usage::ColorTarget); },
               [&, hdr, bb](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 BindTable t = d.new_bind_table();
                 d.set_srv(t, 0, d.image(hdr));
                 d.bind_graphics(t);
                 set_target(d, d.image(bb), true, 0, 0, 0);
                 auto* cl = d.cmd();
                 cl->SetPipelineState(tone_.Get());
                 cl->DrawInstanced(3, 1, 0, 0);
               });
    be.bind_backbuffer(bb);
    last_plan_ = g.compile();
    g.execute(last_plan_, be);
  }

  const CompiledGraph& last_plan() const { return last_plan_; }

private:
  static void set_target(D3D12Backend& be, const D3D12ImageRef& img, bool clear, float r, float g, float b) {
    auto* c = be.cmd();
    c->OMSetRenderTargets(1, &img.rtv, FALSE, nullptr);
    if (clear) {
      const float col[4] = {r, g, b, 1.0f};
      c->ClearRenderTargetView(img.rtv, col, 0, nullptr);
    }
    D3D12_VIEWPORT vp{0, 0, float(img.width), float(img.height), 0, 1};
    D3D12_RECT sc{0, 0, LONG(img.width), LONG(img.height)};
    c->RSSetViewports(1, &vp);
    c->RSSetScissorRects(1, &sc);
    c->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  }

  static void begin_draw(D3D12Backend& be, const D3D12ImageRef& img, bool clear, float r, float g, float b, uint32_t = 0,
                         bool bind_buffer = false, const ResourceHandle* buf = nullptr) {
    BindTable t = be.new_bind_table();
    if (bind_buffer && buf) be.set_srv(t, 1, be.buffer(*buf));
    be.bind_graphics(t);
    set_target(be, img, clear, r, g, b);
  }

  D3D12DemoOptions opts_;
  ComPtr<ID3D12PipelineState> scene_, tone_, sim_, draw_;
  CompiledGraph last_plan_;
};

}  // namespace ignis
