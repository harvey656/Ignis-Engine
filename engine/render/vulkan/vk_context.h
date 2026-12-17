// Instance / device / queue / allocator ownership for the Vulkan backend.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "vk_common.h"

namespace ignis::vk {

struct ContextDesc {
  std::string app_name = "Ignis";
  bool validation = false;                       // also enabled by env IGNIS_VALIDATION=1
  std::vector<std::string> instance_extensions;  // e.g. from the window system
  // Create a presentation surface once the instance exists. Empty => headless.
  std::function<VkSurfaceKHR(VkInstance)> create_surface;
};

// How the async-compute queue maps onto hardware.
enum class ComputeMode {
  Dedicated,      // separate compute-only queue family (true async compute; resources shared CONCURRENT)
  SeparateQueue,  // second queue in the graphics family
  Shared          // one queue: compute work is still recorded/submitted separately and ordered by semaphores
};

class Context {
public:
  // Throws std::runtime_error with a readable message on failure.
  static std::unique_ptr<Context> create(const ContextDesc& desc);
  ~Context();
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;

  VkInstance instance = VK_NULL_HANDLE;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  VkQueue compute_queue = VK_NULL_HANDLE;
  uint32_t compute_family = 0;
  ComputeMode compute_mode = ComputeMode::Shared;
  VmaAllocator vma = nullptr;
  VkPhysicalDeviceProperties props{};
  bool validation_active = false;
  // Descriptor indexing (update-after-bind, partially bound, runtime arrays) enabled => bindless tables available.
  bool bindless_supported = false;
  bool bc_supported = false;              // textureCompressionBC enabled: BC1-BC7 textures upload as they are
  bool indirect_count_supported = false;  // multiDrawIndirect + drawIndirectCount enabled: GPU-driven cluster draws (VkSceneRenderer)
  uint32_t bindless_max_images = 0, bindless_max_buffers = 0;  // device update-after-bind limits

  // Number of validation errors/warnings reported so far (tests assert this stays 0).
  uint32_t validation_messages() const { return *validation_count_; }

private:
  Context() = default;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  std::unique_ptr<uint32_t> validation_count_ = std::make_unique<uint32_t>(0);
};

}  // namespace ignis::vk
