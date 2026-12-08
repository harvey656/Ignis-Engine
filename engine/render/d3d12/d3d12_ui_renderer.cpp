#include "d3d12_ui_renderer.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

namespace ignis {
namespace {

// Mirrors shaders/ui.vert + ui.frag. Root constants (4 dwords): screen width / height (float bits), bindless slot of the batch's texture, flags (bit 0: sRGB target).
const char* kUiHlsl = R"(
Texture2D<float4> gTextures[4096] : register(t0, space0);
SamplerState sClamp : register(s0);
cbuffer PC : register(b0) { uint4 c; };
struct VIn { float4 pu : POSITION; float4 col : COLOR; float4 box : TEXCOORD0; float4 prm : TEXCOORD1; float4 proj : TEXCOORD2; };
struct VOut {
  float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR; float2 p : TEXCOORD1;
  nointerpolation float4 box : TEXCOORD2; nointerpolation float4 prm : TEXCOORD3;
};
VOut UiVS(VIn i) {
  float2 screen = float2(asfloat(c.x), asfloat(c.y));
  VOut o;
  o.uv = i.pu.zw; o.col = i.col; o.p = i.pu.xy; o.box = i.box; o.prm = i.prm;
  if (i.proj.z > 0.0)
    o.pos = float4((i.proj.x / screen.x * 2.0 - 1.0) * i.proj.z, (1.0 - i.proj.y / screen.y * 2.0) * i.proj.z, 0.0, i.proj.z);
  else
    o.pos = float4(i.pu.x / screen.x * 2.0 - 1.0, 1.0 - i.pu.y / screen.y * 2.0, 0.0, 1.0);
  return o;
}
float sdBox(float2 p, float2 h, float r) {
  r = min(r, min(h.x, h.y));
  float2 q = abs(p) - h + r;
  return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
float3 toLinear(float3 x) { return lerp(x / 12.92, pow((x + 0.055) / 1.055, 2.4), step(0.04045, x)); }
float4 UiPS(VOut i) : SV_Target {
  uint mode = uint(i.prm.z + 0.5);
  float4 col = i.col;
  bool srgb = (c.w & 1u) != 0u;
  if (srgb) col.rgb = toLinear(col.rgb);
  float cov = 1.0;
  if (mode == 0u) {
    cov = saturate(0.5 - sdBox(i.p - i.box.xy, i.box.zw, i.prm.x));
  } else if (mode == 1u) {
    float4 t = gTextures[NonUniformResourceIndex(c.z)].Sample(sClamp, i.uv);
    if (srgb) t.rgb = toLinear(t.rgb);
    col *= t;
    if (i.prm.x > 0.0) cov = saturate(0.5 - sdBox(i.p - i.box.xy, i.box.zw, i.prm.x));
  } else if (mode == 2u) {
    // glyph quads are pixel-aligned and 1:1 with the atlas: load the texel (exact on every rasteriser; no filtering bleed from neighbours)
    uint tw, th;
    gTextures[NonUniformResourceIndex(c.z)].GetDimensions(tw, th);
    cov = gTextures[NonUniformResourceIndex(c.z)].Load(int3(int2(floor(i.uv * float2(tw, th))), 0)).r;
  } else if (mode == 4u) {
    cov = gTextures[NonUniformResourceIndex(c.z)].Sample(sClamp, i.uv).r;
  } else {
    float b = i.prm.y;
    float outer = saturate(0.5 - sdBox(i.p - i.box.xy, i.box.zw, i.prm.x));
    float inner = saturate(0.5 - sdBox(i.p - i.box.xy, max(i.box.zw - b, 0.0), max(i.prm.x - b, 0.0)));
    cov = outer * (1.0 - inner);
  }
  return float4(col.rgb, col.a * cov);
}
)";

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = r;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = from;
  b.Transition.StateAfter = to;
  return b;
}

void check(HRESULT hr, const char* what) {
  if (FAILED(hr)) throw std::runtime_error(std::string(what) + " failed, HRESULT 0x" + std::to_string(unsigned(hr)));
}

ComPtr<ID3D12Resource> make_upload(ID3D12Device* dev, uint64_t size, void** mapped) {
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = std::max<uint64_t>(size, 4);
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> r;
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r)), "CreateCommittedResource(upload)");
  D3D12_RANGE none{0, 0};
  check(r->Map(0, &none, mapped), "Map");
  return r;
}

bool is_srgb(DXGI_FORMAT f) { return f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; }

}  // namespace

