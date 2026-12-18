#include "d3d12_scene_renderer.h"

#include "render/cluster_jobs.h"
#include "render/occlusion.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>


namespace ignis {

namespace {

constexpr uint32_t kNone = ~0u;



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

ComPtr<ID3D12PipelineState> make_mesh_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, bool blend, bool double_sided,
                                          DXGI_FORMAT rtv = DXGI_FORMAT_R16G16B16A16_FLOAT, bool skinned = false) {
  const D3D12_INPUT_ELEMENT_DESC layout[5] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, UINT(offsetof(Vertex, pos)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, UINT(offsetof(Vertex, normal)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, UINT(offsetof(Vertex, uv)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 1, UINT(offsetof(SkinVertex, joints)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
      {"BLENDWEIGHT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, UINT(offsetof(SkinVertex, weights)), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.InputLayout = {layout, skinned ? 5u : 3u};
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
  d.RTVFormats[0] = rtv;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

// Particle quads: per-instance vertex input (ParticleInstance), blended, depth-tested (LESS_EQUAL) without writing; kind 0 alpha, 1 additive, 2 premultiplied.
ComPtr<ID3D12PipelineState> make_particle_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, int kind) {
  const D3D12_INPUT_ELEMENT_DESC layout[4] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, pos)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, color)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, vel)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1},
      {"TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, UINT(offsetof(ParticleInstance, frame)), D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1}};
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.InputLayout = {layout, 4u};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.BlendEnable = TRUE;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  bd.SrcBlend = kind == 2 ? D3D12_BLEND_ONE : D3D12_BLEND_SRC_ALPHA;
  bd.DestBlend = kind == 1 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
  bd.SrcBlendAlpha = kind == 1 ? D3D12_BLEND_ZERO : D3D12_BLEND_ONE;
  bd.DestBlendAlpha = kind == 1 ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
  d.BlendState.RenderTarget[0] = bd;
  d.DepthStencilState.DepthEnable = TRUE;
  d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
  d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

// Background triangle: no vertex input, depth tested LESS_EQUAL at z = 1 without writing depth.
ComPtr<ID3D12PipelineState> make_sky_pso(D3D12Backend& be, ID3DBlob* vs, ID3DBlob* ps) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
  d.RasterizerState = {D3D12_FILL_MODE_SOLID, D3D12_CULL_MODE_NONE, TRUE, 0, 0, 0, TRUE, FALSE, FALSE, 0, D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF};
  D3D12_RENDER_TARGET_BLEND_DESC bd{};
  bd.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  bd.LogicOp = D3D12_LOGIC_OP_NOOP;
  bd.SrcBlend = bd.SrcBlendAlpha = D3D12_BLEND_ONE;
  bd.DestBlend = bd.DestBlendAlpha = D3D12_BLEND_ZERO;
  bd.BlendOp = bd.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  d.BlendState.RenderTarget[0] = bd;
  d.DepthStencilState.DepthEnable = TRUE;
  d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
  d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  d.SampleMask = UINT_MAX;
  d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  d.NumRenderTargets = 1;
  d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(L"pbr_sky", d);
}

ComPtr<ID3D12PipelineState> make_post_pso(D3D12Backend& be, const wchar_t* name, ID3DBlob* vs, ID3DBlob* ps, DXGI_FORMAT rtv) {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
  d.pRootSignature = be.bindless_root_signature();
  d.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
  d.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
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
  d.RTVFormats[0] = rtv;
  d.SampleDesc = {1, 0};
  return be.create_graphics_pso(name, d);
}

}  // namespace

D3D12SceneRenderer::D3D12SceneRenderer(D3D12Backend& be) : be_(&be) {
  if (!be.bindless_supported()) throw std::runtime_error("D3D12SceneRenderer needs resource binding tier 3 (bindless)");
  const uint8_t white[4] = {255, 255, 255, 255};
  white_ = upload_texture(be, make_texture(white, 1, 1, true));
  white_slot_ = be.bindless_add_image(white_.Get());
  make_pipelines();
}

void D3D12SceneRenderer::reload_shaders() {
  if (shader_gen_ == be_->shaders().generation()) return;
  be_->wait_idle();
  tone_pso_.clear();
  be_->set_bypass_pipeline_library(true);   // the library knows these names with the old shaders
  try {
    make_pipelines();
  } catch (...) {
    be_->set_bypass_pipeline_library(false);
    throw;
  }
  be_->set_bypass_pipeline_library(false);
}

uint32_t D3D12SceneRenderer::material_graph_pipelines() const {
  uint32_t n = 0;
  for (const GraphPsos& g : graph_psos_) n += g.ok;
  return n;
}

void D3D12SceneRenderer::update_graphs() {
  if (!assets_) return;
  D3D12Backend& be = *be_;
  ShaderLibrary& lib = be.shaders();
  if (graph_shader_gen_ != lib.generation()) {   // the engine's shaders changed (hot reload): every graph is rebuilt on them
    if (!graph_psos_.empty()) be.wait_idle();
    for (GraphPsos& g : graph_psos_) g = GraphPsos{};
    graph_shader_gen_ = lib.generation();
  }
  const std::vector<MaterialGraphAsset>& graphs = assets_->material_graphs;
  graph_psos_.resize(graphs.size());
  for (size_t i = 0; i < graphs.size(); ++i) {
    const MaterialGraphAsset& ga = graphs[i];
    GraphPsos& gp = graph_psos_[i];
    const uint64_t want = ga.compiled.ok ? ga.compiled.hash : 0;
    if (gp.hash == want) continue;   // built (or failed) for this code already
    if (gp.ok) be.wait_idle();       // the old PSOs may be in flight
    gp = GraphPsos{};
    gp.hash = want;
    if (!want) continue;
    auto fail = [&](const std::string& why) { graph_log_ += "material graph " + ga.name + ": " + why + "\n"; };
    const ShaderResult fs = lib.compile_graph(ga.compiled, "mesh.frag");
    if (!fs.ok) { fail(fs.log); continue; }
    be.set_bypass_pipeline_library(true);   // graph PSOs change with the graph: keep them out of the on-disk pipeline library
    try {
      auto ps = D3D12Backend::shader_blob(fs.code.data(), fs.code.size());
      for (int blend = 0; blend < 2; ++blend)
        for (int dbl = 0; dbl < 2; ++dbl) {
          gp.main[blend][dbl] = make_mesh_pso(be, L"graph", mesh_vs_.Get(), ps.Get(), blend != 0, dbl != 0);
          gp.skin[blend][dbl] = make_mesh_pso(be, L"graph_skin", mesh_skin_vs_.Get(), ps.Get(), blend != 0, dbl != 0, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
        }
      if (ga.compiled.usage.opacity) {   // cut-out graphs: the depth passes test the graph's Opacity too
        const ShaderResult sfs = lib.compile_graph(ga.compiled, "shadow.frag"), pfs = lib.compile_graph(ga.compiled, "prepass.frag");
        if (!sfs.ok || !pfs.ok) throw std::runtime_error(sfs.ok ? pfs.log : sfs.log);
        auto sps = D3D12Backend::shader_blob(sfs.code.data(), sfs.code.size());
        auto pps = D3D12Backend::shader_blob(pfs.code.data(), pfs.code.size());
        gp.shadow = make_mesh_pso(be, L"graph_shadow", shadow_vs_.Get(), sps.Get(), false, true, DXGI_FORMAT_R32_FLOAT);
        gp.shadow_skin = make_mesh_pso(be, L"graph_shadow_skin", shadow_skin_vs_.Get(), sps.Get(), false, true, DXGI_FORMAT_R32_FLOAT, true);
        gp.prepass = make_mesh_pso(be, L"graph_prepass", prepass_vs_.Get(), pps.Get(), false, true, DXGI_FORMAT_R32G32B32A32_FLOAT);
        gp.prepass_skin = make_mesh_pso(be, L"graph_prepass_skin", prepass_skin_vs_.Get(), pps.Get(), false, true, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
      }
      gp.ok = true;
      ++graph_builds_;
    } catch (const std::exception& e) {
      fail(e.what());
      gp = GraphPsos{};
      gp.hash = want;
    }
    be.set_bypass_pipeline_library(false);
  }
}

void D3D12SceneRenderer::make_pipelines() {
  D3D12Backend& be = *be_;
  shader_gen_ = be.shaders().generation();
  auto vs = D3D12Backend::shader_blob(be.shaders().get("mesh.vert"));
  auto ps = D3D12Backend::shader_blob(be.shaders().get("mesh.frag"));
  mesh_vs_ = vs;   // material graphs reuse the vertex stages
  static const wchar_t* names[2][2] = {{L"pbr_opaque", L"pbr_opaque_ds"}, {L"pbr_blend", L"pbr_blend_ds"}};
  for (int blend = 0; blend < 2; ++blend)
    for (int dbl = 0; dbl < 2; ++dbl) pso_[blend][dbl] = make_mesh_pso(be, names[blend][dbl], vs.Get(), ps.Get(), blend != 0, dbl != 0);
  {
    auto kvs = D3D12Backend::shader_blob(be.shaders().get("mesh_skin.vert"));
    static const wchar_t* snames[2][2] = {{L"pbr_skin_opaque", L"pbr_skin_opaque_ds"}, {L"pbr_skin_blend", L"pbr_skin_blend_ds"}};
    for (int blend = 0; blend < 2; ++blend)
      for (int dbl = 0; dbl < 2; ++dbl)
        skin_pso_[blend][dbl] = make_mesh_pso(be, snames[blend][dbl], kvs.Get(), ps.Get(), blend != 0, dbl != 0, DXGI_FORMAT_R16G16B16A16_FLOAT, true);
    mesh_skin_vs_ = kvs;
  }
  {
    auto svs = D3D12Backend::shader_blob(be.shaders().get("shadow.vert"));
    auto sps = D3D12Backend::shader_blob(be.shaders().get("shadow.frag"));
    shadow_pso_ = make_mesh_pso(be, L"pbr_shadow", svs.Get(), sps.Get(), false, true, DXGI_FORMAT_R32_FLOAT);
    auto ssvs = D3D12Backend::shader_blob(be.shaders().get("shadow_skin.vert"));
    shadow_skin_pso_ = make_mesh_pso(be, L"pbr_shadow_skin", ssvs.Get(), sps.Get(), false, true, DXGI_FORMAT_R32_FLOAT, true);
    shadow_vs_ = svs;
    shadow_skin_vs_ = ssvs;
  }
  {
    auto kvs = D3D12Backend::shader_blob(be.shaders().get("sky.vert"));
    auto kps = D3D12Backend::shader_blob(be.shaders().get("sky.frag"));
    sky_pso_ = make_sky_pso(be, kvs.Get(), kps.Get());
    auto cps = D3D12Backend::shader_blob(be.shaders().get("sky_clouds.frag"));
    cloud_pso_ = make_post_pso(be, L"clouds", kvs.Get(), cps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
  }
  {
    try {  // particles are optional: if this does not build, scenes render without them
      auto pvs = D3D12Backend::shader_blob(be.shaders().get("particle.vert"));
      auto pps = D3D12Backend::shader_blob(be.shaders().get("particle.frag"));
      static const wchar_t* pnames[3] = {L"particle_alpha", L"particle_additive", L"particle_premultiplied"};
      for (int k = 0; k < 3; ++k) particle_pso_[k] = make_particle_pso(be, pnames[k], pvs.Get(), pps.Get(), k);
    } catch (const std::exception& e) {
      std::fprintf(stderr, "particle shaders unavailable (%s); particles are not drawn\n", e.what());
    }
  }
  tone_vs_ = D3D12Backend::shader_blob(be.shaders().get("fullscreen.vert"));
  tone_ps_ = D3D12Backend::shader_blob(be.shaders().get("post_tonemap.frag"));
  try {  // morph targets on the GPU; if this does not build, the CPU path stays in use
    auto cs = D3D12Backend::shader_blob(be.shaders().get("morph.comp"));
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = be.bindless_root_signature();
    cd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    morph_pso_ = be.create_compute_pso(L"morph", cd);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "morph compute shader unavailable (%s); morph targets use the CPU path\n", e.what());
  }
  try {  // GPU particle simulation; if this does not build, GPU effects are not simulated
    auto cs = D3D12Backend::shader_blob(be.shaders().get("particle_sim.comp"));
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = be.bindless_root_signature();
    cd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    psim_pso_ = be.create_compute_pso(L"particle_sim", cd);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "particle simulation shader unavailable (%s); GPU particle effects are not simulated\n", e.what());
  }
  try {  // GPU cluster culling + indirect draws; if this does not build, clustered meshes draw their full-detail level
    auto cs = D3D12Backend::shader_blob(be.shaders().get("cluster_cull.comp"));
    D3D12_COMPUTE_PIPELINE_STATE_DESC cd{};
    cd.pRootSignature = be.bindless_root_signature();
    cd.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    cull_pso_ = be.create_compute_pso(L"cluster_cull", cd);
    D3D12_INDIRECT_ARGUMENT_DESC arg{};
    arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC sd{};
    sd.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    sd.NumArgumentDescs = 1;
    sd.pArgumentDescs = &arg;
    check(be.device()->CreateCommandSignature(&sd, nullptr, IID_PPV_ARGS(&cl_sig_)), "CreateCommandSignature");
  } catch (const std::exception& e) {
    cull_pso_.Reset();
    cl_sig_.Reset();
    std::fprintf(stderr, "cluster culling unavailable (%s); clustered meshes draw at full detail\n", e.what());
  }
  try {  // GPU Hi-Z pyramid (SceneRenderOptions::gpu_hiz); without it the option does nothing
    auto hs = D3D12Backend::shader_blob(be.shaders().get("hiz_build.comp"));
    D3D12_COMPUTE_PIPELINE_STATE_DESC hd{};
    hd.pRootSignature = be.bindless_root_signature();
    hd.CS = {hs->GetBufferPointer(), hs->GetBufferSize()};
    hiz_pso_ = be.create_compute_pso(L"hiz_build", hd);
  } catch (const std::exception& e) {
    hiz_pso_.Reset();
    std::fprintf(stderr, "GPU Hi-Z unavailable (%s)\n", e.what());
  }
  {
    auto pvs = D3D12Backend::shader_blob(be.shaders().get("prepass.vert"));
    auto pps = D3D12Backend::shader_blob(be.shaders().get("prepass.frag"));
    prepass_pso_ = make_mesh_pso(be, L"pbr_prepass", pvs.Get(), pps.Get(), false, true, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto spvs = D3D12Backend::shader_blob(be.shaders().get("prepass_skin.vert"));
    prepass_skin_pso_ = make_mesh_pso(be, L"pbr_prepass_skin", spvs.Get(), pps.Get(), false, true, DXGI_FORMAT_R32G32B32A32_FLOAT, true);
    prepass_vs_ = pvs;
    prepass_skin_vs_ = spvs;
    auto sps = D3D12Backend::shader_blob(be.shaders().get("ssao.frag"));
    auto bps = D3D12Backend::shader_blob(be.shaders().get("ssao_blur.frag"));
    auto kps = D3D12Backend::shader_blob(be.shaders().get("bloom.frag"));
    ssao_pso_ = make_post_pso(be, L"post_ssao", tone_vs_.Get(), sps.Get(), DXGI_FORMAT_R32_FLOAT);
    blur_pso_ = make_post_pso(be, L"post_blur", tone_vs_.Get(), bps.Get(), DXGI_FORMAT_R32_FLOAT);
    auto tps = D3D12Backend::shader_blob(be.shaders().get("taa.frag"));
    taa_pso_ = make_post_pso(be, L"post_taa", tone_vs_.Get(), tps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto dps = D3D12Backend::shader_blob(be.shaders().get("dof.frag"));
    dof_pso_ = make_post_pso(be, L"post_dof", tone_vs_.Get(), dps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto shps = D3D12Backend::shader_blob(be.shaders().get("shafts.frag"));
    shafts_pso_ = make_post_pso(be, L"post_shafts", tone_vs_.Get(), shps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    bloom_pso_ = make_post_pso(be, L"post_bloom", tone_vs_.Get(), kps.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto als = D3D12Backend::shader_blob(be.shaders().get("exposure_lum.frag"));
    auto aas = D3D12Backend::shader_blob(be.shaders().get("exposure_adapt.frag"));
    ae_lum_pso_ = make_post_pso(be, L"post_ae_lum", tone_vs_.Get(), als.Get(), DXGI_FORMAT_R32_FLOAT);
    ae_adapt_pso_ = make_post_pso(be, L"post_ae_adapt", tone_vs_.Get(), aas.Get(), DXGI_FORMAT_R32_FLOAT);
  }
  tonemap_pso(D3D12Backend::kBackbufferFormat);
}

D3D12SceneRenderer::D3D12SceneRenderer(D3D12Backend& be, const SceneAssets& assets) : D3D12SceneRenderer(be) {
  set_assets(&assets);
  sync();
}

void D3D12SceneRenderer::release_history() {
  if (!hist_) return;
  be_->wait_idle();
  be_->forget_resource(hist_.Get());
  hist_.Reset();
  hist_w_ = hist_h_ = 0;
  hist_valid_ = false;
}

void D3D12SceneRenderer::release_ae() {
  if (!ae_hist_) return;
  be_->wait_idle();
  be_->forget_resource(ae_hist_.Get());
  ae_hist_.Reset();
  ae_valid_ = false;
}

void D3D12SceneRenderer::ensure_ae() {
  if (ae_hist_) return;
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = 1;
  rd.Height = 1;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R32_FLOAT;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  check(be_->device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&ae_hist_)), "auto exposure");
  ae_valid_ = false;
}

void D3D12SceneRenderer::release_cloud_history() {
  if (!cloud_hist_) return;
  be_->wait_idle();
  be_->forget_resource(cloud_hist_.Get());
  cloud_hist_.Reset();
  cloud_hist_w_ = cloud_hist_h_ = 0;
  cloud_hist_valid_ = false;
}

void D3D12SceneRenderer::ensure_cloud_history(uint32_t w, uint32_t h) {
  if (cloud_hist_ && cloud_hist_w_ == w && cloud_hist_h_ == h) return;
  release_cloud_history();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = w;
  rd.Height = h;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  check(be_->device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&cloud_hist_)), "cloud history");
  cloud_hist_w_ = w;
  cloud_hist_h_ = h;
  cloud_hist_valid_ = false;
}

void D3D12SceneRenderer::ensure_history(uint32_t w, uint32_t h) {
  if (hist_ && hist_w_ == w && hist_h_ == h) return;
  release_history();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC rd{};
  rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  rd.Width = w;
  rd.Height = h;
  rd.DepthOrArraySize = 1;
  rd.MipLevels = 1;
  rd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  rd.SampleDesc = {1, 0};
  rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  check(be_->device()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&hist_)), "taa history");
  hist_w_ = w;
  hist_h_ = h;
  hist_valid_ = false;
}

// Replaced while rendering (the sky's images several times a second while its clock runs): the old texture is released once the frames in flight that
// may still sample it have retired, its bindless slot likewise -- no wait for the GPU.
void D3D12SceneRenderer::release_clouds() {
  if (cloud_slot_ != ~0u) be_->bindless_remove_image(cloud_slot_);
  cloud_slot_ = ~0u;
  be_->retire_resource(std::move(cloud_tex_));
  cloud_tex_.Reset();
  if (cloud_detail_slot_ != ~0u) be_->bindless_remove_image(cloud_detail_slot_);
  cloud_detail_slot_ = ~0u;
  if (cloud_detail_tex_) be_->retire_resource(std::move(cloud_detail_tex_));
  cloud_detail_tex_.Reset();
  cloud_id_ = 0;
}

void D3D12SceneRenderer::release_sky() {
  for (uint32_t* s : {&sky_view_slot_, &sky_aer_slot_}) {
    if (*s != ~0u) be_->bindless_remove_image(*s);
    *s = ~0u;
  }
  be_->retire_resource(std::move(sky_view_tex_));
  be_->retire_resource(std::move(sky_aer_tex_));
  sky_view_tex_.Reset();
  sky_aer_tex_.Reset();
  sky_id_ = 0;
}

void D3D12SceneRenderer::release_gi() {
  for (uint32_t* s : {&gi_irr_slot_, &gi_dist_slot_}) {
    if (*s != ~0u) be_->bindless_remove_image(*s);
    *s = ~0u;
  }
  if (gi_irr_tex_) be_->retire_resource(std::move(gi_irr_tex_));
  if (gi_dist_tex_) be_->retire_resource(std::move(gi_dist_tex_));
  gi_irr_tex_.Reset();
  gi_dist_tex_.Reset();
  gi_id_ = 0;
}

void D3D12SceneRenderer::release_env() {
  if (env_slot_ != ~0u) be_->bindless_remove_image(env_slot_);
  env_slot_ = ~0u;
  be_->retire_resource(std::move(env_tex_));
  env_tex_.Reset();
  env_id_ = 0;
}

void D3D12SceneRenderer::release_clusters() {
  for (uint32_t* slot : {&cl_slot_jobs_, &cl_slot_cmds_, &cl_slot_counts_})
    if (*slot != ~0u) { be_->bindless_remove_buffer(*slot); *slot = ~0u; }
  for (D3D12BufferRef* b : {&cl_jobs_, &cl_cmds_, &cl_counts_})
    if (b->resource) { be_->destroy_device_buffer(*b); *b = {}; }
  cl_indirect_ = false;
  if (hiz_slot_ != ~0u) { be_->bindless_remove_buffer(hiz_slot_); hiz_slot_ = ~0u; }
  if (hiz_buf_.resource) { be_->destroy_device_buffer(hiz_buf_); hiz_buf_ = {}; }
  if (hiz2_slot_ != ~0u) { be_->bindless_remove_buffer(hiz2_slot_); hiz2_slot_ = ~0u; }
  if (hiz2_buf_.resource) { be_->destroy_device_buffer(hiz2_buf_); hiz2_buf_ = {}; }
  for (ShadowHiz& sh : hiz_sh_) {
    if (sh.slot != ~0u) be_->bindless_remove_buffer(sh.slot);
    if (sh.buf.resource) be_->destroy_device_buffer(sh.buf);
  }
  hiz_sh_.clear();
  hiz_ready_ = false;
}

// Size of the GPU pyramid's level 0 (powers of two, so every level halves exactly) and its level count.
static void hiz_dims(uint32_t width, uint32_t height, uint32_t* pw, uint32_t* ph, uint32_t* levels) {
  auto half_pow2 = [](uint32_t n) { uint32_t p = 1; while (p < n) p <<= 1; return std::clamp(p / 2, 16u, 512u); };
  *pw = half_pow2(width);
  *ph = half_pow2(height);
  uint32_t l = 1;
  for (uint32_t m = std::max(*pw, *ph); m > 1; m >>= 1) ++l;
  *levels = l;
}

GpuCullReport D3D12SceneRenderer::cull_report() {
  GpuCullReport r;
  const std::vector<uint32_t> sel = cluster_selected();
  for (size_t i = 0; i < sel.size() && i < last_job_kind_.size(); ++i) {
    const uint8_t k = last_job_kind_[i];
    ++r.jobs[k];
    r.empty[k] += sel[i] == 0;
  }
  return r;
}

std::vector<uint32_t> D3D12SceneRenderer::cluster_selected() {
  be_->wait_idle();
  std::vector<uint32_t> out(cl_job_count_, 0);
  if (cl_readback_.ptr && cl_job_count_ && cl_readback_.size >= size_t(cl_job_count_) * 12) {
    const uint32_t* c = static_cast<const uint32_t*>(cl_readback_.ptr);
    for (uint32_t j = 0; j < cl_job_count_; ++j) out[j] = c[j] + c[2 * cl_job_count_ + j];
  }
  return out;
}

std::vector<uint32_t> D3D12SceneRenderer::cluster_late() {
  be_->wait_idle();
  std::vector<uint32_t> out(cl_job_count_, 0);
  if (cl_readback_.ptr && cl_job_count_ && cl_readback_.size >= size_t(cl_job_count_) * 12) {
    const uint32_t* c = static_cast<const uint32_t*>(cl_readback_.ptr);
    for (uint32_t j = 0; j < cl_job_count_; ++j) out[j] = c[2 * cl_job_count_ + j];
  }
  return out;
}

D3D12SceneRenderer::~D3D12SceneRenderer() {
  be_->wait_idle();
  release_clusters();
  for (auto& kv : gpu_sets_) release_gpu_set(kv.second);
  gpu_sets_.clear();
  if (gpu_data_slot_ != ~0u) be_->bindless_remove_buffer(gpu_data_slot_);
  if (gpu_data_.resource) be_->destroy_device_buffer(gpu_data_);
  release_content();
  release_env();
  release_sky();
  release_gi();
  release_clouds();
  release_history();
  release_cloud_history();
  release_ae();
  be_->bindless_remove_image(white_slot_);
}

ID3D12PipelineState* D3D12SceneRenderer::tonemap_pso(DXGI_FORMAT fmt) {
  auto it = tone_pso_.find(int(fmt));
  if (it != tone_pso_.end()) return it->second.Get();
  const std::wstring name = L"scene_tonemap_" + std::to_wstring(int(fmt));
  return (tone_pso_[int(fmt)] = make_post_pso(*be_, name.c_str(), tone_vs_.Get(), tone_ps_.Get(), fmt)).Get();
}

void D3D12SceneRenderer::release_content() {
  be_->wait_idle();
  for (uint32_t s : slots_) be_->bindless_remove_image(s);
  slots_.clear();
  tex_slot_.clear();
  tex_rev_.clear();
  textures_.clear();
  for (GpuMesh& m : meshes_)
    for (uint32_t slot : {m.slot_dst, m.slot_base, m.slot_delta, m.slot_clusters})
      if (slot != ~0u) be_->bindless_remove_buffer(slot);
  meshes_.clear();
  morph_pending_.clear();
}

void D3D12SceneRenderer::set_assets(const SceneAssets* assets) {
  release_content();
  assets_ = assets;
}

void D3D12SceneRenderer::create_mesh_buffers(const MeshData& m, GpuMesh* out) {
  D3D12Backend& be = *be_;
  GpuMesh& g = *out;
  g.icount = m.indices.size(); g.ccount = m.clusters.size(); g.layout_rev = m.layout_revision;
  if (!m.vertices.empty() && !m.indices.empty()) {
    const size_t vb = m.vertices.size() * sizeof(Vertex), ib = m.indices.size() * sizeof(uint32_t);
    ++up_meshes_;
    up_bytes_ += vb + ib + m.clusters.size() * sizeof(ClusterInfo) + m.skin.size() * sizeof(SkinVertex);
    g.vertices = upload_buffer(be, m.vertices.data(), vb, !m.morphs.empty());
    g.indices = upload_buffer(be, m.indices.data(), ib);
    g.vbv = {g.vertices->GetGPUVirtualAddress(), UINT(vb), UINT(sizeof(Vertex))};
    g.ibv = {g.indices->GetGPUVirtualAddress(), UINT(ib), DXGI_FORMAT_R32_UINT};
    if (!m.clusters.empty()) {
      const size_t cb = m.clusters.size() * sizeof(ClusterInfo);
      g.clusters = upload_buffer(be, m.clusters.data(), cb, true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      g.slot_clusters = be.bindless_add_buffer(g.clusters.Get(), cb);
    }
    if (m.skin.size() == m.vertices.size()) {
      const size_t sb = m.skin.size() * sizeof(SkinVertex);
      g.skin = upload_buffer(be, m.skin.data(), sb);
      g.skin_vbv = {g.skin->GetGPUVirtualAddress(), UINT(sb), UINT(sizeof(SkinVertex))};
    }
  }
  g.vertex_count = m.vertices.size();
}

void D3D12SceneRenderer::sync() {
  if (!assets_) return;
  struct Timer {
    double* acc;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Timer() { *acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
  } sync_timer{&sync_ms_};
  D3D12Backend& be = *be_;
  for (size_t i = meshes_.size(); i < assets_->meshes.size(); ++i) {
    const MeshData& m = assets_->meshes[i];
    GpuMesh g;
    create_mesh_buffers(m, &g);
    g.revision = m.morph_gpu ? m.revision - 1 : m.revision;  // (a GPU-morphed mesh still needs its first blend)
    g.vertex_count = m.vertices.size();
    meshes_.push_back(std::move(g));
  }
  for (size_t i = 0; i < meshes_.size() && i < assets_->meshes.size(); ++i) {  // morphed meshes
    const MeshData& m = assets_->meshes[i];
    GpuMesh& g = meshes_[i];
    if (g.revision == m.revision) continue;
    g.revision = m.revision;
    if (m.morph_gpu && morph_pso_ && g.vertices && !m.base.empty() && m.base.size() == g.vertex_count && !m.morphs.empty()) {  // blended by a compute pass in the next frame
      if (!g.base) {
        const size_t nv = m.base.size(), nt = std::min<size_t>(m.morphs.size(), 24);
        std::vector<float> deltas(nt * nv * 6, 0.f);
        for (size_t t = 0; t < nt; ++t) {
          const MorphTargetData& mt = m.morphs[t];
          for (size_t v = 0; v < nv; ++v)
            for (size_t a = 0; a < 3; ++a) {
              if (mt.dpos.size() == nv * 3) deltas[(t * nv + v) * 6 + a] = mt.dpos[v * 3 + a];
              if (mt.dnorm.size() == nv * 3) { deltas[(t * nv + v) * 6 + 3 + a] = mt.dnorm[v * 3 + a]; g.morph_flags |= 1u; }
            }
        }
        g.base = upload_buffer(be, m.base.data(), nv * sizeof(Vertex), true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g.deltas = upload_buffer(be, deltas.data(), std::max<size_t>(deltas.size(), 1) * 4, true, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        g.slot_dst = be.bindless_add_buffer(g.vertices.Get(), nv * sizeof(Vertex));
        g.slot_base = be.bindless_add_buffer(g.base.Get(), nv * sizeof(Vertex));
        g.slot_delta = be.bindless_add_buffer(g.deltas.Get(), std::max<size_t>(deltas.size(), 1) * 4);
        g.targets = uint32_t(nt);
      }
      std::fill(std::begin(g.pending_w), std::end(g.pending_w), 0.f);
      for (size_t t = 0; t < m.morph_applied.size() && t < 24; ++t) g.pending_w[t] = m.morph_applied[t];
      if (std::find(morph_pending_.begin(), morph_pending_.end(), uint32_t(i)) == morph_pending_.end()) morph_pending_.push_back(uint32_t(i));
    } else if (m.vertices.size() != g.vertex_count || m.indices.size() != g.icount || m.clusters.size() != g.ccount || m.layout_revision != g.layout_rev) {  // rebuilt (re-clustered): new buffers
      if (g.slot_clusters != ~0u) be.bindless_remove_buffer(g.slot_clusters);
      be.retire_resource(std::move(g.vertices)); be.retire_resource(std::move(g.indices)); be.retire_resource(std::move(g.skin)); be.retire_resource(std::move(g.clusters));  // freed once the frames in flight are done with them
      g.vertices.Reset(); g.indices.Reset(); g.skin.Reset(); g.clusters.Reset();
      g.slot_clusters = ~0u;
      create_mesh_buffers(m, &g);
    } else if (g.vertices && m.vertices.size() == g.vertex_count) {  // CPU morphing: a fresh vertex buffer, the old one is retired
      const size_t vb = m.vertices.size() * sizeof(Vertex);
      be.retire_resource(std::move(g.vertices));   // frames in flight may still read the old buffer
      g.vertices = upload_buffer(be, m.vertices.data(), vb);
      g.vbv = {g.vertices->GetGPUVirtualAddress(), UINT(vb), UINT(sizeof(Vertex))};
    }
  }
  tex_slot_.resize(textures_.size(), kNone);
  for (size_t i = 0; i < textures_.size() && i < assets_->textures.size(); ++i) {  // textures rewritten in place (TextureData::revision, e.g. a painted terrain): upload again
    const TextureData& td = assets_->textures[i];
    if (td.revision == tex_rev_[i] || td.mips.empty()) continue;
    if (tex_slot_[i] != kNone) {
      be.bindless_remove_image(tex_slot_[i]);
      slots_.erase(std::remove(slots_.begin(), slots_.end(), tex_slot_[i]), slots_.end());
      tex_slot_[i] = kNone;
    }
    be.retire_resource(std::move(textures_[i]));   // frames in flight may still sample the old resource: freed after they retire
    textures_[i] = upload_texture(be, td);
    tex_rev_[i] = td.revision;
  }
  for (size_t i = textures_.size(); i < assets_->textures.size(); ++i) {
    textures_.push_back(upload_texture(be, assets_->textures[i]));
    tex_rev_.push_back(assets_->textures[i].revision);
  }
  tex_slot_.resize(assets_->textures.size(), kNone);
  for (const MaterialData& m : assets_->materials)
    for (int t : {m.texture, m.mr_texture, m.normal_texture, m.occlusion_texture, m.emissive_texture}) {
      if (t < 0 || size_t(t) >= textures_.size() || tex_slot_[size_t(t)] != kNone) continue;
      tex_slot_[size_t(t)] = be.bindless_add_image(textures_[size_t(t)].Get());
      slots_.push_back(tex_slot_[size_t(t)]);
    }
  for (const MaterialData& m : assets_->materials)  // detail pattern and its weights (the shader picks their samplers itself)
    for (int t : {m.detail_texture, m.splat_texture, m.splat_texture2, m.layers[0].albedo, m.layers[0].normal, m.layers[1].albedo, m.layers[1].normal,
                  m.layers[2].albedo, m.layers[2].normal, m.layers[3].albedo, m.layers[3].normal, m.layers[4].albedo, m.layers[4].normal,
                  m.layers[5].albedo, m.layers[5].normal, m.layers[6].albedo, m.layers[6].normal, m.layers[7].albedo, m.layers[7].normal}) {
      if (t < 0 || size_t(t) >= textures_.size() || tex_slot_[size_t(t)] != kNone) continue;
      tex_slot_[size_t(t)] = be.bindless_add_image(textures_[size_t(t)].Get());
      slots_.push_back(tex_slot_[size_t(t)]);
    }
}

ComPtr<ID3D12Resource> D3D12SceneRenderer::upload_buffer(D3D12Backend& be, const void* data, size_t size, bool uav, D3D12_RESOURCE_STATES final_state) {
  ID3D12Device* dev = be.device();
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = size;
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  if (uav) bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ComPtr<ID3D12Resource> dst;
  // Buffers always start in COMMON; the first CopyBufferRegion promotes them to COPY_DEST implicitly.
  check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&dst)), "CreateCommittedResource(buffer)");
  void* mapped = nullptr;
  ComPtr<ID3D12Resource> staging = make_upload(dev, size, &mapped);
  std::memcpy(mapped, data, size);
  be.submit_async([&](ID3D12GraphicsCommandList* cl) {
    cl->CopyBufferRegion(dst.Get(), 0, staging.Get(), 0, size);
    D3D12_RESOURCE_BARRIER b = transition(dst.Get(), D3D12_RESOURCE_STATE_COPY_DEST, final_state);
    cl->ResourceBarrier(1, &b);
  }, {staging});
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
  switch (t.format) {  // block-compressed formats need a top level that is a multiple of 4 (asset/texture_process.h only compresses those)
    case TextureFormat::BC1: td.Format = t.srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM; break;
    case TextureFormat::BC3: td.Format = t.srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM; break;
    case TextureFormat::BC4: td.Format = DXGI_FORMAT_BC4_UNORM; break;
    case TextureFormat::BC5: td.Format = DXGI_FORMAT_BC5_UNORM; break;
    case TextureFormat::BC7: td.Format = t.srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM; break;
    case TextureFormat::RGBA8:
      td.Format = t.half_float ? DXGI_FORMAT_R16G16B16A16_FLOAT : (t.srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM);
      break;
  }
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
  be.submit_async([&](ID3D12GraphicsCommandList* cl) {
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
  }, {staging});
  return tex;
}

uint32_t D3D12SceneRenderer::texture_slot(int texture) const {
  if (texture >= 0 && size_t(texture) < tex_slot_.size() && tex_slot_[size_t(texture)] != kNone) return tex_slot_[size_t(texture)];
  return white_slot_;
}

D3D12_GPU_VIRTUAL_ADDRESS D3D12SceneRenderer::upload_block(const std::vector<float>& data) {
  BlockBuf& b = blocks_[block_next_++ % kBlockRing];
  const size_t bytes = data.size() * sizeof(float);
  if (b.capacity < bytes) {
    be_->retire_resource(std::move(b.resource));   // frames in flight may still read it
    size_t cap = std::max<size_t>(b.capacity * 2, 64 * 1024);
    while (cap < bytes) cap *= 2;
    b.resource = make_upload(be_->device(), cap, &b.ptr);
    b.capacity = cap;
  }
  std::memcpy(b.ptr, data.data(), bytes);
  return b.resource->GetGPUVirtualAddress();
}

D3D12BufferRef D3D12SceneRenderer::make_uav_buffer(uint64_t bytes) {
  D3D12BufferRef b = be_->create_device_buffer(bytes);
  be_->submit_async([&](ID3D12GraphicsCommandList* cl) {
    D3D12_RESOURCE_BARRIER bar = transition(b.resource, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cl->ResourceBarrier(1, &bar);
  });
  return b;  // (bindless buffers are UAV views: this class keeps them in UNORDERED_ACCESS by hand, outside the graph's tracking)
}

void D3D12SceneRenderer::release_gpu_set(GpuSet& s) {
  for (GpuEmitter& e : s.em) {
    if (e.slot_state != ~0u) be_->bindless_remove_buffer(e.slot_state);
    if (e.slot_inst != ~0u) be_->bindless_remove_buffer(e.slot_inst);
    if (e.state.resource) be_->destroy_device_buffer(e.state);
    if (e.inst.resource) be_->destroy_device_buffer(e.inst);
    e = GpuEmitter{};
  }
  s.em.clear();
}

bool D3D12SceneRenderer::particle_state(uint64_t key, uint32_t emitter, std::vector<float>* words) {
  auto it = gpu_sets_.find(key);
  if (it == gpu_sets_.end() || emitter >= it->second.em.size() || !it->second.em[emitter].readback.ptr) return false;
  be_->wait_idle();
  const GpuEmitter& e = it->second.em[emitter];
  words->resize(size_t(e.capacity) * gpu_particles::kStateWords);
  std::memcpy(words->data(), e.readback.ptr, words->size() * sizeof(float));
  return true;
}

D3D12_VERTEX_BUFFER_VIEW D3D12SceneRenderer::upload_particles(const std::vector<ParticleInstance>& inst) {
  ParticleBuf& b = particle_bufs_[particle_next_++ % 4];
  const size_t bytes = inst.size() * sizeof(ParticleInstance);
  if (b.capacity < bytes) {
    be_->wait_idle();
    size_t cap = std::max<size_t>(b.capacity * 2, 256 * 1024);
    while (cap < bytes) cap *= 2;
    b.resource = make_upload(be_->device(), cap, &b.ptr);
    b.capacity = cap;
  }
  std::memcpy(b.ptr, inst.data(), bytes);
  return {b.resource->GetGPUVirtualAddress(), UINT(bytes), UINT(sizeof(ParticleInstance))};
}

SceneRenderStats D3D12SceneRenderer::render(D3D12Backend& be, World& world, Entity camera, const float clear[3]) {
  SceneRenderOptions opt;
  if (clear)
    for (int i = 0; i < 3; ++i) opt.clear_color[i] = clear[i];
  return render(be, world, camera, opt);
}

SceneRenderStats D3D12SceneRenderer::render(D3D12Backend& be, World& world, Entity camera, const SceneRenderOptions& options) {
  const float aspect = float(be.width()) / float(std::max(be.height(), 1u));
  ViewSpec view;
  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  SceneRenderOptions opt = options;
  opt.draw_scene = view_from_camera(world, camera, aspect, &view);  // no usable camera: just the cleared background
  SceneRenderStats stats = add_passes(g, world, view, bb, be.width(), be.height(), opt);
  be.bind_backbuffer(bb);
  CompiledGraph plan = g.compile();
  g.execute(plan, be);
  return stats;
}

SceneRenderStats D3D12SceneRenderer::add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle bb, uint32_t width,
                                                uint32_t height, const SceneRenderOptions& opt) {
  update_graphs();
  struct FrameState {
    DrawList dl;
    std::vector<SceneLight> lights;
    std::vector<std::vector<DrawItem>> tile_casters;  // per shadow-atlas tile
    Environment env;
    ShadowSetup shadow;
    uint32_t shadow_slot = ~0u;
    uint32_t env_slot = ~0u;
    uint32_t ao_slot = ~0u;
    bool two_phase = false;  // late re-test of the clusters only the old pyramid hid (SceneRenderOptions::hiz_two_phase)
    Mat4 unjit_vp, prev_vp;  // TAA: this and the previous frame's view-projection without jitter
    SkinPalette palette;     // joint matrices of the skins in use
    std::vector<uint32_t> transient_slots;  // bindless slots added this frame; freed together once the last pass has recorded
    D3D12_GPU_VIRTUAL_ADDRESS block = 0;
    ParticleFrame particles;
    WindFrame wind;
    float time = 0.f;   // SceneRenderOptions::time
    SkyFrame sky;   // valid when has_sky (its table pointers are not used after the upload)
    bool has_sky = false;
    GiFrame gi;     // valid when has_gi (its atlas pointers are cleared after the upload)
    bool has_gi = false;
    std::vector<MaterialData> extra_materials;  // tinted copies of materials made for mesh particles (indices follow the assets')
    struct GpuJob {
      GpuEmitter* em;
      const GpuEmitterRun* run;
      uint32_t base;   // float offset of the run's data in the frame's upload
      bool clear;      // zero the state before the steps (new buffers, play())
    };
    std::vector<GpuJob> gpu_jobs;
    ID3D12Resource* gpu_upload = nullptr;
    size_t gpu_upload_bytes = 0;
    // GPU cluster culling: one job per (clustered draw, view); draws find theirs by the DrawItem's address (the lists are not modified after this point)
    std::unordered_map<const DrawItem*, uint32_t> cl_job_of;
    std::vector<float> cl_data;          // 72 floats per job, then the depth pyramid (see shaders/cluster_cull.comp)
    std::vector<uint32_t> cl_cmd_base;   // per job: first command of its slice
    uint32_t cl_commands = 0;
    std::vector<uint8_t> job_kind;   // GpuCullReport kind per job
    uint32_t first_item_job = 0, item_jobs = 0;   // whole-item occlusion jobs (non-clustered submeshes), the last jobs
    ID3D12Resource* cl_upload = nullptr;
  };
  auto st = std::make_shared<FrameState>();
  st->env = opt.env;
  const bool scene = assets_ && opt.draw_scene;
  if (scene && opt.particles) st->particles = *opt.particles;
  if (scene && opt.wind) st->wind = *opt.wind;
  st->time = opt.time;
  if (scene && psim_pso_ && !st->particles.gpu.empty()) {  // GPU particles: make sure every emitter has its buffers and gather this frame's data into one upload
    using namespace gpu_particles;
    ++gpu_frame_;
    size_t total = 0;
    for (const GpuParticleSet& set : st->particles.gpu)
      for (const GpuEmitterRun& run : set.emitters) total += run.data.size();
    ParticleBuf& up = gpu_upload_[gpu_upload_next_++ % 4];
    const size_t bytes = std::max<size_t>(total * sizeof(float), 4);
    if (up.capacity < bytes) {
      be_->retire_resource(std::move(up.resource));
      size_t cap = std::max<size_t>(up.capacity * 2, 256 * 1024);
      while (cap < bytes) cap *= 2;
      up.resource = make_upload(be_->device(), cap, &up.ptr);
      up.capacity = cap;
    }
    if (gpu_data_.size < bytes) {  // the device-side copy of the upload
      if (gpu_data_slot_ != ~0u) be_->bindless_remove_buffer(gpu_data_slot_);
      if (gpu_data_.resource) be_->retire_device_buffer(gpu_data_);
      size_t cap = std::max<size_t>(gpu_data_.size * 2, 256 * 1024);
      while (cap < bytes) cap *= 2;
      gpu_data_ = make_uav_buffer(cap);
      gpu_data_slot_ = be_->bindless_add_buffer(gpu_data_.resource, gpu_data_.size);
    }
    uint32_t base = 0;
    for (const GpuParticleSet& set : st->particles.gpu) {
      GpuSet& gs = gpu_sets_[set.key];
      gs.last_frame = gpu_frame_;
      if (gs.em.size() != set.emitters.size()) {
        release_gpu_set(gs);
        gs.em.resize(set.emitters.size());
      }
      for (size_t i = 0; i < set.emitters.size(); ++i) {
        const GpuEmitterRun& run = set.emitters[i];
        GpuEmitter& e = gs.em[i];
        bool fresh = false;
        if (e.capacity != run.capacity) {
          if (e.slot_state != ~0u) be_->bindless_remove_buffer(e.slot_state);
          if (e.slot_inst != ~0u) be_->bindless_remove_buffer(e.slot_inst);
          if (e.state.resource) be_->destroy_device_buffer(e.state);
          if (e.inst.resource) be_->destroy_device_buffer(e.inst);
          e.state = make_uav_buffer(uint64_t(run.capacity) * kStateWords * 4);
          e.inst = make_uav_buffer(uint64_t(run.capacity) * kInstanceWords * 4);
          e.slot_state = be_->bindless_add_buffer(e.state.resource, e.state.size);
          e.slot_inst = be_->bindless_add_buffer(e.inst.resource, e.inst.size);
          e.capacity = run.capacity;
          e.inst_vb = false;
          e.readback = {};
          fresh = true;
        }
        if (gpu_readback_ && !e.readback.ptr) e.readback = be_->create_host_buffer(uint64_t(run.capacity) * kStateWords * 4);
        std::memcpy(static_cast<float*>(up.ptr) + base, run.data.data(), run.data.size() * sizeof(float));
        st->gpu_jobs.push_back({&e, &run, base, set.reset || fresh});
        base += uint32_t(run.data.size());
      }
    }
    st->gpu_upload = up.resource.Get();
    st->gpu_upload_bytes = size_t(base) * sizeof(float);
    for (auto it = gpu_sets_.begin(); it != gpu_sets_.end();) {  // effects that stopped appearing
      if (it->second.last_frame + 4 < gpu_frame_) {
        be_->wait_idle();
        release_gpu_set(it->second);
        it = gpu_sets_.erase(it);
      } else ++it;
    }
  }
  Mat4 unjit_vp{};
  uint32_t occluded = 0, lod_draws = 0;
  // HDR environment: (re)upload when the map changed
  if (opt.env.map && opt.env.map->id != env_id_) {
    release_env();
    env_tex_ = upload_texture(*be_, opt.env.map->texture);
    env_slot_ = be_->bindless_add_image(env_tex_.Get());
    env_id_ = opt.env.map->id;
  } else if (!opt.env.map && env_tex_) {
    release_env();
  }
  st->env_slot = opt.env.map ? env_slot_ : ~0u;
  // physical sky: (re)upload its tables when they changed
  if (opt.sky && opt.sky->view_lut && opt.sky->aerial_lut && opt.sky->lut_id != sky_id_) {
    release_sky();
    sky_view_tex_ = upload_texture(*be_, *opt.sky->view_lut);
    sky_view_slot_ = be_->bindless_add_image(sky_view_tex_.Get());
    sky_aer_tex_ = upload_texture(*be_, *opt.sky->aerial_lut);
    sky_aer_slot_ = be_->bindless_add_image(sky_aer_tex_.Get());
    sky_id_ = opt.sky->lut_id;
  } else if (!opt.sky && sky_view_tex_) {
    release_sky();
  }
  if (opt.sky && opt.sky->cloud_noise && opt.sky->cloud_noise_id != cloud_id_) {
    release_clouds();
    cloud_tex_ = upload_texture(*be_, *opt.sky->cloud_noise);
    cloud_slot_ = be_->bindless_add_image(cloud_tex_.Get());
    if (opt.sky->cloud_detail) {
      cloud_detail_tex_ = upload_texture(*be_, *opt.sky->cloud_detail);
      cloud_detail_slot_ = be_->bindless_add_image(cloud_detail_tex_.Get());
    }
    cloud_id_ = opt.sky->cloud_noise_id;
  }
  // Lumina GI: (re)upload the probe atlases when they changed
  if (opt.gi && opt.gi->irradiance && opt.gi->distance && opt.gi->id != gi_id_) {
    release_gi();
    gi_irr_tex_ = upload_texture(*be_, *opt.gi->irradiance);
    gi_irr_slot_ = be_->bindless_add_image(gi_irr_tex_.Get());
    gi_dist_tex_ = upload_texture(*be_, *opt.gi->distance);
    gi_dist_slot_ = be_->bindless_add_image(gi_dist_tex_.Get());
    gi_id_ = opt.gi->id;
  } else if (!opt.gi && gi_irr_tex_) {
    release_gi();
  }
  st->has_gi = opt.gi && gi_irr_tex_;
  if (st->has_gi) { st->gi = *opt.gi; st->gi.irradiance = st->gi.distance = nullptr; }
  st->has_sky = opt.sky && sky_view_tex_;
  if (st->has_sky) st->sky = *opt.sky;
  if (scene) {
    st->palette = build_skin_palette(world, *assets_);
    ViewSpec lod_view = view;
    lod_view.lod_scale = opt.lod_scale;
    lod_view.force_lod = opt.force_lod;
    st->dl = build_draw_list(world, *assets_, lod_view, &st->palette);
    for (const DrawItem& it : st->dl.opaque) lod_draws += it.lod > 0;
    for (const DrawItem& it : st->dl.blend) lod_draws += it.lod > 0;
    if (!st->particles.meshes.empty()) append_particle_meshes(&st->dl, *assets_, st->particles, &st->extra_materials);
    if (opt.occlusion) {
      const size_t before = st->dl.opaque.size();
      opt.occlusion->cull(&st->dl, *assets_, width, height);
      occluded = uint32_t(before - st->dl.opaque.size());
    }
    if (opt.taa) {
      unjit_vp = st->dl.view_proj;
      st->unjit_vp = unjit_vp;
      const float jx = (halton(taa_frame_ % 8, 2) - 0.5f) * 2.f / float(width), jy = (halton(taa_frame_ % 8, 3) - 0.5f) * 2.f / float(height);
      st->dl.proj = jitter_projection(st->dl.proj, jx, jy);
      st->dl.view_proj = st->dl.proj * st->dl.view;
    }
    if (opt.taa) motion_.apply(&st->dl, &st->palette);
    else motion_.reset();
    st->lights = gather_lights(world, opt.env, opt.shadows);
    append_particle_lights(&st->lights, st->particles);
    const std::vector<DrawItem> casters = opt.shadows ? build_shadow_casters(world, *assets_, &st->palette, &lod_view) : std::vector<DrawItem>{};
    st->shadow = build_shadow_setup(world, *assets_, st->lights, view, casters, opt.shadows);
    for (const ShadowTile& t : st->shadow.tiles) st->tile_casters.push_back(cull_casters(casters, *assets_, t.view_proj));
  }
  if (scene && opt.clusters && gpu_clusters()) {  // GPU cluster culling jobs
    const float pxs = 0.5f * float(height) * st->dl.proj.at(1, 1);
    float planes[6][4];
    frustum_planes_normalized(st->dl.view_proj, planes);
    auto add = [&](const DrawItem& it, bool frustum) {
      if (it.mesh >= meshes_.size() || it.mesh >= assets_->meshes.size() || it.submesh >= assets_->meshes[it.mesh].submeshes.size()) return;
      const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
      const GpuMesh& gm = meshes_[it.mesh];
      if (!sm.cluster_count || gm.slot_clusters == ~0u || !gm.vertices) return;
      if (it.skin_offset != ~0u && sm.skinned) return;
      const uint32_t job = uint32_t(st->cl_cmd_base.size());
      st->cl_job_of[&it] = job;
      st->cl_cmd_base.push_back(st->cl_commands);
      st->cl_commands += sm.cluster_count;
      cluster_jobs::append_job(&st->cl_data, gm.slot_clusters, sm.cluster_count, st->cl_cmd_base.back(), frustum ? cluster_jobs::kFlagFrustumOcclusion : 0u, it.model, pxs,
                               opt.cluster_pixels, st->dl.camera_position, planes);
    };
    for (const DrawItem& it : st->dl.opaque) add(it, true);
    for (const DrawItem& it : st->dl.blend) add(it, true);
    st->job_kind.assign(st->cl_cmd_base.size(), 0);
    // Shadow tiles: a pyramid per tile from last frame's shadow atlas (see the hiz_build_shadow pass), valid while the light looks the same way
    std::vector<uint8_t> sh_use(st->tile_casters.size(), 0);
    const bool sh_hiz = opt.gpu_hiz && opt.shadows && cull_pso_ && hiz_pso_ && !st->shadow.tiles.empty() && st->tile_casters.size() == st->shadow.tiles.size();
    if (sh_hiz) {
      if (hiz_sh_.size() < st->shadow.tiles.size()) hiz_sh_.resize(st->shadow.tiles.size());
      for (size_t t = 0; t < st->shadow.tiles.size(); ++t) {
        ShadowHiz& sh = hiz_sh_[t];
        const ShadowTile& tile = st->shadow.tiles[t];
        uint32_t pw = 0, ph = 0, pl = 0;
        hiz_dims(tile.rect[2], tile.rect[2], &pw, &ph, &pl);
        if (sh.w != pw || sh.h != ph || !sh.buf.resource) {
          if (sh.slot != ~0u) be_->bindless_remove_buffer(sh.slot);
          if (sh.buf.resource) be_->retire_device_buffer(sh.buf);
          size_t words = 0;
          for (uint32_t l = 0; l < pl; ++l) words += size_t(std::max(pw >> l, 1u)) * std::max(ph >> l, 1u);
          sh.buf = make_uav_buffer(words * 4);
          sh.slot = be_->bindless_add_buffer(sh.buf.resource, sh.buf.size);
          sh.w = pw; sh.h = ph; sh.levels = pl;
          sh.ready = false;
        }
        sh_use[t] = sh.ready && cluster_jobs::shadow_view_compatible(sh.vp, sh.perspective, tile.view_proj, tile.perspective != 0.f);
      }
    }
    auto fill_tile_job = [&](float* f, const ShadowHiz& sh) { cluster_jobs::set_tile_pyramid(f, sh.w, sh.h, sh.levels, sh.vp, sh.slot); };
    for (size_t t = 0; t < st->tile_casters.size(); ++t) {
      const uint32_t j0 = uint32_t(st->cl_cmd_base.size());
      for (const DrawItem& it : st->tile_casters[t]) add(it, false);
      st->job_kind.resize(st->cl_cmd_base.size(), 2);
      if (sh_use[t]) for (uint32_t j = j0; j < st->cl_cmd_base.size(); ++j) fill_tile_job(st->cl_data.data() + size_t(j) * 72, hiz_sh_[t]);
    }
    // GPU Hi-Z: the pyramid of the previous frame's depth, in its own buffer (hiz_build.comp writes it at the end of this frame's passes)
    uint32_t hiz_pw = 0, hiz_ph = 0, hiz_pl = 0;
    hiz_dims(width, height, &hiz_pw, &hiz_ph, &hiz_pl);
    // Item jobs: plain (non-clustered) opaque and blended submeshes of the main view, and the casters of every shadow tile that has a pyramid, get one job with one synthetic
    // cluster so the same shader occlusion-tests them as a whole
    const bool main_items = opt.gpu_hiz && cull_pso_ && hiz_pso_ && hiz_ready_ && hiz_w_ == hiz_pw && hiz_h_ == hiz_ph;
    bool any_tile = false;
    for (uint8_t u : sh_use) any_tile = any_tile || u;
    if (main_items || any_tile) {
      struct ItemRef { const DrawItem* it; int tile; };
      std::vector<ItemRef> items;
      auto eligible = [&](const DrawItem& it) {
        if (it.mesh >= meshes_.size() || it.mesh >= assets_->meshes.size() || it.submesh >= assets_->meshes[it.mesh].submeshes.size()) return false;
        const MeshData& md = assets_->meshes[it.mesh];
        const SubMesh& sm = md.submeshes[it.submesh];
        return !(sm.cluster_count || sm.index_count == 0 || sm.skinned || !md.morphs.empty() || !meshes_[it.mesh].vertices);
      };
      if (main_items) {
        for (const DrawItem& it : st->dl.opaque) if (eligible(it)) items.push_back({&it, -1});
        for (const DrawItem& it : st->dl.blend) if (eligible(it)) items.push_back({&it, -1});
      }
      for (size_t t = 0; t < st->tile_casters.size(); ++t)
        if (sh_use[t]) for (const DrawItem& it : st->tile_casters[t]) if (eligible(it)) items.push_back({&it, int(t)});
      st->first_item_job = uint32_t(st->cl_cmd_base.size());
      st->item_jobs = uint32_t(items.size());
      for (const ItemRef& ir : items) {
        const DrawItem& it = *ir.it;
        const uint32_t job = uint32_t(st->cl_cmd_base.size());
        st->cl_job_of[&it] = job;
        st->cl_cmd_base.push_back(st->cl_commands);
        st->job_kind.push_back(ir.tile >= 0 ? 3 : 1);
        st->cl_commands += 1;
        float* f = cluster_jobs::append_job(&st->cl_data, cl_slot_jobs_, 1, st->cl_cmd_base.back(), cluster_jobs::kFlagFrustumOcclusion | cluster_jobs::kFlagItem, it.model,
                                            pxs, opt.cluster_pixels, st->dl.camera_position, planes);
        if (ir.tile >= 0) fill_tile_job(f, hiz_sh_[size_t(ir.tile)]);
      }
      // their records follow the last job: bounding sphere, error 0 (always accepted), no parent, the submesh's index range and base vertex
      const uint32_t rec0 = uint32_t(st->cl_data.size());
      for (size_t k = 0; k < items.size(); ++k) {
        const MeshData& imd = assets_->meshes[items[k].it->mesh];
        const SubMesh& sm = imd.submeshes[items[k].it->submesh];
        uint32_t first = 0, count = 0;
        lod_range(imd, sm, items[k].it->lod, &first, &count);
        cluster_jobs::append_item_record(&st->cl_data, sm, first, count);
        const uint32_t off = rec0 + uint32_t(k) * 12;
        std::memcpy(st->cl_data.data() + (st->first_item_job + k) * 72 + 69, &off, 4);
      }
    }
    if (opt.gpu_hiz && hiz_pso_ && !st->cl_cmd_base.empty() && (hiz_w_ != hiz_pw || hiz_h_ != hiz_ph || !hiz_buf_.resource)) {
      be_->wait_idle();
      if (hiz_slot_ != ~0u) be_->bindless_remove_buffer(hiz_slot_);
      if (hiz_buf_.resource) be_->destroy_device_buffer(hiz_buf_);
      size_t words = 0;
      for (uint32_t l = 0; l < hiz_pl; ++l) words += size_t(std::max(hiz_pw >> l, 1u)) * std::max(hiz_ph >> l, 1u);
      hiz_buf_ = make_uav_buffer(words * 4);
      hiz_slot_ = be_->bindless_add_buffer(hiz_buf_.resource, hiz_buf_.size);
      hiz_w_ = hiz_pw; hiz_h_ = hiz_ph; hiz_levels_ = hiz_pl;
      hiz_ready_ = false;
      if (hiz2_slot_ != ~0u) { be_->bindless_remove_buffer(hiz2_slot_); hiz2_slot_ = ~0u; }
      if (hiz2_buf_.resource) { be_->destroy_device_buffer(hiz2_buf_); hiz2_buf_ = {}; }
    }
    if (opt.gpu_hiz && hiz_pso_ && opt.hiz_two_phase && hiz_buf_.resource && !hiz2_buf_.resource && !st->cl_cmd_base.empty()) {
      size_t words = 0;
      for (uint32_t l = 0; l < hiz_pl; ++l) words += size_t(std::max(hiz_pw >> l, 1u)) * std::max(hiz_ph >> l, 1u);
      hiz2_buf_ = make_uav_buffer(words * 4);
      hiz2_slot_ = be_->bindless_add_buffer(hiz2_buf_.resource, hiz2_buf_.size);
    }
    st->two_phase = opt.gpu_hiz && opt.hiz_two_phase && hiz_pso_ && hiz2_buf_.resource && !st->cl_cmd_base.empty();
    if (opt.gpu_hiz && hiz_pso_ && hiz_ready_ && hiz_w_ == hiz_pw && hiz_h_ == hiz_ph && !st->cl_cmd_base.empty()) {
      for (uint32_t j = 0; j < st->cl_cmd_base.size(); ++j) {
        float* f = st->cl_data.data() + size_t(j) * 72;
        uint32_t fl;
        std::memcpy(&fl, f + 3, 4);
        if (!(fl & 1u) || (fl & 8u)) continue;
        const uint32_t w[4] = {0, hiz_w_, hiz_h_, hiz_levels_};
        std::memcpy(f + 48, w, sizeof w);
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) f[52 + r * 4 + c] = hiz_vp_.at(r, c);
        const uint32_t slot1 = hiz_slot_ + 1;
        std::memcpy(f + 68, &slot1, 4);
        if (st->two_phase) { fl |= 2u; std::memcpy(f + 3, &fl, 4); }   // queue what only the old pyramid hides
      }
    } else if (opt.occlusion && !st->cl_cmd_base.empty()) {  // the occluders' depth pyramid, appended to the jobs: main-view jobs test their clusters against it
      OcclusionDepth od;
      if (opt.occlusion->depth_pyramid(&od) && od.levels > 0) {
        const uint32_t jobs_n = uint32_t(st->cl_cmd_base.size()), poff = uint32_t(st->cl_data.size());
        st->cl_data.insert(st->cl_data.end(), od.data.begin(), od.data.end());
        for (uint32_t j = 0; j < jobs_n; ++j) {
          float* f = st->cl_data.data() + size_t(j) * 72;
          uint32_t fl;
          std::memcpy(&fl, f + 3, 4);
          if (!(fl & 1u) || (fl & 8u)) continue;
          const uint32_t w[4] = {poff, od.width, od.height, od.levels};
          std::memcpy(f + 48, w, sizeof w);
          for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) f[52 + r * 4 + c] = od.view_proj.at(r, c);
        }
      }
    }
    cl_job_count_ = uint32_t(st->cl_cmd_base.size());
    last_job_kind_ = st->job_kind;
    if (!st->cl_cmd_base.empty()) {
      const size_t need_jobs = st->cl_data.size() * 4, need_cmds = size_t(st->cl_commands) * 44 /* commands | late commands | late list */, need_counts = st->cl_cmd_base.size() * 12 /* phase 1 | queued | phase 2 */;
      if (cl_jobs_.size < need_jobs || cl_cmds_.size < need_cmds || cl_counts_.size < need_counts) {
        if (cl_indirect_) {  // bring the pair back to UAV before any of it is replaced
          be_->submit_async([&](ID3D12GraphicsCommandList* cl) {
            D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                                              transition(cl_counts_.resource, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
            cl->ResourceBarrier(2, bars);
          });
          cl_indirect_ = false;
        }
        auto grow = [&](D3D12BufferRef* b, uint32_t* slot, size_t bytes) {
          if (b->size >= bytes) return;
          if (*slot != ~0u) be_->bindless_remove_buffer(*slot);
          if (b->resource) be_->retire_device_buffer(*b);   // in-flight frames keep using the old one
          size_t cap = std::max<size_t>(b->size * 2, 64 * 1024);
          while (cap < bytes) cap *= 2;
          *b = make_uav_buffer(cap);
          *slot = be_->bindless_add_buffer(b->resource, b->size);
        };
        grow(&cl_jobs_, &cl_slot_jobs_, need_jobs);
        grow(&cl_cmds_, &cl_slot_cmds_, need_cmds);
        grow(&cl_counts_, &cl_slot_counts_, need_counts);
      }
      ParticleBuf& up = cl_upload_[cl_upload_next_++ % 4];
      const size_t jb = st->cl_data.size() * 4;
      if (up.capacity < jb) {
        be_->retire_resource(std::move(up.resource));
        size_t cap = std::max<size_t>(up.capacity * 2, 64 * 1024);
        while (cap < jb) cap *= 2;
        up.resource = make_upload(be_->device(), cap, &up.ptr);
        up.capacity = cap;
      }
      for (uint32_t k = 0; k < st->item_jobs; ++k) std::memcpy(st->cl_data.data() + size_t(st->first_item_job + k) * 72, &cl_slot_jobs_, 4);   // item jobs read their record from the jobs buffer
      std::memcpy(up.ptr, st->cl_data.data(), jb);
      st->cl_upload = up.resource.Get();
      if (cl_readback_on_ && cl_readback_.size < cl_job_count_ * 12) cl_readback_ = be_->create_host_buffer(std::max<size_t>(size_t(cl_job_count_) * 12, 4096));
    }
  }
  SceneRenderStats stats;
  stats.cluster_jobs = uint32_t(st->cl_cmd_base.size());
  stats.mesh_uploads = up_meshes_; stats.mesh_upload_bytes = up_bytes_;
  stats.sync_ms = float(sync_ms_);
  up_meshes_ = 0; up_bytes_ = 0; sync_ms_ = 0.0;
  stats.occluded = occluded;
  stats.lod_draws = lod_draws;
  stats.culled = uint32_t(st->dl.culled);
  stats.opaque = uint32_t(st->dl.opaque.size());
  stats.blend = uint32_t(st->dl.blend.size());
  stats.particles = uint32_t(st->particles.instances.size() + st->particles.meshes.size());
  for (const auto& j : st->gpu_jobs) stats.particles += j.em->capacity;
  stats.lights = uint32_t(st->lights.size());
  stats.shadow = !st->shadow.empty();
  stats.shadow_tiles = uint32_t(st->shadow.tiles.size());
  stats.ibl = opt.env.map != nullptr;
  stats.gi = opt.gi && gi_irr_tex_;
  for (const auto& tc : st->tile_casters) stats.shadow_draws += uint32_t(tc.size());
  for (const auto* list : {&st->dl.opaque, &st->dl.blend})
    for (const DrawItem& it : *list)
      if (it.mesh < meshes_.size() && meshes_[it.mesh].vertices) ++stats.draws;
  const float cc[4] = {opt.clear_color[0], opt.clear_color[1], opt.clear_color[2], 1.f};
  const bool background = scene && opt.env.draw_background;
  const bool use_shadow = !st->shadow.empty();
  const bool want_ssao = scene && opt.ssao && !st->dl.opaque.empty();
  const bool want_bloom = opt.bloom;
  const bool want_taa = scene && opt.taa;
  const bool want_soft = scene && (!st->particles.empty() || !st->particles.gpu.empty()) && st->particles.any_soft();  // soft particles read the pre-pass depth
  const bool want_dof = scene && opt.dof && opt.dof_blur > 0.f && !st->dl.opaque.empty();
  const bool want_prepass = want_ssao || want_taa || want_soft || want_dof || st->two_phase;
  stats.taa = want_taa;
  stats.ssao = want_ssao;
  stats.bloom = want_bloom;
  stats.post_passes = (want_ssao ? 3u : 0u) + (want_bloom ? uint32_t(kBloomLevels) : 0u) + (want_taa ? 2u : 0u);
  if ((want_taa || want_soft || want_dof || st->two_phase) && !want_ssao) stats.post_passes += 1;  // depth pre-pass only
  if (want_dof) stats.post_passes += 1;
  stats.dof = want_dof;
  auto hdr = g.create_image("hdr", {width, height, Format::RGBA16_FLOAT});
  auto depth = g.create_image("depth", {width, height, Format::D32_FLOAT});
  ResourceHandle sh_color{}, sh_depth{};
  if (use_shadow) {
    sh_color = g.create_image("shadow_atlas", {sceneblock::kShadowAtlasW, sceneblock::kShadowAtlasH, Format::R32_FLOAT});
    sh_depth = g.create_image("shadow_depth", {sceneblock::kShadowAtlasW, sceneblock::kShadowAtlasH, Format::D32_FLOAT});
  }
  ResourceHandle ao_depth{}, ao_z{}, ao_raw{}, ao_img{}, bloom_img[kBloomLevels]{};
  if (want_prepass) {
    ao_depth = g.create_image("ao_depth", {width, height, Format::RGBA32_FLOAT});  // r depth, gb motion vector
    ao_z = g.create_image("ao_z", {width, height, Format::D32_FLOAT});
  }
  ResourceHandle taa_out{}, taa_hist{};
  Mat4 taa_reproj{};
  bool taa_valid = false;
  if (want_taa) {
    ensure_history(width, height);
    taa_valid = hist_valid_;
    if (taa_valid) {
      Mat4 inv;
      if (invert(unjit_vp, &inv)) taa_reproj = prev_vp_ * inv;
      else taa_valid = false;
    }
    st->prev_vp = taa_valid ? prev_vp_ : unjit_vp;
    prev_vp_ = unjit_vp;
    ++taa_frame_;
    hist_valid_ = true;
    taa_out = g.create_image("taa", {width, height, Format::RGBA16_FLOAT});
    // Undefined on entry: the backend tracks the real state (COMMON the first time), so the first use gets an explicit barrier
    taa_hist = g.import_resource("taa_history", Usage::Undefined, Usage::ShaderRead);
    be_->bind_image(taa_hist, D3D12ImageRef{hist_.Get(), {}, {}, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height});
  } else {
    hist_valid_ = false;
  }
  if (want_ssao) {
    ao_raw = g.create_image("ao_raw", {width, height, Format::R32_FLOAT});
    ao_img = g.create_image("ao", {width, height, Format::R32_FLOAT});
  }
  if (want_bloom)
    for (int i = 0; i < kBloomLevels; ++i) {
      uint32_t bw, bh;
      bloom_level_size(width, height, i, &bw, &bh);
      bloom_img[i] = g.create_image("bloom", {bw, bh, Format::RGBA16_FLOAT});
    }

  auto ensure_block = [this, st, ao_strength = opt.ssao_strength, softness = opt.shadow_softness](uint32_t shadow_slot) {
    if (st->block) return;
    SceneBlockInputs in;
    in.list = &st->dl;
    in.assets = assets_;
    in.extra_materials = &st->extra_materials;
    in.lights = &st->lights;
    in.env = &st->env;
    in.shadow = &st->shadow;
    in.shadow_slot = shadow_slot;
    in.env_slot = st->env_slot;
    in.ao_strength = ao_strength;
    in.shadow_softness = softness;
    in.palette = &st->palette;
    in.wind = &st->wind;
    in.sky = st->has_sky ? &st->sky : nullptr;
    in.sky_view_slot = sky_view_slot_;
    in.sky_aerial_slot = sky_aer_slot_;
    in.sky_noise_slot = cloud_slot_;
    in.sky_detail_slot = cloud_detail_slot_;
    in.gi = st->has_gi ? &st->gi : nullptr;
    in.gi_irradiance_slot = gi_irr_slot_;
    in.gi_distance_slot = gi_dist_slot_;
    in.unjit_vp = &st->unjit_vp;
    in.prev_vp = &st->prev_vp;
    in.time = st->time;
    std::vector<float> data;
    pack_scene_block(in, [this](const MaterialData&, int t) { return texture_slot(t); }, &data);
    st->block = upload_block(data);
  };

  if (!morph_pending_.empty() && morph_pso_) {  // morph targets: blend base + deltas into the vertex buffers before anything draws from them
    g.add_pass("morph", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 const D3D12_RESOURCE_STATES kVb = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER;
                 std::vector<D3D12_RESOURCE_BARRIER> bars;
                 for (uint32_t mi : morph_pending_) bars.push_back(transition(meshes_[mi].vertices.Get(), kVb, D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                 cl->ResourceBarrier(UINT(bars.size()), bars.data());
                 cl->SetPipelineState(morph_pso_.Get());
                 for (uint32_t mi : morph_pending_) {
                   const GpuMesh& m = meshes_[mi];
                   const uint32_t nv = uint32_t(m.vertex_count);
                   uint32_t k[32] = {m.slot_dst, m.slot_base, m.slot_delta, nv, m.targets, m.morph_flags, 0, 0};
                   std::memcpy(k + 8, m.pending_w, sizeof m.pending_w);
                   d.bind_bindless_compute(k, 32);
                   cl->Dispatch((nv + 63) / 64, 1, 1);
                 }
                 for (D3D12_RESOURCE_BARRIER& b : bars) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
                 cl->ResourceBarrier(UINT(bars.size()), bars.data());
                 morph_pending_.clear();
               });
  }
  if (!st->gpu_jobs.empty()) {  // GPU particles: replay the recorded steps, then build the instance buffers the draw reads
    g.add_pass("particle_sim", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this, st, readback = gpu_readback_](PassContext& c) {
                 using namespace gpu_particles;
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 constexpr D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kVb = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
                 auto uav_barrier = [&] {
                   D3D12_RESOURCE_BARRIER b{};
                   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                   cl->ResourceBarrier(1, &b);
                 };
                 {  // the frame's data into the device buffer; instance buffers back to UAV
                   std::vector<D3D12_RESOURCE_BARRIER> bars;
                   bars.push_back(transition(gpu_data_.resource, kUav, D3D12_RESOURCE_STATE_COPY_DEST));
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->inst_vb) { bars.push_back(transition(j.em->inst.resource, kVb, kUav)); j.em->inst_vb = false; }
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                   if (st->gpu_upload_bytes) cl->CopyBufferRegion(gpu_data_.resource, 0, st->gpu_upload, 0, st->gpu_upload_bytes);
                   D3D12_RESOURCE_BARRIER back = transition(gpu_data_.resource, D3D12_RESOURCE_STATE_COPY_DEST, kUav);
                   cl->ResourceBarrier(1, &back);
                 }
                 cl->SetPipelineState(psim_pso_.Get());
                 auto dispatch = [&](const FrameState::GpuJob& j, uint32_t mode, uint32_t step_off, uint32_t count) {
                   const uint32_t k[8] = {j.em->slot_state, gpu_data_slot_, j.em->slot_inst, j.em->capacity, mode, j.base, step_off, count};
                   d.bind_bindless_compute(k, 8);
                   const uint32_t items = mode == 1 ? count : j.em->capacity;
                   cl->Dispatch((items + 63) / 64, 1, 1);
                   uav_barrier();
                 };
                 for (const auto& j : st->gpu_jobs) {
                   if (j.clear) dispatch(j, 3, 0, 0);
                   for (const GpuEmitterRun::Step& step : j.run->steps) {
                     if (step.dt > 0.f) dispatch(j, 0, j.base + step.offset, 0);
                     if (step.spawns) dispatch(j, 1, j.base + step.offset, step.spawns);
                   }
                   dispatch(j, 2, j.base, 0);
                 }
                 std::vector<D3D12_RESOURCE_BARRIER> bars;
                 if (readback)
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->readback.resource) bars.push_back(transition(j.em->state.resource, kUav, D3D12_RESOURCE_STATE_COPY_SOURCE));
                 if (!bars.empty()) {
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->readback.resource) cl->CopyBufferRegion(j.em->readback.resource, 0, j.em->state.resource, 0, uint64_t(j.em->capacity) * kStateWords * 4);
                   for (D3D12_RESOURCE_BARRIER& b : bars) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                 }
                 bars.clear();  // instance buffers become vertex buffers for the draw
                 for (const auto& j : st->gpu_jobs) { bars.push_back(transition(j.em->inst.resource, kUav, kVb)); j.em->inst_vb = true; }
                 cl->ResourceBarrier(UINT(bars.size()), bars.data());
               });
  }
  if (!st->cl_cmd_base.empty()) {  // GPU cluster culling: choose each clustered draw's cut and build its indirect commands
    g.add_pass("cluster_cull", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this, st](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 const D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kInd = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                 kCnt = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE;
                 const uint32_t jobs = uint32_t(st->cl_cmd_base.size());
                 auto uav_barrier = [&] {
                   D3D12_RESOURCE_BARRIER b{};
                   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                   cl->ResourceBarrier(1, &b);
                 };
                 {  // last frame's draws are over (same list order): back to UAV; the jobs from the upload buffer
                   std::vector<D3D12_RESOURCE_BARRIER> bars;
                   if (cl_indirect_) { bars.push_back(transition(cl_cmds_.resource, kInd, kUav)); bars.push_back(transition(cl_counts_.resource, kCnt, kUav)); }
                   bars.push_back(transition(cl_jobs_.resource, kUav, D3D12_RESOURCE_STATE_COPY_DEST));
                   cl->ResourceBarrier(UINT(bars.size()), bars.data());
                   cl->CopyBufferRegion(cl_jobs_.resource, 0, st->cl_upload, 0, st->cl_data.size() * 4);
                   D3D12_RESOURCE_BARRIER back = transition(cl_jobs_.resource, D3D12_RESOURCE_STATE_COPY_DEST, kUav);
                   cl->ResourceBarrier(1, &back);
                 }
                 cl->SetPipelineState(cull_pso_.Get());
                 const uint32_t clear_k[24] = {cl_slot_jobs_, cl_slot_cmds_, cl_slot_counts_, jobs, 1, st->cl_commands};   // mode 1: zero the counters
                 d.bind_bindless_compute(clear_k, 24);
                 cl->Dispatch((jobs * 3 + 63) / 64, 1, 1);
                 uav_barrier();
                 const uint32_t cull_k[24] = {cl_slot_jobs_, cl_slot_cmds_, cl_slot_counts_, jobs, 0, st->cl_commands};   // mode 0: select
                 d.bind_bindless_compute(cull_k, 24);
                 uint32_t widest = 1;
                 for (size_t j = 0; j < jobs; ++j) { uint32_t n; std::memcpy(&n, st->cl_data.data() + j * 72 + 1, 4); widest = std::max(widest, n); }
                 cl->Dispatch((widest + 63) / 64, jobs, 1);
                 uav_barrier();
                 D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, kUav, kInd), transition(cl_counts_.resource, kUav, kCnt)};
                 cl->ResourceBarrier(2, bars);
                 cl_indirect_ = true;
                 if (cl_readback_on_ && cl_readback_.resource && !st->two_phase) cl->CopyBufferRegion(cl_readback_.resource, 0, cl_counts_.resource, 0, jobs * 12);   // (two-phase: after the second phase)
               });
  }
  auto draw_items = [this, st](D3D12Backend& d, ID3D12GraphicsCommandList* cl, const std::vector<DrawItem>& items, int blend, int mode, uint32_t tile,
                           bool* bound, uint32_t* bound_mesh, ID3D12PipelineState** bound_pso, D3D12_GPU_VIRTUAL_ADDRESS block,
                           uint32_t aux = ~0u) {
    for (const DrawItem& it : items) {
      if (it.mesh >= meshes_.size()) continue;
      const GpuMesh& gm = meshes_[it.mesh];
      if (!gm.vertices) continue;
      const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
      const MaterialData& mat = material_at(*assets_, st->extra_materials, it.material);
      const bool skinned = it.skin_offset != ~0u && sm.skinned && gm.skin;
      uint32_t words[26] = {};
      uint32_t nwords = 24;
      if (mode == 2) {
        PrepassConstants pc = make_prepass_constants(it, it.material);
        if (!skinned) pc.skin = ~0u;
        static_assert(sizeof(pc) == sizeof(words));
        std::memcpy(words, &pc, sizeof words);
        nwords = 26;
      } else {
        DrawConstants dc = make_draw_constants(it, it.material, tile);
        dc.aux = aux;
        if (skinned) (mode == 1 ? dc.aux : dc.tile) = it.skin_offset;  // palette offset: forward in `tile` (unused there), shadow in `aux`
        static_assert(sizeof(dc) == 24 * sizeof(uint32_t));
        std::memcpy(words, &dc, sizeof dc);
      }
      if (!*bound) {
        d.bind_bindless_graphics(words, nwords);
        cl->SetGraphicsRootShaderResourceView(3, block);
        *bound = true;
      } else {
        cl->SetGraphicsRoot32BitConstants(2, nwords, words, 0);
      }
      ID3D12PipelineState* pso = mode == 1   ? (skinned ? shadow_skin_pso_ : shadow_pso_).Get()
                                 : mode == 2 ? (skinned ? prepass_skin_pso_ : prepass_pso_).Get()
                                             : (skinned ? skin_pso_ : pso_)[blend][mat.double_sided ? 1 : 0].Get();
      if (mat.graph >= 0 && size_t(mat.graph) < graph_psos_.size() && graph_psos_[size_t(mat.graph)].ok) {   // a material graph
        const GraphPsos& gp = graph_psos_[size_t(mat.graph)];
        if (mode == 0) pso = (skinned ? gp.skin : gp.main)[blend][mat.double_sided ? 1 : 0].Get();
        else if (mode == 1 && gp.shadow) pso = (skinned ? gp.shadow_skin : gp.shadow).Get();
        else if (mode == 2 && gp.prepass) pso = (skinned ? gp.prepass_skin : gp.prepass).Get();
      }
      if (pso != *bound_pso) { cl->SetPipelineState(pso); *bound_pso = pso; }
      if (it.mesh != *bound_mesh) {
        const D3D12_VERTEX_BUFFER_VIEW vbvs[2] = {gm.vbv, gm.skin ? gm.skin_vbv : gm.vbv};  // stream 1 is only read by skinned pipelines
        cl->IASetVertexBuffers(0, 2, vbvs);
        cl->IASetIndexBuffer(&gm.ibv);
        *bound_mesh = it.mesh;
      }
      if (sm.cluster_count || st->item_jobs) {
        auto jit = st->cl_job_of.find(&it);
        if (jit != st->cl_job_of.end()) {  // GPU-selected clusters (or the one command of an item job)
          const uint32_t maxn = sm.cluster_count ? sm.cluster_count : 1u;
          cl->ExecuteIndirect(cl_sig_.Get(), maxn, cl_cmds_.resource, uint64_t(st->cl_cmd_base[jit->second]) * 20, cl_counts_.resource,
                              uint64_t(jit->second) * 4);
          if (st->two_phase && mode == 0)   // the clusters the second phase rescued
            cl->ExecuteIndirect(cl_sig_.Get(), maxn, cl_cmds_.resource, uint64_t(st->cl_commands + st->cl_cmd_base[jit->second]) * 20, cl_counts_.resource,
                                uint64_t(2 * st->cl_cmd_base.size() + jit->second) * 4);
          continue;
        }
      }
      uint32_t first = 0, count = 0;
      lod_range(assets_->meshes[it.mesh], sm, it.lod, &first, &count);
      cl->DrawIndexedInstanced(count, 1, first, sm.base_vertex, 0);
    }
  };

  if (use_shadow) {
    g.add_pass("shadow", QueueType::Graphics, [=](PassBuilder& b) { b.write(sh_color, Usage::ColorTarget); b.write(sh_depth, Usage::DepthTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 D3D12ImageRef color = d.image(sh_color), dep = d.image(sh_depth);
                 st->shadow_slot = d.bindless_add_image(color.resource);
                 st->transient_slots.push_back(st->shadow_slot);
                 ensure_block(st->shadow_slot);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 cl->OMSetRenderTargets(1, &color.rtv, FALSE, &dep.dsv);
                 const float far_clear[4] = {1, 0, 0, 0};  // depth 1, no motion
                 cl->ClearRenderTargetView(color.rtv, far_clear, 0, nullptr);
                 cl->ClearDepthStencilView(dep.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                 cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                 bool bound = false;
                 uint32_t bound_mesh = kNone;
                 ID3D12PipelineState* bound_pso = nullptr;
                 for (uint32_t t = 0; t < st->tile_casters.size(); ++t) {
                   const uint32_t* r = st->shadow.tiles[t].rect;
                   D3D12_VIEWPORT vp{float(r[0]), float(r[1]), float(r[2]), float(r[2]), 0, 1};
                   D3D12_RECT sc{LONG(r[0]), LONG(r[1]), LONG(r[0] + r[2]), LONG(r[1] + r[2])};
                   cl->RSSetViewports(1, &vp);
                   cl->RSSetScissorRects(1, &sc);
                   draw_items(d, cl, st->tile_casters[t], 0, 1, t, &bound, &bound_mesh, &bound_pso, st->block);
                 }
               });
  }

  // Fullscreen pass helper: one triangle into `tgt`, PostConstants as root constants, bindless textures + scene block bound.
  auto run_post = [st](D3D12Backend& d, ID3D12PipelineState* pso, const D3D12ImageRef& tgt, const PostConstants& pcs) {
    ID3D12GraphicsCommandList* cl = d.cmd();
    cl->OMSetRenderTargets(1, &tgt.rtv, FALSE, nullptr);
    const float zero[4] = {0, 0, 0, 0};
    cl->ClearRenderTargetView(tgt.rtv, zero, 0, nullptr);  // transient (placed) targets must be initialised before first use
    D3D12_VIEWPORT vp{0, 0, float(tgt.width), float(tgt.height), 0, 1};
    D3D12_RECT sc{0, 0, LONG(tgt.width), LONG(tgt.height)};
    cl->RSSetViewports(1, &vp);
    cl->RSSetScissorRects(1, &sc);
    cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    uint32_t words[24];
    static_assert(sizeof(pcs) == sizeof(words));
    std::memcpy(words, &pcs, sizeof words);
    d.bind_bindless_graphics(words, 24);
    cl->SetGraphicsRootShaderResourceView(3, st->block);
    cl->SetPipelineState(pso);
    cl->DrawInstanced(3, 1, 0, 0);
  };
  auto sampled = [st](D3D12Backend& d, ResourceHandle h) {
    const uint32_t slot = d.bindless_add_image(d.image(h).resource);
    st->transient_slots.push_back(slot);
    return slot;
  };
  auto blank = []() {
    PostConstants pcs{};
    for (uint32_t& t : pcs.tex) t = ~0u;
    return pcs;
  };

  // ---- GPU Hi-Z: reduce a depth image to a pyramid (in `buf_slot`'s buffer) ----
  // One or more pyramids from regions of one image (the depth image; the shadow atlas, one region per tile)
  struct HizTarget { uint32_t slot, w, h, levels, x, y, rw, rh; };  // rw = 0: the whole image
  auto add_hiz_pass = [&](const char* name, ResourceHandle img, std::vector<HizTarget> targets) {
    g.add_pass(name, QueueType::Graphics, [=](PassBuilder& b) { b.read(img, Usage::ShaderRead); b.side_effect(); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 const auto di = d.image(img);
                 const uint32_t dslot = d.bindless_add_image(di.resource, DXGI_FORMAT_R32_FLOAT);
                 st->transient_slots.push_back(dslot);
                 auto uav_barrier = [&] {
                   D3D12_RESOURCE_BARRIER b{};
                   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                   cl->ResourceBarrier(1, &b);
                 };
                 uav_barrier();  // the previous frame's cull pass may still be reading the pyramid
                 cl->SetPipelineState(hiz_pso_.Get());
                 for (const HizTarget& t : targets) {
                   uint32_t off = 0, prev_off = 0;
                   for (uint32_t l = 0; l < t.levels; ++l) {
                     const uint32_t lw = std::max(t.w >> l, 1u), lh = std::max(t.h >> l, 1u);
                     const uint32_t sw = l == 0 ? (t.rw ? t.rw : di.width) : std::max(t.w >> (l - 1), 1u), sh = l == 0 ? (t.rw ? t.rh : di.height) : std::max(t.h >> (l - 1), 1u);
                     const uint32_t k[11] = {t.slot, dslot, l, off, prev_off, lw, lh, sw, sh, t.x, t.y};
                     d.bind_bindless_compute(k, 11);
                     cl->Dispatch((lw + 7) / 8, (lh + 7) / 8, 1);
                     uav_barrier();
                     prev_off = off;
                     off += lw * lh;
                   }
                 }
               });
  };

  // ---- shadow tiles: pyramids of this frame's shadow depth for the next frame's caster culling ----
  if (use_shadow && opt.gpu_hiz && opt.shadows && hiz_pso_ && cull_pso_ && hiz_sh_.size() >= st->shadow.tiles.size() && st->tile_casters.size() == st->shadow.tiles.size()) {
    std::vector<HizTarget> targets;
    for (size_t t = 0; t < st->shadow.tiles.size(); ++t) {
      ShadowHiz& sh = hiz_sh_[t];
      const ShadowTile& tile = st->shadow.tiles[t];
      if (!sh.buf.resource) continue;
      targets.push_back({sh.slot, sh.w, sh.h, sh.levels, tile.rect[0], tile.rect[1], tile.rect[2], tile.rect[2]});
      sh.vp = tile.view_proj;
      sh.perspective = tile.perspective != 0.f;
      sh.ready = true;
    }
    for (size_t t = st->shadow.tiles.size(); t < hiz_sh_.size(); ++t) hiz_sh_[t].ready = false;   // the light is gone
    if (!targets.empty()) add_hiz_pass("hiz_build_shadow", sh_color, targets);
  } else {
    for (ShadowHiz& sh : hiz_sh_) sh.ready = false;
  }

  // ---- ambient occlusion: depth pre-pass -> SSAO -> depth-aware blur (read by the forward pass) ----
  if (want_prepass) {
    g.add_pass("ssao_depth", QueueType::Graphics, [=](PassBuilder& b) { b.write(ao_depth, Usage::ColorTarget); b.write(ao_z, Usage::DepthTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ensure_block(~0u);
                 D3D12ImageRef color = d.image(ao_depth), dep = d.image(ao_z);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 cl->OMSetRenderTargets(1, &color.rtv, FALSE, &dep.dsv);
                 const float one[4] = {1, 1, 1, 1};
                 cl->ClearRenderTargetView(color.rtv, one, 0, nullptr);
                 cl->ClearDepthStencilView(dep.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                 D3D12_VIEWPORT vp{0, 0, float(color.width), float(color.height), 0, 1};
                 D3D12_RECT sc{0, 0, LONG(color.width), LONG(color.height)};
                 cl->RSSetViewports(1, &vp);
                 cl->RSSetScissorRects(1, &sc);
                 cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                 bool bound = false;
                 uint32_t bound_mesh = kNone;
                 ID3D12PipelineState* bound_pso = nullptr;
                 draw_items(d, cl, st->dl.opaque, 0, 2, 0, &bound, &bound_mesh, &bound_pso, st->block);
               });
  }
  if (st->two_phase && want_prepass && !st->cl_cmd_base.empty()) {
    // phase 2: a pyramid from the pre-pass depth (everything the previous pyramid let through), then the queued clusters are tested again with this frame's matrix
    add_hiz_pass("hiz_build_early", ao_z, {{hiz2_slot_, hiz_w_, hiz_h_, hiz_levels_, 0, 0, 0, 0}});
    const uint32_t hw = hiz_w_, hh = hiz_h_, hl = hiz_levels_;
    g.add_pass("cluster_cull_late", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ID3D12GraphicsCommandList* cl = d.cmd();
                 const D3D12_RESOURCE_STATES kUav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kInd = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                 kCnt = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_COPY_SOURCE;
                 const uint32_t jobs = uint32_t(st->cl_cmd_base.size());
                 {  // the pre-pass drew the first phase's commands: back to UAV to append the second phase's
                   D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, kInd, kUav), transition(cl_counts_.resource, kCnt, kUav)};
                   cl->ResourceBarrier(2, bars);
                 }
                 cl->SetPipelineState(cull_pso_.Get());
                 uint32_t k[24] = {cl_slot_jobs_, cl_slot_cmds_, cl_slot_counts_, jobs, 2, st->cl_commands, hiz2_slot_, hw | (hh << 12) | (hl << 24)};
                 for (int r = 0; r < 4; ++r) for (int e = 0; e < 4; ++e) { const float v = st->dl.view_proj.at(r, e); std::memcpy(&k[8 + r * 4 + e], &v, 4); }
                 d.bind_bindless_compute(k, 24);
                 uint32_t widest = 1;
                 for (size_t j = 0; j < jobs; ++j) { uint32_t n; std::memcpy(&n, st->cl_data.data() + j * 72 + 1, 4); widest = std::max(widest, n); }
                 cl->Dispatch((widest + 63) / 64, jobs, 1);
                 D3D12_RESOURCE_BARRIER ub{};
                 ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
                 cl->ResourceBarrier(1, &ub);
                 D3D12_RESOURCE_BARRIER bars[2] = {transition(cl_cmds_.resource, kUav, kInd), transition(cl_counts_.resource, kUav, kCnt)};
                 cl->ResourceBarrier(2, bars);
                 if (cl_readback_on_ && cl_readback_.resource) cl->CopyBufferRegion(cl_readback_.resource, 0, cl_counts_.resource, 0, jobs * 12);
               });
  }
  if (want_ssao) {
    float znear = 0.1f, zfar = 100.f;
    projection_near_far(view.proj, &znear, &zfar);
    g.add_pass("ssao", QueueType::Graphics, [=](PassBuilder& b) { b.read(ao_depth, Usage::ShaderRead); b.write(ao_raw, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, ao_depth);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = opt.ssao_radius;
                 run_post(d, ssao_pso_.Get(), d.image(ao_raw), pcs);
               });
    g.add_pass("ssao_blur", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(ao_raw, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(ao_img, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, ao_raw);
                 pcs.tex[1] = sampled(d, ao_depth);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = znear;
                 pcs.p[3] = zfar;
                 run_post(d, blur_pso_.Get(), d.image(ao_img), pcs);
                 st->ao_slot = sampled(d, ao_img);
               });
  }

  // ---- the clouds in their own pass: smaller than the screen and/or blended with the last frame's; the sky pass scales them up ----
  const bool sky_clouds = background && st->has_sky && st->sky.v[32] >= 0.5f;
  const bool want_clouds = sky_clouds && cloud_pso_ && (st->sky.cloud_resolution > 0 || st->sky.cloud_temporal);
  const bool cloud_temporal = want_clouds && st->sky.cloud_temporal;
  const uint32_t cloud_frame = cloud_frame_++;
  ResourceHandle cloud_img{}, cloud_hist{};
  bool cloud_hist_ok = false;
  const Mat4 cloud_pvp = cloud_prev_vp_;
  cloud_prev_vp_ = st->dl.view_proj;
  if (want_clouds) {
    const uint32_t div = 1u << std::min(st->sky.cloud_resolution, 2u);
    const uint32_t cw = std::max(1u, (width + div - 1) / div), ch = std::max(1u, (height + div - 1) / div);
    cloud_img = g.create_image("clouds", {cw, ch, Format::RGBA16_FLOAT});
    if (cloud_temporal) {
      ensure_cloud_history(cw, ch);
      cloud_hist_ok = cloud_hist_valid_;
      cloud_hist = g.import_resource("cloud_history", Usage::Undefined, Usage::ShaderRead);
      be_->bind_image(cloud_hist, D3D12ImageRef{cloud_hist_.Get(), {}, {}, DXGI_FORMAT_R16G16B16A16_FLOAT, cw, ch});
      cloud_hist_valid_ = true;
    }
    g.add_pass("clouds", QueueType::Graphics,
               [=](PassBuilder& b) { if (cloud_temporal) b.read(cloud_hist, Usage::ShaderRead); b.write(cloud_img, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 ensure_block(~0u);
                 PostConstants pcs = blank();
                 pcs.tex[1] = cloud_frame;
                 pcs.tex[2] = cloud_temporal ? 3u : 0u;
                 pcs.tex[3] = cloud_hist_ok ? sampled(d, cloud_hist) : ~0u;
                 pcs.tex[4] = cw;
                 pcs.tex[5] = ch;
                 std::memcpy(pcs.p, cloud_pvp.m, 64);
                 run_post(d, cloud_pso_.Get(), d.image(cloud_img), pcs);
               });
    if (cloud_temporal)
      g.add_pass("clouds_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(cloud_img, Usage::TransferSrc); b.write(cloud_hist, Usage::TransferDst); },
                 [=](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   d.cmd()->CopyResource(d.image(cloud_hist).resource, d.image(cloud_img).resource);
                 });
  } else {
    cloud_hist_valid_ = false;
  }

  float shafts_p[8] = {};
  const bool want_shafts = background && st->has_sky && shafts_pso_ &&
                           light_shafts_params(st->sky, st->dl.view_proj, width, height, shafts_p);
  if (want_shafts) stats.post_passes += 2;
  g.add_pass("forward", QueueType::Graphics,
             [=](PassBuilder& b) {
               b.write(hdr, Usage::ColorTarget);
               if (want_clouds) b.read(cloud_img, Usage::ShaderRead);
               b.write(depth, Usage::DepthTarget);
               if (use_shadow) b.read(sh_color, Usage::ShaderRead);
               if (want_ssao) b.read(ao_img, Usage::ShaderRead);
               if (want_soft) b.read(ao_depth, Usage::ShaderRead);
             },
             [=, this](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               D3D12ImageRef color = d.image(hdr), dep = d.image(depth);
               ensure_block(~0u);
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
               draw_items(d, cl, st->dl.opaque, 0, 0, 0, &bound, &bound_mesh, &bound_pso, st->block, st->ao_slot);
               if (background) {
                 if (!bound) {
                   const uint32_t zero[24] = {};
                   d.bind_bindless_graphics(zero, 24);
                   cl->SetGraphicsRootShaderResourceView(3, st->block);
                   bound = true;
                 }
                 // the cloud pass's image, or march the clouds here (their ray offsets move every frame under TAA, which averages them)
                 PostConstants sp = blank();
                 sp.tex[0] = want_clouds ? sampled(d, cloud_img) : ~0u;
                 sp.tex[1] = cloud_frame;
                 sp.tex[2] = want_taa && !want_clouds ? 1u : 0u;
                 cl->SetGraphicsRoot32BitConstants(2, 24, &sp, 0);
                 cl->SetPipelineState(sky_pso_.Get());
                 bound_pso = sky_pso_.Get();
                 cl->DrawInstanced(3, 1, 0, 0);
               }
               draw_items(d, cl, st->dl.blend, 1, 0, 0, &bound, &bound_mesh, &bound_pso, st->block);
               if ((!st->particles.empty() || !st->gpu_jobs.empty()) && particle_pso_[0]) {
                 if (!bound) {
                   const uint32_t zero[24] = {};
                   d.bind_bindless_graphics(zero, 24);
                   cl->SetGraphicsRootShaderResourceView(3, st->block);
                   bound = true;
                 }
                 const uint32_t depth_slot = want_soft ? sampled(d, ao_depth) : kNone;
                 ParticleConstants pc{};
                 bool ortho = false;
                 float pn = 0.1f, pf = 100.f;
                 if (!particle_near_far(st->dl.proj.m, &pn, &pf, &ortho)) { pn = 0.1f; pf = 100.f; }
                 const Mat4& v = st->dl.view;  // rows of the view matrix are the camera's axes
                 pc.right[0] = v.m[0]; pc.right[1] = v.m[4]; pc.right[2] = v.m[8];
                 pc.up[0] = v.m[1]; pc.up[1] = v.m[5]; pc.up[2] = v.m[9];
                 pc.near_plane = pn;
                 pc.far_plane = pf;
                 auto draw_batch = [&](const ParticleBatch& pb) {
                   const MaterialData* pm = pb.material < assets_->materials.size() ? &assets_->materials[pb.material] : nullptr;
                   pc.texture = pm && pm->texture >= 0 ? texture_slot(pm->texture) : kNone;
                   pc.depth = depth_slot;
                   pc.columns = std::max(pb.columns, 1u);
                   pc.rows = std::max(pb.rows, 1u);
                   pc.soft_distance = pb.soft_distance;
                   pc.stretch_speed = pb.stretch_speed;
                   pc.stretch_length = pb.stretch_length;
                   pc.flags = (ortho ? kParticleOrtho : 0u) | (pb.blend == ParticleBlend::Premultiplied ? kParticlePremultiplied : 0u) |
                              (pb.mode == ParticleMode::Stretched ? kParticleStretched : 0u) | (pb.lit ? kParticleLit : 0u) | (pb.ribbon ? kParticleRibbon : 0u);
                   static_assert(sizeof(pc) == 24 * sizeof(uint32_t));
                   cl->SetGraphicsRoot32BitConstants(2, 24, &pc, 0);
                   cl->SetPipelineState(particle_pso_[std::min<uint32_t>(uint32_t(pb.blend), 2u)].Get());
                   cl->DrawInstanced(6, pb.count, 0, pb.first);
                 };
                 if (!st->particles.empty()) {
                   const D3D12_VERTEX_BUFFER_VIEW pvb = upload_particles(st->particles.instances);
                   cl->IASetVertexBuffers(0, 1, &pvb);
                   for (const ParticleBatch& pb : st->particles.batches)
                     if (pb.count && pb.first + pb.count <= st->particles.instances.size()) draw_batch(pb);
                 }
                 for (const auto& j : st->gpu_jobs) {  // GPU-simulated emitters: the instance buffer was written by the sim pass
                   ParticleBatch pb = j.run->batch;
                   pb.first = 0;
                   pb.count = j.em->capacity;
                   const D3D12_VERTEX_BUFFER_VIEW gvb = {j.em->inst.resource->GetGPUVirtualAddress(), UINT(j.em->inst.size), UINT(sizeof(ParticleInstance))};
                   cl->IASetVertexBuffers(0, 1, &gvb);
                   draw_batch(pb);
                 }
               }
             });

  // ---- GPU Hi-Z for the next frame: this frame's depth ----
  if (scene && opt.gpu_hiz && opt.clusters && hiz_buf_.resource && hiz_pso_) {
    add_hiz_pass("hiz_build", depth, {{hiz_slot_, hiz_w_, hiz_h_, hiz_levels_, 0, 0, 0, 0}});
    hiz_vp_ = st->dl.view_proj;  // what the depth is rendered with (jittered with TAA)
    hiz_ready_ = true;
  }

  // ---- temporal AA: resolve against the history, then copy the result back into it ----
  if (want_taa) {
    g.add_pass("taa_resolve", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.read(taa_hist, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(taa_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, hdr);
                 pcs.tex[1] = sampled(d, taa_hist);
                 pcs.tex[2] = sampled(d, ao_depth);
                 pcs.tex[4] = taa_valid ? 1u : 0u;
                 std::memcpy(&pcs.tex[5], &opt.taa_blend, 4);
                 std::memcpy(pcs.p, taa_reproj.m, 64);
                 run_post(d, taa_pso_.Get(), d.image(taa_out), pcs);
               });
    g.add_pass("taa_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(taa_out, Usage::TransferSrc); b.write(taa_hist, Usage::TransferDst); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 d.cmd()->CopyResource(d.image(taa_hist).resource, d.image(taa_out).resource);
               });
  }
  const ResourceHandle taa_lit = want_taa ? taa_out : hdr;
  // ---- depth of field: blur by the circle of confusion of the pre-pass depth ----
  ResourceHandle dof_out{};
  if (want_dof) {
    dof_out = g.create_image("dof", {width, height, Format::RGBA16_FLOAT});
    float znear = 0.1f, zfar = 100.f;
    projection_near_far(view.proj, &znear, &zfar);
    g.add_pass("dof", QueueType::Graphics, [=](PassBuilder& b) { b.read(taa_lit, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(dof_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, taa_lit);
                 pcs.tex[1] = sampled(d, ao_depth);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = znear;
                 pcs.p[3] = zfar;
                 pcs.p[4] = opt.dof_focus;
                 pcs.p[5] = opt.dof_range;
                 pcs.p[6] = opt.dof_blur;
                 run_post(d, dof_pso_.Get(), d.image(dof_out), pcs);
               });
  }
  const ResourceHandle lit_dof = want_dof ? dof_out : taa_lit;
  // ---- light shafts: the bright sky round the light blurred towards it (half size), then added on ----
  ResourceHandle lit = lit_dof;
  if (want_shafts) {
    const ResourceHandle rays = g.create_image("shafts", {std::max(1u, width / 2), std::max(1u, height / 2), Format::RGBA16_FLOAT});
    const ResourceHandle out = g.create_image("shafted", {width, height, Format::RGBA16_FLOAT});
    const uint32_t frame = cloud_frame;
    g.add_pass("shafts", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit_dof, Usage::ShaderRead); b.read(depth, Usage::ShaderRead); b.write(rays, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, lit_dof);
                 pcs.tex[1] = d.bindless_add_image(d.image(depth).resource, DXGI_FORMAT_R32_FLOAT);
                 st->transient_slots.push_back(pcs.tex[1]);
                 pcs.tex[3] = 0u;
                 pcs.tex[4] = frame;
                 std::memcpy(pcs.p, shafts_p, sizeof shafts_p);
                 run_post(d, shafts_pso_.Get(), d.image(rays), pcs);
               });
    g.add_pass("shafts_add", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit_dof, Usage::ShaderRead); b.read(rays, Usage::ShaderRead); b.write(out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, lit_dof);
                 pcs.tex[1] = sampled(d, rays);
                 pcs.tex[3] = 1u;
                 run_post(d, shafts_pso_.Get(), d.image(out), pcs);
               });
    lit = out;
  }

  // ---- auto exposure: meter the image, adapt last frame's exposure towards the target (stored after tone mapping) ----
  ResourceHandle ae_out{}, ae_hist{};
  if (opt.auto_exposure && opt.draw_scene && ae_adapt_pso_) {
    ensure_ae();
    const bool had = ae_valid_;
    ae_valid_ = true;
    const ResourceHandle ae_grid = g.create_image("ae_grid", {64, 64, Format::R32_FLOAT});
    ae_out = g.create_image("ae", {1, 1, Format::R32_FLOAT});
    ae_hist = g.import_resource("ae_history", Usage::Undefined, Usage::ShaderRead);
    be_->bind_image(ae_hist, D3D12ImageRef{ae_hist_.Get(), {}, {}, DXGI_FORMAT_R32_FLOAT, 1, 1});
    g.add_pass("ae_meter", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit, Usage::ShaderRead); b.write(ae_grid, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, lit);
                 run_post(d, ae_lum_pso_.Get(), d.image(ae_grid), pcs);
               });
    g.add_pass("ae_adapt", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(ae_grid, Usage::ShaderRead); b.read(ae_hist, Usage::ShaderRead); b.write(ae_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(d, ae_grid);
                 pcs.tex[1] = sampled(d, ae_hist);
                 pcs.tex[2] = had ? 1u : 0u;
                 auto_exposure_constants(opt, pcs.p);
                 run_post(d, ae_adapt_pso_.Get(), d.image(ae_out), pcs);
               });
  } else {
    ae_valid_ = false;
  }

  // ---- bloom: threshold + 13-tap downsample chain, composited during tone mapping ----
  if (want_bloom)
    for (int i = 0; i < kBloomLevels; ++i) {
      const ResourceHandle src = i == 0 ? lit : bloom_img[i - 1], dst = bloom_img[i];
      g.add_pass("bloom_down", QueueType::Graphics, [=](PassBuilder& b) { b.read(src, Usage::ShaderRead); b.write(dst, Usage::ColorTarget); },
                 [=, this](PassContext& c) {
                   auto& d = static_cast<D3D12Backend&>(c.backend);
                   D3D12ImageRef si = d.image(src);
                   PostConstants pcs = blank();
                   pcs.tex[0] = sampled(d, src);
                   pcs.p[0] = 1.f / float(si.width);
                   pcs.p[1] = 1.f / float(si.height);
                   pcs.p[2] = i == 0 ? opt.bloom_threshold : -1.f;
                   pcs.p[3] = 0.5f * opt.bloom_threshold + 0.01f;
                   run_post(d, bloom_pso_.Get(), d.image(dst), pcs);
                 });
    }

  g.add_pass("tonemap", QueueType::Graphics,
             [=](PassBuilder& b) {
               b.read(lit, Usage::ShaderRead);
               if (want_bloom)
                 for (int i = 0; i < kBloomLevels; ++i) b.read(bloom_img[i], Usage::ShaderRead);
               if (ae_out.valid()) b.read(ae_out, Usage::ShaderRead);
               b.write(bb, Usage::ColorTarget);
             },
             [=, this](PassContext& c) {
               auto& d = static_cast<D3D12Backend&>(c.backend);
               PostConstants pcs = blank();
               pcs.tex[0] = sampled(d, lit);
               if (want_bloom) {
                 for (int i = 0; i < kBloomLevels; ++i) pcs.tex[1 + i] = sampled(d, bloom_img[i]);
                 pcs.p[0] = opt.bloom_intensity;
               }
               pcs.p[1] = opt.exposure; pcs.p[2] = opt.contrast; pcs.p[3] = opt.saturation; pcs.p[4] = opt.vignette;
               if (ae_out.valid()) pcs.tex[5] = sampled(d, ae_out);
               D3D12ImageRef target = d.image(bb);
               run_post(d, tonemap_pso(target.format), target, pcs);
               for (uint32_t slot : st->transient_slots) d.bindless_remove_image(slot);
               st->transient_slots.clear();
             });
  if (ae_out.valid())
    g.add_pass("ae_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(ae_out, Usage::TransferSrc); b.write(ae_hist, Usage::TransferDst); },
               [=](PassContext& c) {
                 auto& d = static_cast<D3D12Backend&>(c.backend);
                 d.cmd()->CopyResource(d.image(ae_hist).resource, d.image(ae_out).resource);
               });
  return stats;
}

}  // namespace ignis
