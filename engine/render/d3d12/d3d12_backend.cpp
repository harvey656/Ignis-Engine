#include "d3d12_backend.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>

namespace ignis {

namespace {

void hr_check(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    char buf[96];
    std::snprintf(buf, sizeof buf, " failed: HRESULT 0x%08lx", static_cast<unsigned long>(hr));
    throw std::runtime_error(std::string(what) + buf);
  }
}
#define IGNIS_DX(call) hr_check((call), #call)

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

DXGI_FORMAT to_dxgi(Format f) {
  switch (f) {
    case Format::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Format::RGBA8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case Format::BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case Format::BGRA8_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case Format::RGBA16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case Format::R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
    case Format::RGBA32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case Format::D32_FLOAT: return DXGI_FORMAT_D32_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

// States a COMPUTE command list may transition from/to.
const D3D12_RESOURCE_STATES kComputeLegal = D3D12_RESOURCE_STATE_UNORDERED_ACCESS | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE |
                                                D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_COPY_DEST |
                                                D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
bool compute_legal(D3D12_RESOURCE_STATES s) { return s == D3D12_RESOURCE_STATE_COMMON || (s & ~kComputeLegal) == 0; }

D3D12_RESOURCE_STATES state_for(Usage u, uint32_t queue, bool headless) {
  const D3D12_RESOURCE_STATES read_shader = queue == 0 ? (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                                                       : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  switch (u) {
    case Usage::ShaderRead: case Usage::StorageRead: return read_shader;
    case Usage::ColorTarget: return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case Usage::DepthTarget: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    case Usage::StorageWrite: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case Usage::UniformRead: case Usage::VertexRead: return D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
    case Usage::IndirectRead: return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    case Usage::TransferSrc: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case Usage::TransferDst: return D3D12_RESOURCE_STATE_COPY_DEST;
    case Usage::Present: return headless ? D3D12_RESOURCE_STATE_COPY_SOURCE : D3D12_RESOURCE_STATE_PRESENT;
    default: return D3D12_RESOURCE_STATE_COMMON;
  }
}

D3D12_RESOURCE_BARRIER transition_barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b{};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = r;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  return b;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------

std::unique_ptr<D3D12Backend> D3D12Backend::create(const D3D12BackendDesc& desc, std::string* error) {
  std::unique_ptr<D3D12Backend> be(new D3D12Backend());
  try {
    be->init(desc);
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return nullptr;
  }
  return be;
}

void D3D12Backend::init(const D3D12BackendDesc& desc) {
  // ---- debug layer (optional) ----
  UINT dxgi_flags = 0;
  bool want_validation = desc.validation;
  if (const char* env = std::getenv("IGNIS_VALIDATION")) want_validation = want_validation || env[0] == '1';
  if (want_validation) {
    ComPtr<ID3D12Debug> dbg;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) {
      dbg->EnableDebugLayer();
      dxgi_flags |= DXGI_CREATE_FACTORY_DEBUG;
      validation_active_ = true;
    } else {
      std::fprintf(stderr, "[ignis] validation requested but the D3D12 debug layer is unavailable (install Graphics Tools)\n");
    }
  }

  IGNIS_DX(CreateDXGIFactory2(dxgi_flags, IID_PPV_ARGS(&factory_)));

  // ---- adapter: best hardware adapter, else WARP ----
  ComPtr<IDXGIAdapter1> adapter;
  if (!desc.prefer_warp) {
    ComPtr<IDXGIFactory6> f6;
    if (SUCCEEDED(factory_.As(&f6))) {
      for (UINT i = 0; SUCCEEDED(f6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))); ++i) {
        DXGI_ADAPTER_DESC1 d;
        adapter->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr)))
          break;
        adapter.Reset();
      }
    } else {
      for (UINT i = 0; SUCCEEDED(factory_->EnumAdapters1(i, &adapter)); ++i) {
        DXGI_ADAPTER_DESC1 d;
        adapter->GetDesc1(&d);
        if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr)))
          break;
        adapter.Reset();
      }
    }
  }
  if (!adapter) {
    ComPtr<IDXGIAdapter> warp;
    IGNIS_DX(factory_->EnumWarpAdapter(IID_PPV_ARGS(&warp)));
    IGNIS_DX(warp.As(&adapter));
  }
  {
    DXGI_ADAPTER_DESC1 d;
    adapter->GetDesc1(&d);
    char name[128];
    std::snprintf(name, sizeof name, "%ls", d.Description);
    adapter_name_ = name;
  }
  IGNIS_DX(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)));
  {
    D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
    if (SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o))) heap_tier_ = o.ResourceHeapTier;
  }
  {
    D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
    if (SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof o)))
      bindless_supported_ = o.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
  }
  if (validation_active_ && SUCCEEDED(device_.As(&info_queue_))) {
    // Messages for conditions the backend handles by design: stale/foreign pipeline-library blobs are rejected and
    // replaced by an empty library, and clear colours are chosen per pass (the clear-value hint is only a perf tip).
    D3D12_MESSAGE_ID deny[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
                               D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE,
                               D3D12_MESSAGE_ID_CREATEPIPELINELIBRARY_INVALIDLIBRARYBLOB,
                               D3D12_MESSAGE_ID_CREATEPIPELINELIBRARY_DRIVERVERSIONMISMATCH,
                               D3D12_MESSAGE_ID_CREATEPIPELINELIBRARY_ADAPTERVERSIONMISMATCH,
                               D3D12_MESSAGE_ID_LOADPIPELINE_NAMENOTFOUND,  // cold lookups: we create and store the PSO
                               D3D12_MESSAGE_ID_LOADPIPELINE_INVALIDDESC,   // changed shader/state under an old name
                               D3D12_MESSAGE_ID_STOREPIPELINE_DUPLICATENAME};
    D3D12_INFO_QUEUE_FILTER f{};
    f.DenyList.NumIDs = UINT(sizeof deny / sizeof deny[0]);
    f.DenyList.pIDList = deny;
    info_queue_->AddStorageFilterEntries(&f);
  }

  // Pipeline library: seeded from disk; the runtime validates the blob against this driver/adapter and rejects
  // foreign or corrupt data, in which case we fall back to an empty library.
  pipeline_cache_path_ = desc.pipeline_cache_path;
  if (ComPtr<ID3D12Device1> dev1; SUCCEEDED(device_.As(&dev1))) {
    static const IID kLibIid = {0xc64226a8, 0x9201, 0x46af, {0xb4, 0xcc, 0x53, 0xfb, 0x9f, 0xf7, 0x41, 0x4f}};
    std::vector<char>& blob = library_blob_;  // the library reads from this memory for its whole lifetime
    if (!pipeline_cache_path_.empty()) {
      std::ifstream f(pipeline_cache_path_, std::ios::binary);
      if (f) blob.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    void* lib = nullptr;
    if (!blob.empty() && SUCCEEDED(dev1->CreatePipelineLibrary(blob.data(), blob.size(), kLibIid, &lib))) {
      library_loaded_bytes_ = blob.size();
    } else if (SUCCEEDED(dev1->CreatePipelineLibrary(nullptr, 0, kLibIid, &lib))) {
      library_loaded_bytes_ = 0;
    } else {
      lib = nullptr;
    }
    library_.Attach(static_cast<ID3D12PipelineLibrary*>(lib));
  }

  // ---- queues + fences (graphics + a real second COMPUTE queue) ----
  for (uint32_t q = 0; q < 2; ++q) {
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = q == 0 ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE;
    IGNIS_DX(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_[q])));
    IGNIS_DX(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_[q])));
  }
  event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

  // ---- descriptor heaps ----
  auto make_heap = [&](D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t n, bool visible, ComPtr<ID3D12DescriptorHeap>& out) {
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = type;
    hd.NumDescriptors = n;
    hd.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    IGNIS_DX(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&out)));
  };
  make_heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvCapacity, false, rtv_heap_);
  make_heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDsvCapacity, false, dsv_heap_);
  for (auto& h : srv_heap_) make_heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvCapacity, true, h);
  rtv_inc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  dsv_inc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  srv_inc_ = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

  // ---- universal root signature ----
  {
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 0, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 4, 0, 0, 4};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {2, ranges};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 4};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_STATIC_SAMPLER_DESC ss{};
    ss.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    ss.AddressU = ss.AddressV = ss.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    ss.MaxLOD = D3D12_FLOAT32_MAX;
    ss.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rd{2, params, 1, &ss, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, err;
    HRESULT hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err);
    if (FAILED(hr)) throw std::runtime_error(std::string("root signature: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"));
    IGNIS_DX(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_sig_)));
  }

  // ---- presentation target ----
  req_w_ = desc.width;
  req_h_ = desc.height;
  if (desc.hwnd) {
    drawable_size_ = desc.drawable_size;
    if (drawable_size_) drawable_size_(req_w_, req_h_);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = req_w_;
    sd.Height = req_h_;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;  // flip model needs a non-sRGB buffer; the RTV is sRGB
    sd.SampleDesc = {1, 0};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    {   // tearing (PresentMode::Off) needs the swapchain made for it, where the system supports it
      ComPtr<IDXGIFactory5> f5;
      BOOL allow = FALSE;
      if (SUCCEEDED(factory_.As(&f5)) && SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof allow)) && allow) tearing_ = true;
    }
    if (tearing_) sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    present_mode_ = desc.present_mode;
    ComPtr<IDXGISwapChain1> sc1;
    IGNIS_DX(factory_->CreateSwapChainForHwnd(queue_[0].Get(), static_cast<HWND>(desc.hwnd), &sd, nullptr, nullptr, &sc1));
    factory_->MakeWindowAssociation(static_cast<HWND>(desc.hwnd), DXGI_MWA_NO_ALT_ENTER);
    IGNIS_DX(sc1.As(&swapchain_));
    create_swapchain_targets();
  } else {
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = desc.width;
    rd.Height = desc.height;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = kBackbufferFormat;
    rd.SampleDesc = {1, 0};
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE cv{kBackbufferFormat, {0, 0, 0, 1}};
    IGNIS_DX(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, &cv, IID_PPV_ARGS(&headless_res_)));
    headless_.resource = headless_res_.Get();
    headless_.format = kBackbufferFormat;
    headless_.width = desc.width;
    headless_.height = desc.height;
    headless_.rtv = alloc_rtv();
    device_->CreateRenderTargetView(headless_res_.Get(), nullptr, headless_.rtv);
    persistent_rtv_end_ = rtv_next_;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    UINT64 total = 0;
    device_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, nullptr, nullptr, &total);
    D3D12_HEAP_PROPERTIES rp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc = {1, 0};
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    IGNIS_DX(device_->CreateCommittedResource(&rp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_buf_)));
    IGNIS_DX(readback_buf_->Map(0, nullptr, &readback_ptr_));
  }
}

