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
  void bind_backbuffer(ResourceHandle h);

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
  // Command list of the queue the current pass runs on. Pending barriers are flushed into it first.
  ID3D12GraphicsCommandList* cmd();
  ID3D12RootSignature* root_signature() const { return root_sig_.Get(); }
  D3D12ImageRef image(ResourceHandle h) const;
  D3D12BufferRef buffer(ResourceHandle h) const;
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

  D3D12HostBuffer create_host_buffer(uint64_t size);  // READBACK heap; copy into it, then wait_idle() and read ptr
  void wait_idle();

  // ---- headless readback -----------------------------------------------------------------------------------------------
  void request_readback() { readback_requested_ = true; }
  bool read_back(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);  // sRGB-encoded RGBA8

private:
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

  uint64_t realized_sig_ = 0;
  bool realized_ = false;
  std::vector<Res> res_;                                   // by graph resource id
  std::vector<ComPtr<ID3D12Heap>> heaps_;
  std::unordered_map<uint32_t, D3D12ImageRef> imports_;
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
