#pragma once
#include <vector>

#include "vk_context.h"
#include "render/backend.h"

namespace ignis::vk {

class Swapchain {
public:
  Swapchain(Context& ctx, uint32_t width, uint32_t height, PresentMode mode = PresentMode::VSync);
  ~Swapchain();
  Swapchain(const Swapchain&) = delete;
  Swapchain& operator=(const Swapchain&) = delete;

  // Caller must have idled the device. Returns false if the surface is currently zero-sized (minimized).
  bool recreate(uint32_t width, uint32_t height);
  bool valid() const { return handle_ != VK_NULL_HANDLE; }

  VkResult acquire(VkSemaphore signal, uint32_t& index);
  VkResult present(uint32_t index, VkSemaphore wait);

  // The mode asked for takes effect at the next recreate(); active() is what the driver gave (see PresentMode for the fallbacks).
  void set_mode(PresentMode m) { wanted_ = m; }
  PresentMode wanted() const { return wanted_; }
  PresentMode active() const { return active_; }
  VkFormat format() const { return format_; }
  VkExtent2D extent() const { return extent_; }
  VkImage image(uint32_t i) const { return images_[i]; }
  VkImageView view(uint32_t i) const { return views_[i]; }
  VkSemaphore render_done(uint32_t i) const { return render_done_[i]; }

private:
  bool build(uint32_t w, uint32_t h);
  void destroy_images();

  Context& ctx_;
  VkSwapchainKHR handle_ = VK_NULL_HANDLE;
  VkFormat format_ = VK_FORMAT_UNDEFINED;
  VkColorSpaceKHR color_space_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  VkExtent2D extent_{};
  PresentMode wanted_ = PresentMode::VSync, active_ = PresentMode::VSync;
  std::vector<VkImage> images_;
  std::vector<VkImageView> views_;
  std::vector<VkSemaphore> render_done_;
};

}  // namespace ignis::vk