D3D12Backend::~D3D12Backend() {
  if (device_) {
    try { wait_idle(); } catch (...) {}
  }
  if (library_ && !pipeline_cache_path_.empty()) save_pipeline_cache(pipeline_cache_path_);
  if (event_) CloseHandle(event_);
  if (readback_buf_ && readback_ptr_) readback_buf_->Unmap(0, nullptr);
  for (auto& h : host_buffers_) h.resource->Unmap(0, nullptr);
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::alloc_rtv() {
  if (rtv_next_ >= kRtvCapacity) throw std::runtime_error("RTV heap exhausted");
  D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += size_t(rtv_next_++) * rtv_inc_;
  return h;
}
D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::alloc_dsv() {
  if (dsv_next_ >= kDsvCapacity) throw std::runtime_error("DSV heap exhausted");
  D3D12_CPU_DESCRIPTOR_HANDLE h = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += size_t(dsv_next_++) * dsv_inc_;
  return h;
}
D3D12_CPU_DESCRIPTOR_HANDLE D3D12Backend::alloc_cbv_srv_uav(D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
  if (srv_next_ >= kSrvCapacity) throw std::runtime_error("shader-visible descriptor heap exhausted for this frame");
  ID3D12DescriptorHeap* h = srv_heap_[frame_].Get();
  D3D12_CPU_DESCRIPTOR_HANDLE c = h->GetCPUDescriptorHandleForHeapStart();
  c.ptr += size_t(srv_next_) * srv_inc_;
  if (gpu) {
    *gpu = h->GetGPUDescriptorHandleForHeapStart();
    gpu->ptr += uint64_t(srv_next_) * srv_inc_;
  }
  ++srv_next_;
  return c;
}

void D3D12Backend::create_swapchain_targets() {
  DXGI_SWAP_CHAIN_DESC1 sd;
  swapchain_->GetDesc1(&sd);
  sc_buffers_.assign(sd.BufferCount, {});
  sc_rtvs_.assign(sd.BufferCount, {});
  rtv_next_ = 0;
  for (uint32_t i = 0; i < sd.BufferCount; ++i) {
    IGNIS_DX(swapchain_->GetBuffer(i, IID_PPV_ARGS(&sc_buffers_[i])));
    sc_rtvs_[i] = alloc_rtv();
    D3D12_RENDER_TARGET_VIEW_DESC rv{};
    rv.Format = kBackbufferFormat;
    rv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    device_->CreateRenderTargetView(sc_buffers_[i].Get(), &rv, sc_rtvs_[i]);
  }
  persistent_rtv_end_ = rtv_next_;
  req_w_ = sd.Width;
  req_h_ = sd.Height;
}

void D3D12Backend::release_swapchain_targets() {
  for (auto& b : sc_buffers_) state_.erase(b.Get());
  sc_buffers_.clear();
}

void D3D12Backend::wait_fence(ID3D12Fence* f, uint64_t value) {
  if (f->GetCompletedValue() >= value) return;
  IGNIS_DX(f->SetEventOnCompletion(value, event_));
  WaitForSingleObject(event_, INFINITE);
}

void D3D12Backend::submit_and_wait(const std::function<void(ID3D12GraphicsCommandList*)>& record) {
  ComPtr<ID3D12CommandAllocator> alloc;
  IGNIS_DX(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
  ComPtr<ID3D12GraphicsCommandList> list;
  IGNIS_DX(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)));
  record(list.Get());
  IGNIS_DX(list->Close());
  ID3D12CommandList* lists[] = {list.Get()};
  queue_[0]->ExecuteCommandLists(1, lists);
  wait_idle();
}

