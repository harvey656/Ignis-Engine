// Direct3D 12 render backend. Consumes the same CompiledGraph as the Vulkan backend:
//  * graph resources become committed/placed resources; transient aliasing uses placed resources in one heap
//    per alias slot (+ aliasing barriers)
//  * resource states / barriers are derived from graph transitions (legacy barriers; state tracked per resource)
//  * async compute = a second COMPUTE command queue; queues are ordered with one ID3D12Fence per queue
//  * windowed (flip-model swapchain on an HWND) or headless (offscreen target + CPU readback)
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/backend.h"
#include "render/render_graph.h"
#include "render/shader_library.h"

#if defined(__MINGW32__) && !defined(__ID3D12PipelineLibrary_INTERFACE_DEFINED__)
// mingw-w64's d3d12.h declares ID3D12Device1::CreatePipelineLibrary but not the interface it returns.
// Layout and IID taken from Microsoft's published d3d12.h.
#define __ID3D12PipelineLibrary_INTERFACE_DEFINED__
MIDL_INTERFACE("c64226a8-9201-46af-b4cc-53fb9ff7414f")
ID3D12PipelineLibrary : public ID3D12DeviceChild {
public:
  virtual HRESULT STDMETHODCALLTYPE StorePipeline(LPCWSTR pName, ID3D12PipelineState* pPipeline) = 0;
  virtual HRESULT STDMETHODCALLTYPE LoadGraphicsPipeline(LPCWSTR pName, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState) = 0;
  virtual HRESULT STDMETHODCALLTYPE LoadComputePipeline(LPCWSTR pName, const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState) = 0;
  virtual SIZE_T STDMETHODCALLTYPE GetSerializedSize() = 0;
  virtual HRESULT STDMETHODCALLTYPE Serialize(void* pData, SIZE_T DataSizeInBytes) = 0;
};
#endif

namespace ignis {

using Microsoft::WRL::ComPtr;

struct D3D12BackendDesc {
  std::string app_name = "Ignis";
  bool validation = false;                                       // D3D12 debug layer (needs "Graphics Tools" on Windows)
  void* hwnd = nullptr;                                          // windowed mode if set
  std::function<void(uint32_t& w, uint32_t& h)> drawable_size;   // windowed: current client size in pixels
  uint32_t width = 1280;                                         // headless target / initial size
  uint32_t height = 720;
  bool prefer_warp = false;                                      // force the WARP software rasterizer
  // Pipeline-state library persisted across runs (ID3D12PipelineLibrary): loaded at startup, saved at shutdown.
  // The runtime itself rejects blobs from another driver/adapter, in which case an empty library is used.
  std::string pipeline_cache_path;
  PresentMode present_mode = PresentMode::VSync;                 // windowed only
};

struct D3D12ImageRef {
  ID3D12Resource* resource = nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE rtv{};  // valid for ColorTarget images
  D3D12_CPU_DESCRIPTOR_HANDLE dsv{};  // valid for DepthTarget images
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct D3D12BufferRef {
  ID3D12Resource* resource = nullptr;
  uint64_t size = 0;
};

struct D3D12HostBuffer {  // persistently mapped READBACK buffer
  ID3D12Resource* resource = nullptr;
  void* ptr = nullptr;
  uint64_t size = 0;
};

// A 8-descriptor table matching the backend's universal root signature:
//   slots 0..3 = SRVs  (t0..t3): slot 0 is a Texture2D, slots 1..3 are raw (ByteAddressBuffer) buffers
//   slots 4..7 = UAVs  (u0..u3): raw (RWByteAddressBuffer) buffers
//   root param 1 = 4 x 32-bit constants (b0), static sampler s0 = linear clamp.
struct BindTable {
  D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
  D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
};

class D3D12Backend final : public IRenderBackend {
public:
  static constexpr uint32_t kFramesInFlight = 2;
  static constexpr DXGI_FORMAT kBackbufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;  // RTV format