D3D12UiRenderer::D3D12UiRenderer(D3D12Backend& be) : be_(&be) {
  be.bindless_root_signature();   // throws when bindless is unsupported
  vs_ = D3D12Backend::compile_hlsl(kUiHlsl, "UiVS", "vs_5_1");
  ps_ = D3D12Backend::compile_hlsl(kUiHlsl, "UiPS", "ps_5_1");
  vbufs_.resize(4);
  ibufs_.resize(4);
  pso(D3D12Backend::kBackbufferFormat);
}

D3D12UiRenderer::~D3D12UiRenderer() {
  be_->wait_idle();
  for (Image& i : images_) destroy_image(i);
  destroy_image(atlas_);
}

D3D12UiRenderer::Image D3D12UiRenderer::create_image(DXGI_FORMAT fmt, uint32_t w, uint32_t h, const uint8_t* pixels, uint32_t bpp) {
  ID3D12Device* dev = be_->device();
  D3D12_RESOURCE_DESC td{};
  td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  td.Width = w;
  td.Height = h;
  td.DepthOrArraySize = 1;
  td.MipLevels = 1;
  td.Format = fmt;
  td.SampleDesc = {1, 0};
  td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  Image img;
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&img.res)), "CreateCommittedResource(ui texture)");
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
  UINT rows = 0;
  UINT64 row_bytes = 0, total = 0;
  dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, &rows, &row_bytes, &total);
  void* mapped = nullptr;
  ComPtr<ID3D12Resource> staging = make_upload(dev, total, &mapped);
  for (UINT r = 0; r < rows; ++r)
    std::memcpy(static_cast<uint8_t*>(mapped) + fp.Offset + size_t(r) * fp.Footprint.RowPitch, pixels + size_t(r) * w * bpp, size_t(w) * bpp);
  be_->wait_idle();
  be_->submit_and_wait([&](ID3D12GraphicsCommandList* cl) {
    D3D12_TEXTURE_COPY_LOCATION dl{}, sl{};
    dl.pResource = img.res.Get();
    dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    sl.pResource = staging.Get();
    sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    sl.PlacedFootprint = fp;
    cl->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    D3D12_RESOURCE_BARRIER b = transition(img.res.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cl->ResourceBarrier(1, &b);
  });
  img.slot = be_->bindless_add_image(img.res.Get());
  return img;
}

void D3D12UiRenderer::destroy_image(Image& i) {
  if (!i.res) return;
  be_->wait_idle();
  be_->bindless_remove_image(i.slot);
  i = Image{};
}

uint32_t D3D12UiRenderer::add_texture(const uint8_t* rgba, uint32_t w, uint32_t h) {
  Image img = create_image(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, rgba, 4);
  for (size_t i = 0; i < images_.size(); ++i)
    if (!images_[i].res) { images_[i] = std::move(img); return uint32_t(i); }
  images_.push_back(std::move(img));
  return uint32_t(images_.size() - 1);
}

void D3D12UiRenderer::remove_texture(uint32_t id) {
  if (id < images_.size()) destroy_image(images_[id]);
}

void D3D12UiRenderer::sync_atlas(ui::GlyphAtlas& atlas) {
  if (atlas_.res && atlas_revision_ == atlas.revision() && atlas_w_ == atlas.width()) return;
  destroy_image(atlas_);
  atlas_ = create_image(DXGI_FORMAT_R8_UNORM, atlas.width(), atlas.height(), atlas.pixels(), 1);
  atlas_w_ = atlas.width();
  atlas_revision_ = atlas.revision();
  uint32_t x, y, w, h;
  while (atlas.take_dirty(&x, &y, &w, &h)) {}
}

ID3D12PipelineState* D3D12UiRenderer::pso(DXGI_FORMAT fmt) {
  for (auto& p : psos_)
    if (p.first == fmt) return p.second.Get();
  const D3D12_INPUT_ELEMENT_DESC layout[5] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 64, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be_->bindless_root_signature();
  d.VS = {vs_->GetBufferPointer(), vs_->GetBufferSize()};
  d.PS = {ps_->GetBufferPointer(), ps_->GetBufferSize()};
  d.InputLayout = {layout, 5u};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.BlendEnable = TRUE;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  bd.SrcBlend = D3D12_BLEND_SRC_ALPHA;
  bd.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
  bd.SrcBlendAlpha = D3D12_BLEND_ONE;
  bd.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
  d.BlendState.RenderTarget[0] = bd;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = fmt;
  d.SampleDesc = {1, 0};
  const std::wstring name = L"ui_" + std::to_wstring(unsigned(fmt));
  psos_.push_back({fmt, be_->create_graphics_pso(name.c_str(), d)});
  return psos_.back().second.Get();
}