void D3D12Backend::submit_async(const std::function<void(ID3D12GraphicsCommandList*)>& record, std::vector<ComPtr<ID3D12Resource>> keep) {
  AsyncSubmit a;
  IGNIS_DX(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a.alloc)));
  IGNIS_DX(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, a.alloc.Get(), nullptr, IID_PPV_ARGS(&a.list)));
  record(a.list.Get());
  IGNIS_DX(a.list->Close());
  ID3D12CommandList* lists[] = {a.list.Get()};
  queue_[0]->ExecuteCommandLists(1, lists);
  IGNIS_DX(queue_[0]->Signal(fence_[0].Get(), ++fence_value_[0]));
  a.fence_value = fence_value_[0];
  a.keep = std::move(keep);
  async_.push_back(std::move(a));
}

void D3D12Backend::reclaim_async() {
  const uint64_t done = fence_[0]->GetCompletedValue();
  for (size_t i = 0; i < async_.size();) {
    if (async_[i].fence_value <= done) {
      async_[i] = std::move(async_.back());
      async_.pop_back();
    } else {
      ++i;
    }
  }
}

void D3D12Backend::wait_idle() {
  ++stats_.gpu_waits;
  for (uint32_t q = 0; q < 2; ++q) {
    IGNIS_DX(queue_[q]->Signal(fence_[q].Get(), ++fence_value_[q]));
    wait_fence(fence_[q].Get(), fence_value_[q]);
  }
  reclaim_async();
}

uint32_t D3D12Backend::validation_messages() {
  if (!info_queue_) return val_count_;
  UINT64 n = info_queue_->GetNumStoredMessagesAllowedByRetrievalFilter();
  for (UINT64 i = 0; i < n; ++i) {
    SIZE_T len = 0;
    info_queue_->GetMessage(i, nullptr, &len);
    std::vector<char> buf(len);
    auto* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
    if (SUCCEEDED(info_queue_->GetMessage(i, m, &len))) {
      if (m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
        ++val_count_;
        std::fprintf(stderr, "[d3d12 %s] %s\n", m->Severity <= D3D12_MESSAGE_SEVERITY_ERROR ? "error" : "warn", m->pDescription);
      }
    }
  }
  info_queue_->ClearStoredMessages();
  return val_count_;
}

ComPtr<ID3DBlob> D3D12Backend::compile_hlsl(const char* source, const char* entry, const char* target) {
  ComPtr<ID3DBlob> code, err;
  HRESULT hr = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, entry, target, D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, &err);
  if (FAILED(hr)) throw std::runtime_error(std::string("HLSL compile of ") + entry + " failed (hr=0x" + [&]{char b[16];std::snprintf(b,16,"%08x",(unsigned)hr);return std::string(b);}() + "): " + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"));
  return code;
}

ComPtr<ID3DBlob> D3D12Backend::shader_blob(const void* code, size_t size) {
  ComPtr<ID3DBlob> b;
  if (FAILED(D3DCreateBlob(size, &b))) throw std::runtime_error("D3DCreateBlob failed");
  std::memcpy(b->GetBufferPointer(), code, size);
  return b;
}

D3D12HostBuffer D3D12Backend::create_host_buffer(uint64_t size) {
  D3D12_HEAP_PROPERTIES rp{D3D12_HEAP_TYPE_READBACK};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = size;
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ComPtr<ID3D12Resource> r;
  IGNIS_DX(device_->CreateCommittedResource(&rp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)));
  D3D12HostBuffer hb;
  hb.resource = r.Get();
  hb.size = size;
  IGNIS_DX(r->Map(0, nullptr, &hb.ptr));
  host_owned_.push_back(r);
  host_buffers_.push_back(hb);
  state_[hb.resource] = D3D12_RESOURCE_STATE_COPY_DEST;
  return hb;
}

// ---- descriptors / binding ------------------------------------------------------------------------------------------------