  // Returns nullptr and fills *error when no D3D12 device is available.
  static std::unique_ptr<D3D12Backend> create(const D3D12BackendDesc& desc, std::string* error = nullptr);
  ~D3D12Backend() override;

  // ---- per-frame driver (same contract as VulkanBackend) -----------------------------------------------------------
  bool acquire();
  // VSync / Fast / Off (render/backend.h), from the next Present. present_mode() is the mode in use (Off is Fast where the system does not allow tearing).
  void set_present_mode(PresentMode m);
  PresentMode present_mode() const;
  void bind_backbuffer(ResourceHandle h);
  // Binds an externally owned image (e.g. a history buffer) to an imported graph resource; call every frame before execute().
  // Its resource state is tracked by the backend (starts as COMMON).
  void bind_image(ResourceHandle h, const D3D12ImageRef& img) { imports_[h.id] = img; }
  // Drops the tracked state of an externally owned resource that is about to be released (the address may be reused).
  void forget_resource(ID3D12Resource* r) { state_.erase(r); }

  // ---- IRenderBackend --------------------------------------------------------------------------------------------------
  const char* name() const override { return "d3d12"; }
  void realize(const RenderGraph& g, const CompiledGraph& plan) override;
  void begin_frame(uint64_t heap) override;
  void transition(uint32_t resource, Usage from, Usage to) override;
  void begin_pass(const PassInfo& pass) override;
  void end_pass() override;
  void end_frame() override;
  BackendStats stats() const override { return stats_; }

  // ---- access for pass implementations ---------------------------------------------------------------------------------
  ID3D12Device* device() const { return device_.Get(); }
  ID3D12CommandQueue* graphics_queue() const { return queue_[0].Get(); }
  // Command list of the queue the current pass runs on. Pending barriers are flushed into it first.
  ID3D12GraphicsCommandList* cmd();
  ID3D12RootSignature* root_signature() const { return root_sig_.Get(); }
  D3D12ImageRef image(ResourceHandle h) const;
  D3D12BufferRef buffer(ResourceHandle h) const;

  // ---- imported buffers --------------------------------------------------------------------------------------------
  // Persistent DEFAULT-heap buffer (UAV-capable, starts in COMMON), freed with the backend. Its state is tracked
  // on the CPU across frames, so a graph's declared initial/final usages just have to be consistent.
  D3D12BufferRef create_device_buffer(uint64_t size);
  // Frees a buffer from create_device_buffer now. Waits for the GPU to go idle, so call it at load/unload points, not
  // per frame. The buffer must not be bound to a graph or registered in the bindless table (remove that slot first).
  void destroy_device_buffer(D3D12BufferRef b);
  // Like destroy_device_buffer without the stall: freed once the frames in flight that may still read it have retired. For content replaced while rendering.
  void retire_device_buffer(D3D12BufferRef b);
  // Keeps any resource alive until the frames in flight that may still use it have retired, then releases it.
  void retire_resource(ComPtr<ID3D12Resource> r) { if (r) retired_bufs_.push_back({std::move(r), uint64_t(stats_.frames) + kFramesInFlight}); }
  // Bind a buffer to a graph import (RenderGraph::import_buffer) for the frame about to execute.
  void bind_buffer(ResourceHandle h, D3D12BufferRef b) { imported_buffers_[h.id] = b; }