D3D12UiRenderer::Buf& D3D12UiRenderer::ring(std::vector<Buf>& r, uint32_t& next, size_t bytes) {
  Buf& b = r[next++ % r.size()];
  if (b.capacity < bytes) {
    be_->wait_idle();
    size_t cap = std::max<size_t>(b.capacity * 2, 64 * 1024);
    while (cap < bytes) cap *= 2;
    b.res = make_upload(be_->device(), cap, &b.ptr);
    b.capacity = cap;
  }
  return b;
}

void D3D12UiRenderer::add_pass(RenderGraph& g, ResourceHandle target, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float* clear) {
  sync_atlas(atlas);
  float clr[4] = {0, 0, 0, 0};
  const bool do_clear = clear != nullptr;
  if (clear) std::memcpy(clr, clear, sizeof clr);
  g.add_pass("ui", QueueType::Graphics, [=](PassBuilder& b) { b.write(target, Usage::ColorTarget); },
             [=, this, &frame](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               const D3D12ImageRef tgt = d.image(target);
               ID3D12GraphicsCommandList* cl = d.cmd();
               cl->OMSetRenderTargets(1, &tgt.rtv, FALSE, nullptr);
               if (do_clear) cl->ClearRenderTargetView(tgt.rtv, clr, 0, nullptr);
               if (frame.batches.empty() || frame.indices.empty()) return;
               Buf& vb = ring(vbufs_, vnext_, frame.vertices.size() * sizeof(ui::UiVertex));
               Buf& ib = ring(ibufs_, inext_, frame.indices.size() * 4);
               std::memcpy(vb.ptr, frame.vertices.data(), frame.vertices.size() * sizeof(ui::UiVertex));
               std::memcpy(ib.ptr, frame.indices.data(), frame.indices.size() * 4);
               D3D12_VIEWPORT vp{0, 0, float(tgt.width), float(tgt.height), 0, 1};
               cl->RSSetViewports(1, &vp);
               cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
               const D3D12_VERTEX_BUFFER_VIEW vbv{vb.res->GetGPUVirtualAddress(), UINT(frame.vertices.size() * sizeof(ui::UiVertex)), UINT(sizeof(ui::UiVertex))};
               const D3D12_INDEX_BUFFER_VIEW ibv{ib.res->GetGPUVirtualAddress(), UINT(frame.indices.size() * 4), DXGI_FORMAT_R32_UINT};
               cl->IASetVertexBuffers(0, 1, &vbv);
               cl->IASetIndexBuffer(&ibv);
               uint32_t pc[4];
               const float screen[2] = {float(tgt.width), float(tgt.height)};
               std::memcpy(pc, screen, 8);
               pc[2] = ~0u;
               pc[3] = is_srgb(tgt.format) ? 1u : 0u;
               d.bind_bindless_graphics(pc, 4);
               cl->SetPipelineState(pso(tgt.format));
               for (const ui::UiBatch& b : frame.batches) {
                 if (b.index_count == 0) continue;
                 const int32_t x = std::clamp(b.clip[0], 0, int32_t(tgt.width)), y = std::clamp(b.clip[1], 0, int32_t(tgt.height));
                 const int32_t w = std::clamp(b.clip[2], 0, int32_t(tgt.width) - x), h = std::clamp(b.clip[3], 0, int32_t(tgt.height) - y);
                 if (w <= 0 || h <= 0) continue;
                 uint32_t slot = ~0u;
                 if (b.texture == ui::kAtlasTexture) slot = atlas_.slot;
                 else if (b.texture != ui::kSolidTexture && b.texture < images_.size()) slot = images_[b.texture].slot;
                 if (b.texture != ui::kSolidTexture && slot == ~0u) continue;
                 const D3D12_RECT sc{LONG(x), LONG(y), LONG(x + w), LONG(y + h)};
                 cl->RSSetScissorRects(1, &sc);
                 pc[2] = slot;
                 cl->SetGraphicsRoot32BitConstants(2, 4, pc, 0);
                 cl->DrawIndexedInstanced(b.index_count, 1, b.first_index, 0, 0);
               }
             });
}

void D3D12UiRenderer::render(D3D12Backend& be, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float clear[4]) {
  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  add_pass(g, bb, frame, atlas, clear);
  be.bind_backbuffer(bb);
  CompiledGraph plan = g.compile();
  g.execute(plan, be);
}

}  // namespace ignis
