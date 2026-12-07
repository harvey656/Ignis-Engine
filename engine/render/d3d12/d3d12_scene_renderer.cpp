#include "d3d12_scene_renderer.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

namespace ignis {

namespace {

constexpr uint32_t kNone = ~0u;

// Texture slot per (texture, wrap mode) pair is not needed on D3D12: the three static samplers are chosen in the shader
// from the draw flags, so one slot per texture is enough.

// Layout of the 32 root constants = DrawConstants (see render/scene_view.h), read as uint4 c[8]:
//   c[0..3] mvp columns   c[4] colour   c[5], c[6], c[7].x = normal matrix (9 floats)   c[7].y texture   c[7].z flags   c[7].w cutoff
const char* kMeshHlsl = R"(
Texture2D<float4> gTextures[4096] : register(t0, space0);
SamplerState sClamp  : register(s0);
SamplerState sRepeat : register(s1);
SamplerState sMirror : register(s2);
cbuffer PC : register(b0) { uint4 c[8]; };

struct VIn  { float3 pos : POSITION; float3 nrm : NORMAL; float2 uv : TEXCOORD0; };
struct VOut { float4 pos : SV_Position; float3 nrm : NORMAL; float2 uv : TEXCOORD0; };

VOut VSMain(VIn i) {
  float4 m0 = asfloat(c[0]), m1 = asfloat(c[1]), m2 = asfloat(c[2]), m3 = asfloat(c[3]);
  float4 n0 = asfloat(c[5]), n1 = asfloat(c[6]), n2 = asfloat(c[7]);
  VOut o;
  o.pos = m0 * i.pos.x + m1 * i.pos.y + m2 * i.pos.z + m3;
  float3 col0 = float3(n0.x, n0.y, n0.z), col1 = float3(n0.w, n1.x, n1.y), col2 = float3(n1.z, n1.w, n2.x);
  o.nrm = col0 * i.nrm.x + col1 * i.nrm.y + col2 * i.nrm.z;
  o.uv = i.uv;
  return o;
}

float4 PSMain(VOut i, bool front : SV_IsFrontFace) : SV_Target {
  uint tex = c[7].y, flags = c[7].z;
  float cutoff = asfloat(c[7].w);
  float2 dx = ddx(i.uv), dy = ddy(i.uv);
  uint wrap = (flags >> 4) & 3;
  uint ti = NonUniformResourceIndex(tex);
  float4 texel;
  if (wrap == 1)      texel = gTextures[ti].SampleGrad(sClamp, i.uv, dx, dy);
  else if (wrap == 2) texel = gTextures[ti].SampleGrad(sMirror, i.uv, dx, dy);
  else                texel = gTextures[ti].SampleGrad(sRepeat, i.uv, dx, dy);
  float4 base = asfloat(c[4]) * texel;
  if ((flags & 1u) != 0u && base.a < cutoff) discard;
  if ((flags & 2u) != 0u) return base;
  float3 n = normalize(i.nrm);
  if (!front) n = -n;
  const float3 L = normalize(float3(0.4, 0.8, 0.5));
  float ndl = max(dot(n, L), 0.0);
  float3 ambient = lerp(float3(0.10, 0.09, 0.08), float3(0.22, 0.27, 0.36), 0.5 + 0.5 * n.y);
  return float4(base.rgb * (float3(1.5, 1.4, 1.25) * ndl + ambient), base.a);
}
)";

const char* kToneHlsl = R"(
Texture2D<float4> gTex : register(t0);
SamplerState gSamp : register(s0);
struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VOut VSMain(uint id : SV_VertexID) {
  float2 uv = float2((id << 1) & 2, id & 2);
  VOut o; o.uv = uv; o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0); return o;
}
float3 aces(float3 x) { return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)); }
float4 PSMain(VOut i) : SV_Target { return float4(aces(gTex.Sample(gSamp, i.uv).rgb), 1.0); }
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