  // ---- pipeline cache ----------------------------------------------------------------------------------------------
  // Create PSOs through these so they are looked up in / stored to the pipeline library. `name` must be unique
  // per pipeline. Without library support (older runtimes, Wine/vkd3d) they simply create the PSO.
  // The renderers' shaders (built-in DXIL, or compiled from sources for hot reload: docs/SHADERS.md)
  ShaderLibrary& shaders() { return shaders_; }
  // While set, PSOs are created without the pipeline library (its entries are keyed by name: rebuilt shaders would not match them).
  void set_bypass_pipeline_library(bool on) { bypass_library_ = on; }
  ComPtr<ID3D12PipelineState> create_graphics_pso(const wchar_t* name, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d);
  ComPtr<ID3D12PipelineState> create_compute_pso(const wchar_t* name, const D3D12_COMPUTE_PIPELINE_STATE_DESC& d);
  bool pipeline_cache_supported() const { return library_ != nullptr; }
  size_t pipeline_cache_loaded_bytes() const { return library_loaded_bytes_; }  // bytes accepted from disk (0 = none/rejected)
  size_t pipeline_cache_size() const { return library_ ? library_->GetSerializedSize() : 0; }
  uint32_t pipeline_cache_hits() const { return pso_hits_; }  // PSOs served from the library instead of compiled
  bool save_pipeline_cache(const std::string& path) const;

  // ---- bindless ----------------------------------------------------------------------------------------------------
  // A persistent shader-visible heap with two unbounded tables: textures (SRV, HLSL `Texture2D t[] : register(t0, space0)`)
  // and raw buffers (UAV, `RWByteAddressBuffer b[] : register(u0, space1)`), plus up to 32 root constants (b0) and the
  // static samplers s0 (linear clamp), s1 (linear repeat), s2 (linear mirror). The root signature allows an input layout. Needs resource binding tier 3. Buffers are UAV views, so a pass that touches a
  // bindless buffer must declare it with Usage::StorageWrite (UNORDERED_ACCESS state), even if it only reads.
  // Slot reuse after remove_*() is deferred until frames in flight have retired.
  bool bindless_supported() const { return bindless_supported_; }
  uint32_t bindless_add_image(ID3D12Resource* tex, DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN);  // UNKNOWN = resource format
  uint32_t bindless_add_buffer(ID3D12Resource* buf, uint64_t size_bytes);
  void bindless_remove_image(uint32_t slot);
  void bindless_remove_buffer(uint32_t slot);
  ID3D12RootSignature* bindless_root_signature();
  void bind_bindless_compute(const uint32_t* constants, uint32_t count);  // heap + root signature + tables + constants
  void bind_bindless_graphics(const uint32_t* constants, uint32_t count);
  static constexpr uint32_t kBindlessImages = 4096, kBindlessBuffers = 4096;
  static constexpr uint32_t kBindlessMaxConstants = 32;  // root constants (b0), 128 bytes

  D3D12ImageRef backbuffer() const { return backbuffer_; }
  uint32_t width() const { return backbuffer_.width; }
  uint32_t height() const { return backbuffer_.height; }
  bool headless() const { return !swapchain_; }
  const char* adapter_name() const { return adapter_name_.c_str(); }
  bool validation_active() const { return validation_active_; }
  uint32_t validation_messages();

  BindTable new_bind_table();  // null-initialised
  void set_srv(const BindTable& t, uint32_t slot, const D3D12ImageRef& img);
  void set_srv(const BindTable& t, uint32_t slot, const D3D12BufferRef& buf);
  void set_uav(const BindTable& t, uint32_t slot, const D3D12BufferRef& buf);
  void bind_graphics(const BindTable& t);  // sets root signature + descriptor table on the current list
  void bind_compute(const BindTable& t);

  // Compile HLSL at runtime (d3dcompiler_47). Throws std::runtime_error with the compiler log on failure.
  static ComPtr<ID3DBlob> compile_hlsl(const char* source, const char* entry, const char* target);
  // a precompiled shader (DXIL built from shaders/*.hlsl, docs/SHADERS.md) as a blob
  static ComPtr<ID3DBlob> shader_blob(const void* code, size_t size);
  static ComPtr<ID3DBlob> shader_blob(const ShaderCode& c) { return shader_blob(c.data, c.size); }