BindTable D3D12Backend::new_bind_table() {
  BindTable t;
  t.cpu = alloc_cbv_srv_uav(&t.gpu);
  for (uint32_t i = 1; i < 8; ++i) alloc_cbv_srv_uav(nullptr);  // contiguous
  for (uint32_t slot = 0; slot < 8; ++slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = t.cpu;
    h.ptr += size_t(slot) * srv_inc_;
    if (slot == 0) {
      D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
      sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      sv.Texture2D.MipLevels = 1;
      device_->CreateShaderResourceView(nullptr, &sv, h);
    } else if (slot < 4) {
      D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
      sv.Format = DXGI_FORMAT_R32_TYPELESS;
      sv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      sv.Buffer.NumElements = 1;
      sv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
      device_->CreateShaderResourceView(nullptr, &sv, h);
    } else {
      D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
      uv.Format = DXGI_FORMAT_R32_TYPELESS;
      uv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
      uv.Buffer.NumElements = 1;
      uv.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
      device_->CreateUnorderedAccessView(nullptr, nullptr, &uv, h);
    }
  }
  return t;
}

void D3D12Backend::set_srv(const BindTable& t, uint32_t slot, const D3D12ImageRef& img) {
  D3D12_CPU_DESCRIPTOR_HANDLE h = t.cpu;
  h.ptr += size_t(slot) * srv_inc_;
  D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
  sv.Format = img.format;
  sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  sv.Texture2D.MipLevels = 1;
  device_->CreateShaderResourceView(img.resource, &sv, h);
}

void D3D12Backend::set_srv(const BindTable& t, uint32_t slot, const D3D12BufferRef& buf) {
  D3D12_CPU_DESCRIPTOR_HANDLE h = t.cpu;
  h.ptr += size_t(slot) * srv_inc_;
  D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
  sv.Format = DXGI_FORMAT_R32_TYPELESS;
  sv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  sv.Buffer.NumElements = static_cast<UINT>(buf.size / 4);
  sv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
  device_->CreateShaderResourceView(buf.resource, &sv, h);
}

void D3D12Backend::set_uav(const BindTable& t, uint32_t slot, const D3D12BufferRef& buf) {
  D3D12_CPU_DESCRIPTOR_HANDLE h = t.cpu;
  h.ptr += size_t(4 + slot) * srv_inc_;
  D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
  uv.Format = DXGI_FORMAT_R32_TYPELESS;
  uv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  uv.Buffer.NumElements = static_cast<UINT>(buf.size / 4);
  uv.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  device_->CreateUnorderedAccessView(buf.resource, nullptr, &uv, h);
}

void D3D12Backend::bind_graphics(const BindTable& t) {
  auto* c = cmd();
  ID3D12DescriptorHeap* heaps[] = {srv_heap_[frame_].Get()};  // a bindless bind may have switched heaps
  c->SetDescriptorHeaps(1, heaps);
  c->SetGraphicsRootSignature(root_sig_.Get());
  c->SetGraphicsRootDescriptorTable(0, t.gpu);
}
void D3D12Backend::bind_compute(const BindTable& t) {
  auto* c = cmd();
  ID3D12DescriptorHeap* heaps[] = {srv_heap_[frame_].Get()};
  c->SetDescriptorHeaps(1, heaps);
  c->SetComputeRootSignature(root_sig_.Get());
  c->SetComputeRootDescriptorTable(0, t.gpu);
}

// ---- imported buffers --------------------------------------------------------------------------------------------------------

D3D12BufferRef D3D12Backend::create_device_buffer(uint64_t size) {
  size = (std::max<uint64_t>(size, 4) + 3) & ~uint64_t(3);
  D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC bd{};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bd.Width = size;
  bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
  bd.SampleDesc = {1, 0};
  bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ComPtr<ID3D12Resource> r;
  IGNIS_DX(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)));
  device_bufs_.push_back(r);
  state_[r.Get()] = D3D12_RESOURCE_STATE_COMMON;
  return {r.Get(), size};
}

void D3D12Backend::destroy_device_buffer(D3D12BufferRef b) {
  for (size_t i = 0; i < device_bufs_.size(); ++i) {
    if (device_bufs_[i].Get() != b.resource) continue;
    wait_idle();
    state_.erase(b.resource);
    device_bufs_.erase(device_bufs_.begin() + long(i));
    return;
  }
  throw std::runtime_error("destroy_device_buffer: not a buffer created by create_device_buffer (or already destroyed)");
}

void D3D12Backend::retire_device_buffer(D3D12BufferRef b) {
  for (size_t i = 0; i < device_bufs_.size(); ++i) {
    if (device_bufs_[i].Get() != b.resource) continue;
    state_.erase(b.resource);
    retire_resource(std::move(device_bufs_[i]));
    device_bufs_.erase(device_bufs_.begin() + long(i));
    return;
  }
  throw std::runtime_error("retire_device_buffer: not a buffer created by create_device_buffer (or already destroyed)");
}

// ---- pipeline library ----------------------------------------------------------------------------------------------------------

ComPtr<ID3D12PipelineState> D3D12Backend::create_graphics_pso(const wchar_t* name, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
  ComPtr<ID3D12PipelineState> pso;
  if (library_ && !bypass_library_ && SUCCEEDED(library_->LoadGraphicsPipeline(name, &d, IID_PPV_ARGS(&pso)))) {
    ++pso_hits_;
    return pso;
  }
  IGNIS_DX(device_->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso)));
  if (library_ && !bypass_library_) library_->StorePipeline(name, pso.Get());  // E_INVALIDARG if the name exists: harmless
  return pso;
}

ComPtr<ID3D12PipelineState> D3D12Backend::create_compute_pso(const wchar_t* name, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d) {
  ComPtr<ID3D12PipelineState> pso;
  if (library_ && !bypass_library_ && SUCCEEDED(library_->LoadComputePipeline(name, &d, IID_PPV_ARGS(&pso)))) {
    ++pso_hits_;
    return pso;
  }
  IGNIS_DX(device_->CreateComputePipelineState(&d, IID_PPV_ARGS(&pso)));
  if (library_ && !bypass_library_) library_->StorePipeline(name, pso.Get());
  return pso;
}

bool D3D12Backend::save_pipeline_cache(const std::string& path) const {
  if (!library_) return false;
  const size_t n = library_->GetSerializedSize();
  if (n == 0) return false;
  std::vector<char> data(n);
  if (FAILED(library_->Serialize(data.data(), n))) return false;
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), std::streamsize(n));
    if (!f) return false;
  }
  std::remove(path.c_str());
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// ---- bindless ------------------------------------------------------------------------------------------------------------------

