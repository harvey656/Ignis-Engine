// Vulkan 1.3 render backend: dynamic rendering + synchronization2, VMA memory,
// transient-image aliasing driven by the render graph, optional swapchain
// (windowed) or offscreen target with CPU readback (headless / CI).
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/backend.h"
#include "render/render_graph.h"
#include "render/shader_library.h"
#include "vk_context.h"
#include "vk_swapchain.h"

namespace ignis {

struct VulkanBackendDesc {
  std::string app_name = "Ignis";
  bool validation = false;
  // Windowed mode: provide all three.
  std::vector<std::string> instance_extensions;
  std::function<VkSurfaceKHR(VkInstance)> create_surface;
  std::function<void(uint32_t& w, uint32_t& h)> drawable_size;  // current pixel size of the window
  // Headless mode (no create_surface): offscreen target of this size.
  uint32_t width = 1280;
  uint32_t height = 720;
  // Pipeline cache persisted across runs: loaded at startup (ignored if missing, corrupt or from another
  // driver/device) and written back at shutdown. Empty = in-memory cache only.
  std::string pipeline_cache_path;
  PresentMode present_mode = PresentMode::VSync;   // windowed only
};

struct ImageRef {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct BufferRef {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceSize size = 0;
};

// Persistently mapped host-visible buffer owned by the backend (readback / upload staging).
struct HostBuffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  void* ptr = nullptr;
  VkDeviceSize size = 0;
};

class VulkanBackend final : public IRenderBackend {
public:
  static constexpr uint32_t kFramesInFlight = 2;

  // Returns nullptr and fills *error if no usable Vulkan 1.3 device exists.
  static std::unique_ptr<VulkanBackend> create(const VulkanBackendDesc& desc, std::string* error = nullptr);
  ~VulkanBackend() override;

  // ---- per-frame driver ------------------------------------------------------
  // Waits for the frame slot, acquires the backbuffer. Returns false when the frame
  // must be skipped (minimized window, swapchain recreated). Call before building the graph.
  bool acquire();
  // VSync / Fast / Off (render/backend.h); a change rebuilds the swapchain at the next acquire(). present_mode() is the mode in use (the driver may lack one).
  void set_present_mode(PresentMode m);
  PresentMode present_mode() const;
  // Bind the acquired backbuffer to a graph import (call after acquire(), before graph.execute()).
  void bind_backbuffer(ResourceHandle h);
  // Binds an externally owned image (e.g. a history buffer) to an imported graph resource; call every frame before execute().
  // The image must be in the layout of the import's declared `initial` usage (or Undefined).
  void bind_image(ResourceHandle h, const ImageRef& img) { imports_[h.id] = img; }

  // ---- IRenderBackend ----------------------------------------------------------
  const char* name() const override { return "vulkan"; }
  void realize(const RenderGraph& g, const CompiledGraph& plan) override;
  void begin_frame(uint64_t heap) override;
  void transition(uint32_t resource, Usage from, Usage to) override;
  void begin_pass(const PassInfo& pass) override;
  void end_pass() override;
  void end_frame() override;
  BackendStats stats() const override { return stats_; }

  // ---- access for pass implementations ------------------------------------------
  vk::Context& context() { return *ctx_; }
  VkDevice device() const { return ctx_->device; }
  // Command buffer of the queue the current pass runs on (graphics or async compute). Pending barriers
  // for the pass are flushed into it first, so always record through this accessor.
  VkCommandBuffer cmd();
  vk::ComputeMode compute_mode() const { return ctx_->compute_mode; }
  VkQueue queue(QueueType q) const { return q == QueueType::Graphics ? ctx_->queue : ctx_->compute_queue; }
  BufferRef buffer(ResourceHandle h) const;

  // ---- imported buffers --------------------------------------------------------------
  // Persistent device-local buffer owned by the backend (freed at shutdown). TRANSFER_SRC/DST are always added.
  BufferRef create_device_buffer(VkDeviceSize size, VkBufferUsageFlags usage);
  // Frees a buffer from create_device_buffer now. Waits for the GPU to go idle, so call it at load/unload points, not
  // per frame. The buffer must not be bound to a graph or registered in the bindless table (remove that slot first).
  void destroy_device_buffer(BufferRef b);
  // Like destroy_device_buffer without the stall: the buffer is freed once the frames in flight that may still read it have retired (same rule as
  // bindless_remove_buffer). Use it when content is replaced while rendering (streaming); the caller must not touch the buffer afterwards.
  void retire_device_buffer(BufferRef b);
  // Runs `fn` once the frames in flight that may still use what it frees have retired (or at shutdown). For images, views and other objects the backend does not own.
  // Records `record` into a one-time command buffer and submits it on the graphics queue WITHOUT waiting: later submissions on the queue (the frames) are ordered after it, so
  // it only has to end with the barriers that make its writes visible. `cleanup` (staging buffers ...) runs once the GPU has finished it, from the next frames' start (or at shutdown).
  void submit_async(const std::function<void(VkCommandBuffer)>& record, std::function<void()> cleanup);
  size_t pending_uploads() const { return async_.size(); }
  void retire_later(std::function<void()> fn) { retired_fns_.push_back({std::move(fn), uint64_t(stats_.frames) + kFramesInFlight}); }
  // Bind a buffer to a graph import (RenderGraph::import_buffer) for the frame about to execute. Like
  // bind_backbuffer, call it every frame after acquire(); the buffer must be in the graph's declared `initial` state.
  void bind_buffer(ResourceHandle h, BufferRef b) { imported_buffers_[h.id] = b; }