  // Records into a temporary DIRECT command list, submits it and waits for the GPU to go idle. For load-time uploads
  // (staging copies), never per frame. The caller owns resource states: leave copied-to resources in their final state.
  // Records and executes on the graphics queue WITHOUT waiting: later submissions (the frames) are ordered after it, so it only has to end with the transitions it needs.
  // `keep` (staging resources ...) stays alive until the GPU has passed it; it is released from the next frames' start, in wait_idle() or at shutdown.
  void submit_async(const std::function<void(ID3D12GraphicsCommandList*)>& record, std::vector<ComPtr<ID3D12Resource>> keep = {});
  void submit_and_wait(const std::function<void(ID3D12GraphicsCommandList*)>& record);

  D3D12HostBuffer create_host_buffer(uint64_t size);  // READBACK heap; copy into it, then wait_idle() and read ptr
  void wait_idle();

  // ---- headless readback -----------------------------------------------------------------------------------------------
  void request_readback() { readback_requested_ = true; }
  bool read_back(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);  // sRGB-encoded RGBA8

private:
  ShaderLibrary shaders_{ShaderTarget::Dxil, builtin_shaders_dxil()};
  bool bypass_library_ = false;
  struct CmdSlot {
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
  };
  struct QueueFrame {
    std::vector<CmdSlot> slots;
    uint32_t used = 0;
  };
  struct Batch {
    uint32_t queue = 0;  // 0 = direct/graphics, 1 = compute
    ID3D12GraphicsCommandList* list = nullptr;
    uint64_t wait_value = 0;    // value of the *other* queue's fence to wait for (0 = none)
    uint64_t signal_value = 0;  // value to signal on this queue's own fence (0 = none)
  };
  struct Res {
    ComPtr<ID3D12Resource> res;
    D3D12ImageRef image;  // valid if is_image
    uint64_t size = 0;
    bool is_image = false, is_buffer = false, aliased = false;
    bool rt_or_ds = false;
  };

  D3D12Backend() = default;
  void init(const D3D12BackendDesc& desc);
  void create_swapchain_targets();
  void release_swapchain_targets();
  void destroy_transients();
  void bindless_init();
  void bindless_retire();
  void bindless_set_heap_and_tables(bool compute, const uint32_t* constants, uint32_t count);
  ID3D12GraphicsCommandList* open_batch(uint32_t q);
  void close_batch(uint32_t q, bool signal, uint64_t* value = nullptr);
  void begin_pass_batch();
  void flush_barriers();
  void emit_barriers(ID3D12GraphicsCommandList* list, std::vector<D3D12_RESOURCE_BARRIER>& v);
  void wait_fence(ID3D12Fence* f, uint64_t value);
  D3D12_CPU_DESCRIPTOR_HANDLE alloc_rtv();
  D3D12_CPU_DESCRIPTOR_HANDLE alloc_dsv();
  D3D12_CPU_DESCRIPTOR_HANDLE alloc_cbv_srv_uav(D3D12_GPU_DESCRIPTOR_HANDLE* gpu);

  ComPtr<IDXGIFactory4> factory_;
  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_[2];
  ComPtr<ID3D12Fence> fence_[2];
  uint64_t fence_value_[2] = {0, 0};
  HANDLE event_ = nullptr;
  ComPtr<IDXGISwapChain3> swapchain_;
  std::vector<ComPtr<ID3D12Resource>> sc_buffers_;
  std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> sc_rtvs_;
  std::function<void(uint32_t&, uint32_t&)> drawable_size_;
  uint32_t req_w_ = 0, req_h_ = 0;
  std::string adapter_name_;
  bool validation_active_ = false;
  ComPtr<ID3D12InfoQueue> info_queue_;
  D3D12_RESOURCE_HEAP_TIER heap_tier_ = D3D12_RESOURCE_HEAP_TIER_1;

  // headless target
  ComPtr<ID3D12Resource> headless_res_;
  D3D12ImageRef headless_{};
  ComPtr<ID3D12Resource> readback_buf_;
  void* readback_ptr_ = nullptr;
  bool readback_requested_ = false;
  bool have_submitted_ = false;