void D3D12Backend::bindless_init() {
  if (bindless_heap_) return;
  if (!bindless_supported_) throw std::runtime_error("bindless needs D3D12 resource binding tier 3, which this device lacks");
  D3D12_DESCRIPTOR_HEAP_DESC hd{};
  hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  hd.NumDescriptors = kBindlessImages + kBindlessBuffers;
  hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  IGNIS_DX(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&bindless_heap_)));

  D3D12_DESCRIPTOR_RANGE r0{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kBindlessImages, 0, 0, 0};
  D3D12_DESCRIPTOR_RANGE r1{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kBindlessBuffers, 0, 1, 0};
  D3D12_ROOT_PARAMETER params[4]{};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[0].DescriptorTable = {1, &r0};
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable = {1, &r1};
  params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[2].Constants = {0, 0, kBindlessMaxConstants};
  // 3: root SRV (t0, space1) = the renderer's per-frame scene block (ByteAddressBuffer); unused by other bindless users
  params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[3].Descriptor = {0, 1};
  for (auto& p : params) p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  // s0 = linear clamp, s1 = linear repeat, s2 = linear mirror (all trilinear, no anisotropy)
  D3D12_STATIC_SAMPLER_DESC ss[3]{};
  const D3D12_TEXTURE_ADDRESS_MODE modes[3] = {D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR};
  for (UINT i = 0; i < 3; ++i) {
    ss[i].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    ss[i].AddressU = ss[i].AddressV = ss[i].AddressW = modes[i];
    ss[i].MaxLOD = D3D12_FLOAT32_MAX;
    ss[i].ShaderRegister = i;
    ss[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  }
  D3D12_ROOT_SIGNATURE_DESC rd{4, params, 3, ss, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
  ComPtr<ID3DBlob> blob, err;
  HRESULT hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err);
  if (FAILED(hr)) throw std::runtime_error(std::string("bindless root signature: ") + (err ? static_cast<const char*>(err->GetBufferPointer()) : "?"));
  IGNIS_DX(device_->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&bindless_root_)));
}

ID3D12RootSignature* D3D12Backend::bindless_root_signature() {
  bindless_init();
  return bindless_root_.Get();
}

void D3D12Backend::bindless_retire() {
  reclaim_async();
  for (size_t i = 0; i < retired_bufs_.size();) {
    if (stats_.frames >= retired_bufs_[i].retire_frame) {
      retired_bufs_[i] = std::move(retired_bufs_.back());
      retired_bufs_.pop_back();
    } else {
      ++i;
    }
  }
  for (size_t i = 0; i < bindless_pending_.size();) {
    if (stats_.frames >= bindless_pending_[i].retire_frame) {
      auto& p = bindless_pending_[i];
      (p.image ? bindless_img_free_ : bindless_buf_free_).push_back(p.slot);
      bindless_pending_[i] = bindless_pending_.back();
      bindless_pending_.pop_back();
    } else {
      ++i;
    }
  }
}

uint32_t D3D12Backend::bindless_add_image(ID3D12Resource* tex, DXGI_FORMAT fmt) {
  bindless_init();
  uint32_t slot;
  if (!bindless_img_free_.empty()) { slot = bindless_img_free_.back(); bindless_img_free_.pop_back(); }
  else if (bindless_img_next_ < kBindlessImages) slot = bindless_img_next_++;
  else throw std::runtime_error("bindless image table is full");
  D3D12_RESOURCE_DESC rd = tex->GetDesc();
  D3D12_SHADER_RESOURCE_VIEW_DESC sv{};
  sv.Format = fmt == DXGI_FORMAT_UNKNOWN ? rd.Format : fmt;
  sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  sv.Texture2D.MipLevels = rd.MipLevels;
  D3D12_CPU_DESCRIPTOR_HANDLE h = bindless_heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += size_t(slot) * srv_inc_;
  device_->CreateShaderResourceView(tex, &sv, h);
  return slot;
}

uint32_t D3D12Backend::bindless_add_buffer(ID3D12Resource* buf, uint64_t size) {
  bindless_init();
  uint32_t slot;
  if (!bindless_buf_free_.empty()) { slot = bindless_buf_free_.back(); bindless_buf_free_.pop_back(); }
  else if (bindless_buf_next_ < kBindlessBuffers) slot = bindless_buf_next_++;
  else throw std::runtime_error("bindless buffer table is full");
  D3D12_UNORDERED_ACCESS_VIEW_DESC uv{};
  uv.Format = DXGI_FORMAT_R32_TYPELESS;
  uv.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
  uv.Buffer.NumElements = static_cast<UINT>(size / 4);
  uv.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
  D3D12_CPU_DESCRIPTOR_HANDLE h = bindless_heap_->GetCPUDescriptorHandleForHeapStart();
  h.ptr += size_t(kBindlessImages + slot) * srv_inc_;
  device_->CreateUnorderedAccessView(buf, nullptr, &uv, h);
  return slot;
}

void D3D12Backend::bindless_remove_image(uint32_t slot) { bindless_pending_.push_back({true, slot, stats_.frames + kFramesInFlight}); }
void D3D12Backend::bindless_remove_buffer(uint32_t slot) { bindless_pending_.push_back({false, slot, stats_.frames + kFramesInFlight}); }

void D3D12Backend::bindless_set_heap_and_tables(bool compute, const uint32_t* constants, uint32_t count) {
  bindless_init();
  if (count > kBindlessMaxConstants) throw std::runtime_error("bindless root constants: at most 32 dwords");
  auto* c = cmd();
  ID3D12DescriptorHeap* heaps[] = {bindless_heap_.Get()};
  c->SetDescriptorHeaps(1, heaps);
  D3D12_GPU_DESCRIPTOR_HANDLE imgs = bindless_heap_->GetGPUDescriptorHandleForHeapStart();
  D3D12_GPU_DESCRIPTOR_HANDLE bufs = imgs;
  bufs.ptr += uint64_t(kBindlessImages) * srv_inc_;
  if (compute) {
    c->SetComputeRootSignature(bindless_root_.Get());
    c->SetComputeRootDescriptorTable(0, imgs);
    c->SetComputeRootDescriptorTable(1, bufs);
    if (count) c->SetComputeRoot32BitConstants(2, count, constants, 0);
  } else {
    c->SetGraphicsRootSignature(bindless_root_.Get());
    c->SetGraphicsRootDescriptorTable(0, imgs);
    c->SetGraphicsRootDescriptorTable(1, bufs);
    if (count) c->SetGraphicsRoot32BitConstants(2, count, constants, 0);
  }
}
void D3D12Backend::bind_bindless_compute(const uint32_t* constants, uint32_t count) { bindless_set_heap_and_tables(true, constants, count); }
void D3D12Backend::bind_bindless_graphics(const uint32_t* constants, uint32_t count) { bindless_set_heap_and_tables(false, constants, count); }