  // ---- pipeline cache ----------------------------------------------------------------
  // Pass to vkCreate*Pipelines. Always valid.
  VkPipelineCache pipeline_cache() const { return pipeline_cache_; }
  // Size in bytes of the on-disk cache accepted at startup (0 = none / rejected).
  size_t pipeline_cache_loaded_bytes() const { return pipeline_cache_loaded_bytes_; }
  // Current serialized cache size.
  size_t pipeline_cache_size() const;
  // Writes the cache to `path` (atomically); also done at shutdown for desc.pipeline_cache_path.
  bool save_pipeline_cache(const std::string& path) const;

  // ---- bindless ------------------------------------------------------------------------
  // One global descriptor set (set layout + set) with an update-after-bind array of combined image samplers
  // (binding 0) and storage buffers (binding 1); shaders index it with an integer from add_*(). Requires
  // descriptor indexing (bindless_supported()). Slots are stable; remove_*() releases a slot only after the
  // frames in flight that may still read it have retired. Resources must outlive their use, and images must be in
  // SHADER_READ_ONLY_OPTIMAL when read (declare the read in the render graph so it is).
  bool bindless_supported() const { return ctx_->bindless_supported; }
  uint32_t bindless_add_image(VkImageView view, VkSampler sampler = VK_NULL_HANDLE /* default: linear clamp */);
  uint32_t bindless_add_buffer(VkBuffer buffer, VkDeviceSize range = VK_WHOLE_SIZE);
  void bindless_remove_image(uint32_t slot);
  void bindless_remove_buffer(uint32_t slot);
  VkDescriptorSetLayout bindless_layout();
  VkDescriptorSet bindless_set();
  uint32_t bindless_image_capacity() const { return bindless_img_cap_; }
  uint32_t bindless_buffer_capacity() const { return bindless_buf_cap_; }
  HostBuffer create_host_buffer(VkDeviceSize size);
  void wait_idle() { vkDeviceWaitIdle(ctx_->device); ++stats_.gpu_waits; }
  ImageRef image(ResourceHandle h) const;
  ImageRef backbuffer() const { return backbuffer_; }
  // Color format of the presentable target; valid right after create() (before the first acquire()).
  VkFormat backbuffer_format_hint() const { return swapchain_ ? swapchain_->format() : headless_.format; }
  uint32_t width() const { return backbuffer_.width; }
  uint32_t height() const { return backbuffer_.height; }
  bool headless() const { return !swapchain_; }
  VkSampler linear_sampler() const { return sampler_; }
  // Descriptor set valid for the current frame only.
  VkDescriptorSet alloc_frame_set(VkDescriptorSetLayout layout);
  // Run `fn` at backend shutdown (pipelines, layouts, shader modules...).
  void defer_destroy(std::function<void(VkDevice)> fn) { deferred_.push_back(std::move(fn)); }
  VkShaderModule create_shader_module(const uint32_t* words, size_t byte_count);
  VkShaderModule create_shader_module(const ShaderCode& c) { return create_shader_module(static_cast<const uint32_t*>(c.data), c.size); }
  // The renderers' shaders (built-in SPIR-V, or compiled from sources for hot reload: docs/SHADERS.md)
  ShaderLibrary& shaders() { return shaders_; }

  // ---- headless readback ------------------------------------------------------------
  void request_readback() { readback_requested_ = true; }
  // RGBA8 bytes of the last submitted frame (sRGB-encoded). Waits for the GPU.
  bool read_back(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);