  ComPtr<ID3D12RootSignature> root_sig_;
  ComPtr<ID3D12DescriptorHeap> rtv_heap_, dsv_heap_;
  ComPtr<ID3D12DescriptorHeap> srv_heap_[kFramesInFlight];
  uint32_t rtv_next_ = 0, dsv_next_ = 0, srv_next_ = 0;
  uint32_t rtv_inc_ = 0, dsv_inc_ = 0, srv_inc_ = 0;
  static constexpr uint32_t kRtvCapacity = 256, kDsvCapacity = 32, kSrvCapacity = 4096;
  uint32_t persistent_rtv_end_ = 0;  // rtv slots below this are swapchain/headless/transient; reset target for new realize

  QueueFrame qf_[kFramesInFlight][2];
  uint64_t frame_done_[kFramesInFlight] = {0, 0};
  uint32_t frame_ = 0;
  D3D12ImageRef backbuffer_{};
  bool acquired_ = false;
  bool needs_resize_ = false;
  bool tearing_ = false;                                // DXGI_FEATURE_PRESENT_ALLOW_TEARING: the swapchain was made with ALLOW_TEARING
  PresentMode present_mode_ = PresentMode::VSync;

  uint64_t realized_sig_ = 0;
  bool realized_ = false;
  std::vector<Res> res_;                                   // by graph resource id
  std::vector<ComPtr<ID3D12Heap>> heaps_;
  std::unordered_map<uint32_t, D3D12ImageRef> imports_;
  std::unordered_map<uint32_t, D3D12BufferRef> imported_buffers_;
  struct RetiredBuffer { ComPtr<ID3D12Resource> resource; uint64_t retire_frame; };
  std::vector<RetiredBuffer> retired_bufs_;
  struct AsyncSubmit { uint64_t fence_value; ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList> list; std::vector<ComPtr<ID3D12Resource>> keep; };
  std::vector<AsyncSubmit> async_;
  void reclaim_async();
  std::vector<ComPtr<ID3D12Resource>> device_bufs_;
  // pipeline library
  std::vector<char> library_blob_;  // must outlive library_ (declared first => destroyed after it)
  ComPtr<ID3D12PipelineLibrary> library_;
  size_t library_loaded_bytes_ = 0;
  uint32_t pso_hits_ = 0;
  std::string pipeline_cache_path_;
  // bindless
  bool bindless_supported_ = false;
  ComPtr<ID3D12RootSignature> bindless_root_;
  ComPtr<ID3D12DescriptorHeap> bindless_heap_;
  uint32_t bindless_img_next_ = 0, bindless_buf_next_ = 0;
  std::vector<uint32_t> bindless_img_free_, bindless_buf_free_;
  struct PendingFree { bool image; uint32_t slot; uint32_t retire_frame; };
  std::vector<PendingFree> bindless_pending_;
  std::unordered_map<ID3D12Resource*, D3D12_RESOURCE_STATES> state_;  // tracked state of every resource we touch

  // recording state
  std::vector<Batch> batches_;
  int open_[2] = {-1, -1};
  uint64_t waited_[2] = {0, 0};          // highest value of the *other* queue's fence already waited on
  std::unordered_map<uint32_t, std::pair<uint32_t, uint64_t>> pass_signal_;  // pass -> (queue, value)
  std::vector<uint32_t> cur_wait_on_;
  bool cur_signals_ = false;
  uint32_t cur_pass_ = 0;
  bool pass_started_ = true;  // false only between begin_pass() and the pass's first recorded command
  uint32_t val_count_ = 0;
  uint32_t cur_queue_ = 0;
  bool compute_used_ = false;
  std::vector<D3D12_RESOURCE_BARRIER> pending_;
  std::vector<ID3D12Resource*> pending_discard_;
  std::vector<D3D12HostBuffer> host_buffers_;
  std::vector<ComPtr<ID3D12Resource>> host_owned_;
  BackendStats stats_;
};

}  // namespace ignis
