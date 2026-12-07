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
};

struct ImageRef {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  uint32_t width = 0;
  uint32_t height = 0;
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
  // Bind the acquired backbuffer to a graph import (call after acquire(), before graph.execute()).
  void bind_backbuffer(ResourceHandle h);

  // ---- IRenderBackend ----------------------------------------------------------
  const char* name() const override { return "vulkan"; }
  void realize(const RenderGraph& g, const CompiledGraph& plan) override;
  void begin_frame(uint64_t heap) override;
  void transition(uint32_t resource, Usage from, Usage to) override;
  void begin_pass(const std::string& name, bool async_compute) override;
  void end_pass() override;
  void end_frame() override;
  BackendStats stats() const override { return stats_; }

  // ---- access for pass implementations ------------------------------------------
  vk::Context& context() { return *ctx_; }
  VkDevice device() const { return ctx_->device; }
  VkCommandBuffer cmd() const { return frames_[frame_].cmd; }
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

  // ---- headless readback ------------------------------------------------------------
  void request_readback() { readback_requested_ = true; }
  // RGBA8 bytes of the last submitted frame (sRGB-encoded). Waits for the GPU.
  bool read_back(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);

  uint32_t validation_messages() const { return ctx_->validation_messages(); }
  const char* device_name() const { return ctx_->props.deviceName; }
  bool validation_active() const { return ctx_->validation_active; }

private:
  struct Frame {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore image_available = VK_NULL_HANDLE;
    VkDescriptorPool dpool = VK_NULL_HANDLE;
  };
  struct TransientImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    ImageDesc desc;
  };
  VulkanBackend() = default;
  void init(const VulkanBackendDesc& desc);
  void shutdown();
  void destroy_transients();
  void flush_barriers();
  void recreate_swapchain(uint32_t w, uint32_t h);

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
  std::vector<VmaAllocation> slot_allocs_;
  std::unordered_map<uint32_t, ImageRef> imports_;

  std::vector<VkImageMemoryBarrier2> pending_;
  VkSampler sampler_ = VK_NULL_HANDLE;
  std::vector<std::function<void(VkDevice)>> deferred_;
  BackendStats stats_;
};

}  // namespace ignis