// ---- frame driver -------------------------------------------------------------------------------------------------------------

void D3D12Backend::set_present_mode(PresentMode m) { present_mode_ = m; }   // takes effect at the next Present

PresentMode D3D12Backend::present_mode() const {
  if (!swapchain_) return PresentMode::VSync;
  return present_mode_ == PresentMode::Off && !tearing_ ? PresentMode::Fast : present_mode_;
}

bool D3D12Backend::acquire() {
  hr_check(device_->GetDeviceRemovedReason(), "D3D12 device removed (GPU reset or driver crash)");  // fail loudly instead of rendering into a dead device
  wait_fence(fence_[0].Get(), frame_done_[frame_]);  // previous use of this frame slot has finished

  if (swapchain_) {
    uint32_t w = req_w_, h = req_h_;
    if (drawable_size_) drawable_size_(w, h);
    if (w == 0 || h == 0) return false;  // minimized
    if (needs_resize_ || w != req_w_ || h != req_h_) {
      wait_idle();
      release_swapchain_targets();
      IGNIS_DX(swapchain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, tearing_ ? UINT(DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) : 0u));
      create_swapchain_targets();
      needs_resize_ = false;
    }
    const UINT idx = swapchain_->GetCurrentBackBufferIndex();
    backbuffer_ = {sc_buffers_[idx].Get(), sc_rtvs_[idx], {}, kBackbufferFormat, req_w_, req_h_};
  } else {
    backbuffer_ = headless_;
  }

  for (auto& q : qf_[frame_]) {
    for (auto& s : q.slots) IGNIS_DX(s.alloc->Reset());
    q.used = 0;
  }
  srv_next_ = 0;
  bindless_retire();
  acquired_ = true;
  return true;
}

void D3D12Backend::bind_backbuffer(ResourceHandle h) { imports_[h.id] = backbuffer_; }

D3D12ImageRef D3D12Backend::image(ResourceHandle h) const {
  if (auto it = imports_.find(h.id); it != imports_.end()) return it->second;
  if (h.id < res_.size() && res_[h.id].is_image) return res_[h.id].image;
  throw std::runtime_error("D3D12Backend::image: resource has no GPU image bound");
}

D3D12BufferRef D3D12Backend::buffer(ResourceHandle h) const {
  if (auto it = imported_buffers_.find(h.id); it != imported_buffers_.end()) return it->second;
  if (h.id < res_.size() && res_[h.id].is_buffer) return {res_[h.id].res.Get(), res_[h.id].size};
  throw std::runtime_error("D3D12Backend::buffer: resource has no GPU buffer bound");
}

void D3D12Backend::destroy_transients() {
  for (auto& r : res_)
    if (r.res) state_.erase(r.res.Get());
  res_.clear();
  heaps_.clear();
  realized_ = false;
}

void D3D12Backend::realize(const RenderGraph& g, const CompiledGraph& plan) {
  if (realized_ && plan.signature == realized_sig_) return;
  wait_idle();
  destroy_transients();
  rtv_next_ = persistent_rtv_end_;
  dsv_next_ = 0;
  res_.assign(g.resource_count(), {});

  auto describe = [&](uint32_t r) {
    const ResourceInfo& ri = g.resource(r);
    const uint32_t mask = plan.resource_usage[r];
    auto has = [&](Usage u) { return (mask & usage_bit(u)) != 0; };
    D3D12_RESOURCE_DESC d{};
    d.MipLevels = 1;
    d.DepthOrArraySize = 1;
    d.SampleDesc = {1, 0};
    if (ri.is_image) {
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      d.Width = ri.image.width;
      d.Height = ri.image.height;
      d.Format = to_dxgi(ri.image.format);
      if (ri.image.format == Format::D32_FLOAT && has(Usage::ShaderRead)) d.Format = DXGI_FORMAT_R32_TYPELESS;  // depth that shaders also sample (views: D32 / R32_FLOAT)
      d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
      if (has(Usage::ColorTarget)) d.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      if (has(Usage::DepthTarget)) d.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
      if ((has(Usage::StorageRead) || has(Usage::StorageWrite)) && !has(Usage::DepthTarget)) d.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    } else {
      d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
      d.Width = align_up(std::max<uint64_t>(ri.size, 4), 4);
      d.Height = 1;
      d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      if (has(Usage::StorageWrite)) d.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }
    return d;
  };

  for (const AliasSlot& slot : plan.slots) {
    std::vector<uint32_t> members;
    for (uint32_t r : slot.resources)
      if (g.resource(r).is_image || g.resource(r).is_buffer) members.push_back(r);
    if (members.empty()) continue;

    // Resource-heap tier 1 cannot mix buffers / RT-DS textures / other textures in one heap.
    auto category = [&](uint32_t r) {
      D3D12_RESOURCE_DESC d = describe(r);
      if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return 0;
      return (d.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) ? 1 : 2;
    };
    bool mixed = false;
    for (uint32_t r : members) mixed = mixed || category(r) != category(members[0]);
    const bool can_alias = members.size() > 1 && (heap_tier_ >= D3D12_RESOURCE_HEAP_TIER_2 || !mixed);

    // Either one heap shared by the whole slot (aliasing) or one heap per resource (no sharing).
    std::vector<std::vector<uint32_t>> groups;
    if (can_alias) groups.push_back(members);
    else for (uint32_t r : members) groups.push_back({r});

    for (auto& grp : groups) {
      uint64_t size = 0, alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
      for (uint32_t r : grp) {
        D3D12_RESOURCE_DESC d = describe(r);
        D3D12_RESOURCE_ALLOCATION_INFO ai = device_->GetResourceAllocationInfo(0, 1, &d);
        size = std::max<uint64_t>(size, ai.SizeInBytes);
        alignment = std::max<uint64_t>(alignment, ai.Alignment);
      }
      D3D12_HEAP_DESC hd{};
      hd.SizeInBytes = align_up(size, alignment);
      hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
      hd.Alignment = alignment;
      if (heap_tier_ >= D3D12_RESOURCE_HEAP_TIER_2) hd.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
      else {
        const int cat = category(grp[0]);
        hd.Flags = cat == 0 ? D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS
                            : (cat == 1 ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES);
      }
      ComPtr<ID3D12Heap> heap;
      IGNIS_DX(device_->CreateHeap(&hd, IID_PPV_ARGS(&heap)));
      heaps_.push_back(heap);

      for (uint32_t r : grp) {
        const ResourceInfo& ri = g.resource(r);
        D3D12_RESOURCE_DESC d = describe(r);
        D3D12_CLEAR_VALUE cv{};
        const D3D12_CLEAR_VALUE* pcv = nullptr;
        if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) { cv.Format = d.Format; pcv = &cv; }
        else if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) { cv.Format = to_dxgi(ri.image.format); cv.DepthStencil = {1.0f, 0}; pcv = &cv; }
        Res& out = res_[r];
        IGNIS_DX(device_->CreatePlacedResource(heap.Get(), 0, &d, D3D12_RESOURCE_STATE_COMMON, pcv, IID_PPV_ARGS(&out.res)));
        out.aliased = grp.size() > 1;
        out.is_image = ri.is_image;
        out.is_buffer = ri.is_buffer;
        out.size = d.Width;
        out.rt_or_ds = (d.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
        state_[out.res.Get()] = D3D12_RESOURCE_STATE_COMMON;
        if (ri.is_image) {
          out.image = {out.res.Get(), {}, {}, to_dxgi(ri.image.format), ri.image.width, ri.image.height};
          if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) {
            out.image.rtv = alloc_rtv();
            device_->CreateRenderTargetView(out.res.Get(), nullptr, out.image.rtv);
          }
          if (d.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) {
            out.image.dsv = alloc_dsv();
            D3D12_DEPTH_STENCIL_VIEW_DESC dvd{};
            dvd.Format = to_dxgi(ri.image.format);
            dvd.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
            device_->CreateDepthStencilView(out.res.Get(), &dvd, out.image.dsv);
          }
        }
      }
    }
  }
  realized_sig_ = plan.signature;
  realized_ = true;
}