  uint32_t validation_messages() const { return ctx_->validation_messages(); }
  const char* device_name() const { return ctx_->props.deviceName; }
  bool validation_active() const { return ctx_->validation_active; }

private:
  ShaderLibrary shaders_{ShaderTarget::Spirv, builtin_shaders_spirv()};
  // Per-frame, per-logical-queue command storage. Each batch (submission) takes one command buffer.
  struct QueueFrame {
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> bufs;
    uint32_t used = 0;
  };
  // One queue submission: its commands, the timeline values it waits for / signals.
  struct Batch {
    uint32_t queue = 0;  // 0 = graphics, 1 = async compute
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<VkSemaphoreSubmitInfo> waits;
    std::vector<VkSemaphoreSubmitInfo> signals;
  };
  struct Frame {
    QueueFrame q[2];
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore image_available = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
  };
  struct TransientImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    ImageDesc desc;
  };
  struct TransientBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
  };
  VulkanBackend() = default;
  void init(const VulkanBackendDesc& desc);
  void shutdown();
  void destroy_transients();
  void flush_barriers();
  VkCommandBuffer open_batch(uint32_t q);
  void close_batch(uint32_t q, bool signal, uint64_t* signal_value = nullptr);
  void add_wait(uint32_t q, uint64_t value);
  void recreate_swapchain(uint32_t w, uint32_t h);
  void bindless_init();
  void bindless_retire();
  uint32_t bindless_alloc(std::vector<uint32_t>& free_list, uint32_t& next, uint32_t cap, const char* what);

  std::unique_ptr<vk::Context> ctx_;
  std::unique_ptr<vk::Swapchain> swapchain_;
  std::function<void(uint32_t&, uint32_t&)> drawable_size_;

  // headless target
  ImageRef headless_{};
  VmaAllocation headless_alloc_ = nullptr;
  VkBuffer readback_buf_ = VK_NULL_HANDLE;
  VmaAllocation readback_alloc_ = nullptr;
  void* readback_ptr_ = nullptr;
  bool readback_requested_ = false;
  uint32_t last_submitted_frame_ = 0;
  bool have_submitted_ = false;

  Frame frames_[kFramesInFlight];
  uint32_t frame_ = 0;
  uint32_t image_index_ = 0;
  ImageRef backbuffer_{};
  bool acquired_ = false;
  bool needs_recreate_ = false;
  uint32_t req_w_ = 0, req_h_ = 0;

  uint64_t realized_sig_ = 0;
  bool realized_ = false;
  std::vector<TransientImage> transient_;  // by graph resource id
  std::vector<TransientBuffer> transient_buffers_;
  std::vector<uint8_t> res_last_queue_;     // by resource id: queue of the last transition (0/1), 0xFF = none
  std::vector<VmaAllocation> slot_allocs_;
  std::unordered_map<uint32_t, ImageRef> imports_;
  std::unordered_map<uint32_t, BufferRef> imported_buffers_;
  std::vector<uint8_t> res_is_buffer_;      // by resource id, from the realized graph
  struct RetiredBuffer { VkBuffer buffer; VmaAllocation alloc; uint64_t retire_frame; };
  std::vector<RetiredBuffer> retired_buffers_;
  struct RetiredFn { std::function<void()> fn; uint64_t retire_frame; };
  std::vector<RetiredFn> retired_fns_;
  struct AsyncSubmit { VkFence fence; VkCommandPool pool; std::function<void()> cleanup; };
  std::vector<AsyncSubmit> async_;
  void reclaim_async(bool wait);
  std::vector<VkBuffer> device_buffers_;
  std::vector<VmaAllocation> device_allocs_;
  VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
  size_t pipeline_cache_loaded_bytes_ = 0;
  std::string pipeline_cache_path_;
  // bindless
  VkDescriptorSetLayout bindless_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool bindless_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet bindless_set_ = VK_NULL_HANDLE;
  uint32_t bindless_img_cap_ = 0, bindless_buf_cap_ = 0;
  uint32_t bindless_img_next_ = 0, bindless_buf_next_ = 0;
  std::vector<uint32_t> bindless_img_free_, bindless_buf_free_;
  struct PendingFree { bool image; uint32_t slot; uint32_t retire_frame; };
  std::vector<PendingFree> bindless_pending_;

  std::vector<VkImageMemoryBarrier2> pending_;
  std::vector<VkBufferMemoryBarrier2> pending_buf_;

  // timeline semaphore ordering work between the two logical queues
  VkSemaphore timeline_ = VK_NULL_HANDLE;
  uint64_t timeline_value_ = 0;
  std::vector<Batch> batches_;                 // this frame, in creation (= submission) order
  int open_[2] = {-1, -1};                     // index into batches_ of the open batch per queue
  bool first_gfx_batch_ = true;
  uint64_t waited_[2] = {0, 0};                // highest timeline value already waited on, per queue
  std::unordered_map<uint32_t, uint64_t> pass_signal_;  // pass index -> timeline value
  uint32_t cur_queue_ = 0;
  bool cur_signals_ = false;
  uint32_t cur_pass_ = 0;
  bool compute_used_ = false;
  std::vector<HostBuffer> host_buffers_;
  std::vector<VmaAllocation> host_allocs_;
  VkSampler sampler_ = VK_NULL_HANDLE;
  std::vector<std::function<void(VkDevice)>> deferred_;
  BackendStats stats_;
};

}  // namespace ignis