ComPtr<ID3D12PipelineState> make_mesh_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, bool blend, bool double_sided) {
  const D3D12_INPUT_ELEMENT_DESC layout[3] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, UINT(offsetof(Vertex, pos)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, UINT(offsetof(Vertex, normal)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, UINT(offsetof(Vertex, uv)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.InputLayout = {layout, 3};
  // CCW as seen on screen is the front face (clip space is Y-up on every backend)
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, double_sided ? D3D12_CULL_MODE_NONE : D3D12_CULL_MODE_BACK, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, 0,
                       D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  if (blend) {
    bd.BlendEnable = TRUE;
    bd.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    bd.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    bd.BlendOp = D3D12_BLEND_OP_ADD;
    bd.SrcBlendAlpha = D3D12_BLEND_ONE;
    bd.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  } else {
    bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
    bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
    bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  }
  d.BlendState.RenderTarget[0] = bd;
  d.DepthStencilState.DepthEnable = TRUE;
  d.DepthStencilState.DepthWriteMask = blend ? D3D12_DEPTH_WRITE_MASK_ZERO : D3D12_DEPTH_WRITE_MASK_ALL;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
  d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

}  // namespace

D3D12SceneRenderer::D3D12SceneRenderer(D3D12Backend& be) : be_(&be) {
  if (!be.bindless_supported()) throw std::runtime_error("D3D12SceneRenderer needs resource binding tier 3 (bindless)");
  const uint8_t white[4] = {255, 255, 255, 255};
  white_ = upload_texture(be, make_texture(white, 1, 1, true));
  white_slot_ = be.bindless_add_image(white_.Get());

  auto vs = D3D12Backend::compile_hlsl(kMeshHlsl, "VSMain", "vs_5_1");
  auto ps = D3D12Backend::compile_hlsl(kMeshHlsl, "PSMain", "ps_5_1");
  static const wchar_t* names[2][2] = {{L"mesh_opaque", L"mesh_opaque_ds"}, {L"mesh_blend", L"mesh_blend_ds"}};
  for (int blend = 0; blend < 2; ++blend)
    for (int dbl = 0; dbl < 2; ++dbl) pso_[blend][dbl] = make_mesh_pso(be, names[blend][dbl], vs.Get(), ps.Get(), blend != 0, dbl != 0);
  tone_vs_ = D3D12Backend::compile_hlsl(kToneHlsl, "VSMain", "vs_5_1");
  tone_ps_ = D3D12Backend::compile_hlsl(kToneHlsl, "PSMain", "ps_5_1");
  tonemap_pso(D3D12Backend::kBackbufferFormat);
}

D3D12SceneRenderer::D3D12SceneRenderer(D3D12Backend& be, const SceneAssets& assets) : D3D12SceneRenderer(be) {
  set_assets(&assets);
  sync();
}

D3D12SceneRenderer::~D3D12SceneRenderer() {
  be_->wait_idle();
  release_content();
  be_->bindless_remove_image(white_slot_);
}

ID3D12PipelineState* D3D12SceneRenderer::tonemap_pso(DXGI_FORMAT fmt) {
  auto it = tone_pso_.find(int(fmt));
  if (it != tone_pso_.end()) return it->second.Get();
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be_->root_signature();
  d.VS = {tone_vs_->GetBufferPointer(), tone_vs_->GetBufferSize()};
  d.PS = {tone_ps_->GetBufferPointer(), tone_ps_->GetBufferSize()};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, FALSE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
  bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  d.BlendState.RenderTarget[0] = bd;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = fmt;
  d.SampleDesc = {1, 0};
  const std::wstring name = L"scene_tonemap_" + std::to_wstring(int(fmt));
  return (tone_pso_[int(fmt)] = be_->create_graphics_pso(name.c_str(), d)).Get();
}

void D3D12SceneRenderer::release_content() {
  be_->wait_idle();
  for (uint32_t s : slots_) be_->bindless_remove_image(s);
  slots_.clear();
  tex_slot_.clear();
  textures_.clear();
  meshes_.clear();
}

void D3D12SceneRenderer::set_assets(const SceneAssets* assets) {
  release_content();
  assets_ = assets;
}

void D3D12SceneRenderer::sync() {
  if (!assets_) return;
  D3D12Backend& be = *be_;
  for (size_t i = meshes_.size(); i < assets_->meshes.size(); ++i) {
    const MeshData& m = assets_->meshes[i];
    GpuMesh g;
    if (!m.vertices.empty() && !m.indices.empty()) {
      const size_t vb = m.vertices.size() * sizeof(Vertex), ib = m.indices.size() * sizeof(uint32_t);
      g.vertices = upload_buffer(be, m.vertices.data(), vb);
      g.indices = upload_buffer(be, m.indices.data(), ib);
      g.vbv = {g.vertices->GetGPUVirtualAddress(), UINT(vb), UINT(sizeof(Vertex))};
      g.ibv = {g.indices->GetGPUVirtualAddress(), UINT(ib), DXGI_FORMAT_R32_UINT};
    }
    meshes_.push_back(std::move(g));
  }
  for (size_t i = textures_.size(); i < assets_->textures.size(); ++i) textures_.push_back(upload_texture(be, assets_->textures[i]));
  tex_slot_.resize(assets_->textures.size(), kNone);
  for (const MaterialData& m : assets_->materials) {
    if (m.texture < 0 || size_t(m.texture) >= textures_.size() || tex_slot_[size_t(m.texture)] != kNone) continue;
    tex_slot_[size_t(m.texture)] = be.bindless_add_image(textures_[size_t(m.texture)].Get());
    slots_.push_back(tex_slot_[size_t(m.texture)]);
  }
}

ComPtr<ID3D12Resource> D3D12SceneRenderer::upload_buffer(D3D12Backend& be, const void* data, size_t size) {
  ID3D12Device* dev = be.device();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = size;
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> dst;
  // Buffers always start in COMMON; the first CopyBufferRegion promotes them to COPY_DEST implicitly.
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&dst)), "CreateCommittedResource(buffer)");
  void* mapped = nullptr;
  ComPtr<ID3D12Resource> staging = make_upload(dev, size, &mapped);
  std::memcpy(mapped, data, size);
  be.submit_and_wait([&](ID3D12GraphicsCommandList* cl) {
    cl->CopyBufferRegion(dst.Get(), 0, staging.Get(), 0, size);
    D3D12_RESOURCE_BARRIER b = transition(dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                          D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
    cl->ResourceBarrier(1, &b);
  });
  return dst;
}

ComPtr<ID3D12Resource> D3D12SceneRenderer::upload_texture(D3D12Backend& be, const TextureData& t) {
  if (t.mips.empty() || t.width == 0 || t.height == 0) throw std::runtime_error("empty texture");
  ID3D12Device* dev = be.device();
  D3D12_RESOURCE_DESC td{};
  td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  td.Width = t.width;
  td.Height = t.height;
  td.DepthOrArraySize = 1;
  td.MipLevels = UINT16(t.mips.size());
  td.Format = t.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  ComPtr<ID3D12Resource> tex;
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&tex)), "CreateCommittedResource(texture)");

  const UINT n = UINT(t.mips.size());
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> fp(n);
  std::vector<UINT> rows(n);
  std::vector<UINT64> row_bytes(n);
  UINT64 total = 0;
  dev->GetCopyableFootprints(&td, 0, n, 0, fp.data(), rows.data(), row_bytes.data(), &total);
  void* mapped = nullptr;
  ComPtr<ID3D12Resource> staging = make_upload(dev, total, &mapped);
  for (UINT m = 0; m < n; ++m) {
    uint8_t* dst = static_cast<uint8_t*>(mapped) + fp[m].Offset;
    const uint8_t* src = t.mips[m].data();
    for (UINT r = 0; r < rows[m]; ++r) std::memcpy(dst + size_t(r) * fp[m].Footprint.RowPitch, src + size_t(r) * row_bytes[m], size_t(row_bytes[m]));
  }
  be.submit_and_wait([&](ID3D12GraphicsCommandList* cl) {
    for (UINT m = 0; m < n; ++m) {
      D3D12_TEXTURE_COPY_LOCATION dl{}, sl{};
      dl.pResource = tex.Get();
      dl.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      dl.SubresourceIndex = m;
      sl.pResource = staging.Get();
      sl.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      sl.PlacedFootprint = fp[m];
      cl->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    }
    D3D12_RESOURCE_BARRIER b = transition(tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    cl->ResourceBarrier(1, &b);
  });
  return tex;
}