// ---- command recording / batching ------------------------------------------------------------------------------------------

ID3D12GraphicsCommandList* D3D12Backend::open_batch(uint32_t q) {
  if (open_[q] >= 0) return batches_[open_[q]].list;
  QueueFrame& qf = qf_[frame_][q];
  if (qf.used == qf.slots.size()) {
    CmdSlot s;
    const auto type = q == 0 ? D3D12_COMMAND_LIST_TYPE_DIRECT : D3D12_COMMAND_LIST_TYPE_COMPUTE;
    IGNIS_DX(device_->CreateCommandAllocator(type, IID_PPV_ARGS(&s.alloc)));
    IGNIS_DX(device_->CreateCommandList(0, type, s.alloc.Get(), nullptr, IID_PPV_ARGS(&s.list)));
    IGNIS_DX(s.list->Close());
    qf.slots.push_back(std::move(s));
  }
  CmdSlot& s = qf.slots[qf.used++];
  IGNIS_DX(s.list->Reset(s.alloc.Get(), nullptr));
  ID3D12DescriptorHeap* heaps[] = {srv_heap_[frame_].Get()};
  s.list->SetDescriptorHeaps(1, heaps);
  Batch b;
  b.queue = q;
  b.list = s.list.Get();
  batches_.push_back(b);
  open_[q] = static_cast<int>(batches_.size() - 1);
  return b.list;
}

void D3D12Backend::close_batch(uint32_t q, bool signal, uint64_t* value) {
  if (open_[q] < 0) return;
  Batch& b = batches_[open_[q]];
  IGNIS_DX(b.list->Close());
  if (signal) {
    b.signal_value = ++fence_value_[q];
    if (value) *value = b.signal_value;
  }
  open_[q] = -1;
}

void D3D12Backend::emit_barriers(ID3D12GraphicsCommandList* list, std::vector<D3D12_RESOURCE_BARRIER>& v) {
  if (!v.empty()) list->ResourceBarrier(static_cast<UINT>(v.size()), v.data());
  v.clear();
}

// Decide where this pass's work goes: wait for the other queue if needed, and bounce barriers that a compute
// list cannot perform (e.g. RENDER_TARGET -> SRV) through the graphics queue.
void D3D12Backend::begin_pass_batch() {
  pass_started_ = true;
  const uint32_t q = cur_queue_;
  uint64_t need = 0;
  for (uint32_t p : cur_wait_on_) {
    auto it = pass_signal_.find(p);
    if (it == pass_signal_.end() || it->second.first == q) throw std::runtime_error("cross-queue wait on an unsignalled pass");
    need = std::max(need, it->second.second);
  }
  if (q == 1) {
    std::vector<D3D12_RESOURCE_BARRIER> bounce, keep;
    for (auto& b : pending_) {
      if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION && !compute_legal(b.Transition.StateBefore)) bounce.push_back(b);
      else keep.push_back(b);
    }
    if (!bounce.empty()) {
      pending_ = std::move(keep);
      close_batch(0, false);
      auto* gl = open_batch(0);
      emit_barriers(gl, bounce);
      uint64_t v = 0;
      close_batch(0, true, &v);
      need = std::max(need, v);  // the compute pass waits for the graphics-side transition
      ++stats_.cross_queue_waits;
    }
  }
  if (need > waited_[q]) {
    close_batch(q, false);  // work recorded so far must not be delayed by the new wait
    open_batch(q);
    batches_[open_[q]].wait_value = need;
    waited_[q] = need;
    ++stats_.cross_queue_waits;
  }
  open_batch(q);
}

ID3D12GraphicsCommandList* D3D12Backend::cmd() {
  if (!pass_started_) begin_pass_batch();
  ID3D12GraphicsCommandList* c = open_batch(cur_queue_);
  flush_barriers();
  return c;
}

void D3D12Backend::flush_barriers() {
  if (pending_.empty() && pending_discard_.empty()) return;
  ID3D12GraphicsCommandList* c = open_batch(cur_queue_);
  emit_barriers(c, pending_);
  if (cur_queue_ == 0)
    for (ID3D12Resource* r : pending_discard_) c->DiscardResource(r, nullptr);  // RT/DS activation after aliasing
  pending_discard_.clear();
}

void D3D12Backend::begin_frame(uint64_t heap) {
  if (!acquired_) throw std::runtime_error("D3D12Backend::begin_frame without a successful acquire()");
  stats_.heap_bytes = heap;
  batches_.clear();
  open_[0] = open_[1] = -1;
  waited_[0] = waited_[1] = 0;
  pass_signal_.clear();
  compute_used_ = false;
  cur_queue_ = 0;
  pass_started_ = true;
  pending_.clear();
  pending_discard_.clear();
}

void D3D12Backend::begin_pass(const PassInfo& pass) {
  cur_queue_ = pass.queue == QueueType::Graphics ? 0u : 1u;
  cur_wait_on_ = pass.wait_on;
  cur_signals_ = pass.signals;
  cur_pass_ = pass.index;
  pass_started_ = false;  // batching decisions wait until the pass's transitions are known (cmd())
  if (cur_queue_ == 1) compute_used_ = true;
  ++stats_.passes;
}

void D3D12Backend::end_pass() {
  cmd();  // makes sure the pass started and its barriers were flushed
  if (cur_signals_) {
    uint64_t v = 0;
    close_batch(cur_queue_, true, &v);
    pass_signal_[cur_pass_] = {cur_queue_, v};
  }
  cur_signals_ = false;
  cur_wait_on_.clear();
  cur_queue_ = 0;     // trailing commands (final transitions, readback) belong to graphics
  pass_started_ = true;
}

void D3D12Backend::transition(uint32_t resource, Usage from, Usage to) {
  ID3D12Resource* res = nullptr;
  bool aliased = false, rt_or_ds = false;
  if (auto it = imports_.find(resource); it != imports_.end()) res = it->second.resource;
  else if (auto ib = imported_buffers_.find(resource); ib != imported_buffers_.end()) res = ib->second.resource;
  else if (resource < res_.size() && res_[resource].res) {
    res = res_[resource].res.Get();
    aliased = res_[resource].aliased;
    rt_or_ds = res_[resource].rt_or_ds;
  }
  if (!res) throw std::runtime_error("transition on a resource without GPU backing");

  const bool headless_target = !swapchain_;
  D3D12_RESOURCE_STATES after = state_for(to, cur_queue_, headless_target);
  D3D12_RESOURCE_STATES& tracked = state_.try_emplace(res, D3D12_RESOURCE_STATE_COMMON).first->second;

  if (from == Usage::Undefined && aliased) {
    D3D12_RESOURCE_BARRIER ab{};
    ab.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    ab.Aliasing.pResourceBefore = nullptr;
    ab.Aliasing.pResourceAfter = res;
    pending_.push_back(ab);
  }
  if (tracked != after) {
    pending_.push_back(transition_barrier(res, tracked, after));
    tracked = after;
  } else if (after == D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
    D3D12_RESOURCE_BARRIER ub{};
    ub.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    ub.UAV.pResource = res;
    pending_.push_back(ub);
  }
  if (from == Usage::Undefined && aliased && rt_or_ds) pending_discard_.push_back(res);
  ++stats_.barriers;
}

void D3D12Backend::end_frame() {
  cur_queue_ = 0;
  pass_started_ = true;
  ID3D12GraphicsCommandList* c = cmd();  // final transitions (-> Present / COPY_SOURCE) go to graphics

  if (headless() && readback_requested_) {
    D3D12_RESOURCE_DESC rd = headless_res_->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
    device_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = readback_buf_.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    src.pResource = headless_res_.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    c->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    readback_requested_ = false;
  }

  // Join: the frame fence lives on the graphics queue, so graphics must (transitively) wait for compute.
  if (compute_used_) {
    uint64_t vc = 0;
    close_batch(1, true, &vc);
    if (vc == 0) vc = fence_value_[1];  // last compute batch already carried a signal
    if (vc > waited_[0]) {
      close_batch(0, false);
      open_batch(0);
      batches_[open_[0]].wait_value = vc;
      waited_[0] = vc;
      ++stats_.cross_queue_waits;
    }
  }
  close_batch(0, false);

  // Submit in creation order (a batch only ever waits on earlier-created batches).
  for (Batch& b : batches_) {
    if (b.wait_value) IGNIS_DX(queue_[b.queue]->Wait(fence_[1 - b.queue].Get(), b.wait_value));
    ID3D12CommandList* lists[] = {b.list};
    queue_[b.queue]->ExecuteCommandLists(1, lists);
    if (b.signal_value) IGNIS_DX(queue_[b.queue]->Signal(fence_[b.queue].Get(), b.signal_value));
    ++stats_.submissions;
  }
  IGNIS_DX(queue_[0]->Signal(fence_[0].Get(), ++fence_value_[0]));
  frame_done_[frame_] = fence_value_[0];
  have_submitted_ = true;
  hr_check(device_->GetDeviceRemovedReason(), "D3D12 device removed (GPU reset or driver crash)");

  if (swapchain_) {
    const bool off = present_mode_ == PresentMode::Off && tearing_;
    HRESULT hr = swapchain_->Present(present_mode_ == PresentMode::VSync ? 1 : 0, off ? DXGI_PRESENT_ALLOW_TEARING : 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) hr_check(device_->GetDeviceRemovedReason(), "device removed");
    else hr_check(hr, "IDXGISwapChain::Present");
  }
  acquired_ = false;
  imports_.clear();
  imported_buffers_.clear();
  frame_ = (frame_ + 1) % kFramesInFlight;
  ++stats_.frames;
}

bool D3D12Backend::read_back(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
  if (!headless() || !have_submitted_ || !readback_ptr_) return false;
  wait_idle();
  D3D12_RESOURCE_DESC rd = headless_res_->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
  device_->GetCopyableFootprints(&rd, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
  w = headless_.width;
  h = headless_.height;
  rgba.resize(size_t(w) * h * 4);
  const uint8_t* base = static_cast<const uint8_t*>(readback_ptr_) + fp.Offset;
  for (uint32_t y = 0; y < h; ++y) std::memcpy(&rgba[size_t(y) * w * 4], base + size_t(y) * fp.Footprint.RowPitch, size_t(w) * 4);
  return true;
}

}  // namespace ignis