uint32_t D3D12SceneRenderer::texture_slot(const MaterialData& m) const {
  if (m.texture >= 0 && size_t(m.texture) < tex_slot_.size() && tex_slot_[size_t(m.texture)] != kNone) return tex_slot_[size_t(m.texture)];
  return white_slot_;
}

SceneRenderStats D3D12SceneRenderer::render(D3D12Backend& be, World& world, Entity camera, const float clear[3]) {
  const float aspect = float(be.width()) / float(std::max(be.height(), 1u));
  ViewSpec view;
  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  SceneRenderOptions opt;
  if (clear)
    for (int i = 0; i < 3; ++i) opt.clear_color[i] = clear[i];
  opt.draw_scene = view_from_camera(world, camera, aspect, &view);
  SceneRenderStats stats = add_passes(g, world, view, bb, be.width(), be.height(), opt);
  be.bind_backbuffer(bb);
  CompiledGraph plan = g.compile();
  g.execute(plan, be);
  return stats;
}

SceneRenderStats D3D12SceneRenderer::add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle bb, uint32_t width,
                                                uint32_t height, const SceneRenderOptions& opt) {
  auto dlp = std::make_shared<DrawList>();
  if (assets_ && opt.draw_scene) *dlp = build_draw_list(world, *assets_, view);
  SceneRenderStats stats;
  stats.culled = uint32_t(dlp->culled);
  stats.opaque = uint32_t(dlp->opaque.size());
  stats.blend = uint32_t(dlp->blend.size());
  for (const auto* list : {&dlp->opaque, &dlp->blend})
    for (const DrawItem& it : *list)
      if (it.mesh < meshes_.size() && meshes_[it.mesh].vertices) ++stats.draws;
  const float cc[4] = {opt.clear_color[0], opt.clear_color[1], opt.clear_color[2], 1.f};
  auto hdr = g.create_image("hdr", {width, height, Format::RGBA16_FLOAT});
  auto depth = g.create_image("depth", {width, height, Format::D32_FLOAT});

  g.add_pass("forward", QueueType::Graphics, [=](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); b.write(depth, Usage::DepthTarget); },
             [=, this](PassContext& c) {
               const DrawList& dl = *dlp;
               auto& d = static_cast<D3D12Backend&>(c.backend);
               D3D12ImageRef color = d.image(hdr), dep = d.image(depth);
               ID3D12GraphicsCommandList* cl = d.cmd();
               cl->OMSetRenderTargets(1, &color.rtv, FALSE, &dep.dsv);
               cl->ClearRenderTargetView(color.rtv, cc, 0, nullptr);
               cl->ClearDepthStencilView(dep.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
               D3D12_VIEWPORT vp{0, 0, float(color.width), float(color.height), 0, 1};
               D3D12_RECT sc{0, 0, LONG(color.width), LONG(color.height)};
               cl->RSSetViewports(1, &vp);
               cl->RSSetScissorRects(1, &sc);
               cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

               bool bound = false;  // heap, root signature and tables are set once; after that only the constants change
               uint32_t bound_mesh = kNone;
               ID3D12PipelineState* bound_pso = nullptr;
               auto draw = [&](const std::vector<DrawItem>& items, int blend) {
                 for (const DrawItem& it : items) {
                   if (it.mesh >= meshes_.size()) continue;
                   const GpuMesh& gm = meshes_[it.mesh];
                   if (!gm.vertices) continue;
                   const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
                   const MaterialData& mat = assets_->materials[it.material];
                   const DrawConstants dc = make_draw_constants(dl, it, mat, texture_slot(mat));
                   uint32_t words[32];
                   static_assert(sizeof(dc) == sizeof(words));
                   std::memcpy(words, &dc, sizeof words);
                   if (!bound) { d.bind_bindless_graphics(words, 32); bound = true; }
                   else cl->SetGraphicsRoot32BitConstants(2, 32, words, 0);
                   ID3D12PipelineState* pso = pso_[blend][mat.double_sided ? 1 : 0].Get();
                   if (pso != bound_pso) { cl->SetPipelineState(pso); bound_pso = pso; }
                   if (it.mesh != bound_mesh) {
                     cl->IASetVertexBuffers(0, 1, &gm.vbv);
                     cl->IASetIndexBuffer(&gm.ibv);
                     bound_mesh = it.mesh;
                   }
                   cl->DrawIndexedInstanced(sm.index_count, 1, sm.first_index, sm.base_vertex, 0);
                 }
               };
               draw(dl.opaque, 0);
               draw(dl.blend, 1);
             });

  g.add_pass("tonemap", QueueType::Graphics, [=](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.write(bb, Usage::ColorTarget); },
             [=, this](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               BindTable t = d.new_bind_table();
               d.set_srv(t, 0, d.image(hdr));
               d.bind_graphics(t);
               D3D12ImageRef target = d.image(bb);
               ID3D12GraphicsCommandList* cl = d.cmd();
               cl->OMSetRenderTargets(1, &target.rtv, FALSE, nullptr);
               D3D12_VIEWPORT vp{0, 0, float(target.width), float(target.height), 0, 1};
               D3D12_RECT sc{0, 0, LONG(target.width), LONG(target.height)};
               cl->RSSetViewports(1, &vp);
               cl->RSSetScissorRects(1, &sc);
               cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
               cl->SetPipelineState(tonemap_pso(target.format));
               cl->DrawInstanced(3, 1, 0, 0);
             });
  return stats;
}

}  // namespace ignis
