#include "vk_swapchain.h"

#include <algorithm>

namespace ignis::vk {

Swapchain::Swapchain(Context& ctx, uint32_t w, uint32_t h, PresentMode mode) : ctx_(ctx), wanted_(mode) { build(w, h); }

Swapchain::~Swapchain() {
  destroy_images();
  if (handle_) vkDestroySwapchainKHR(ctx_.device, handle_, nullptr);
}

void Swapchain::destroy_images() {
  for (auto v : views_) vkDestroyImageView(ctx_.device, v, nullptr);
  for (auto s : render_done_) vkDestroySemaphore(ctx_.device, s, nullptr);
  views_.clear();
  render_done_.clear();
  images_.clear();
}

bool Swapchain::recreate(uint32_t w, uint32_t h) { return build(w, h); }

bool Swapchain::build(uint32_t w, uint32_t h) {
  VkSurfaceCapabilitiesKHR caps;
  IGNIS_VK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.phys, ctx_.surface, &caps));

  VkExtent2D ext = caps.currentExtent;
  if (ext.width == UINT32_MAX) {
    ext.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
    ext.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
  }
  if (ext.width == 0 || ext.height == 0) {  // minimized
    destroy_images();
    if (handle_) { vkDestroySwapchainKHR(ctx_.device, handle_, nullptr); handle_ = VK_NULL_HANDLE; }
    return false;
  }

  uint32_t fn = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.phys, ctx_.surface, &fn, nullptr);
  std::vector<VkSurfaceFormatKHR> fmts(fn);
  vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.phys, ctx_.surface, &fn, fmts.data());
  VkSurfaceFormatKHR chosen = fmts.at(0);
  for (auto& f : fmts)  // prefer an sRGB target so shaders write linear
    if ((f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB) &&
        f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
      chosen = f;
      break;
    }
  format_ = chosen.format;
  color_space_ = chosen.colorSpace;

  uint32_t count = caps.minImageCount + 1;
  if (caps.maxImageCount > 0) count = std::min(count, caps.maxImageCount);

  VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!(caps.supportedCompositeAlpha & alpha)) {
    for (auto bit : {VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
                     VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR})
      if (caps.supportedCompositeAlpha & bit) { alpha = bit; break; }
  }

  VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  sci.surface = ctx_.surface;
  sci.minImageCount = count;
  sci.imageFormat = format_;
  sci.imageColorSpace = color_space_;
  sci.imageExtent = ext;
  sci.imageArrayLayers = 1;
  sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  sci.preTransform = caps.currentTransform;
  sci.compositeAlpha = alpha;
  // present mode: FIFO (vsync) is always available; the others where the driver has them (PresentMode)
  uint32_t pn = 0;
  vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.phys, ctx_.surface, &pn, nullptr);
  std::vector<VkPresentModeKHR> pms(pn);
  vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.phys, ctx_.surface, &pn, pms.data());
  auto has = [&](VkPresentModeKHR m) { return std::find(pms.begin(), pms.end(), m) != pms.end(); };
  VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR;
  active_ = PresentMode::VSync;
  if (wanted_ == PresentMode::Off && has(VK_PRESENT_MODE_IMMEDIATE_KHR)) { pm = VK_PRESENT_MODE_IMMEDIATE_KHR; active_ = PresentMode::Off; }
  else if (wanted_ != PresentMode::VSync && has(VK_PRESENT_MODE_MAILBOX_KHR)) { pm = VK_PRESENT_MODE_MAILBOX_KHR; active_ = PresentMode::Fast; }
  if (pm == VK_PRESENT_MODE_MAILBOX_KHR) count = std::max(count, std::min(3u, caps.maxImageCount ? caps.maxImageCount : 3u));   // one to show, one queued, one to draw
  sci.minImageCount = count;
  sci.presentMode = pm;
  sci.clipped = VK_TRUE;
  sci.oldSwapchain = handle_;
  VkSwapchainKHR fresh = VK_NULL_HANDLE;
  IGNIS_VK(vkCreateSwapchainKHR(ctx_.device, &sci, nullptr, &fresh));

  destroy_images();
  if (handle_) vkDestroySwapchainKHR(ctx_.device, handle_, nullptr);
  handle_ = fresh;
  extent_ = ext;

  uint32_t n = 0;
  IGNIS_VK(vkGetSwapchainImagesKHR(ctx_.device, handle_, &n, nullptr));
  images_.resize(n);
  IGNIS_VK(vkGetSwapchainImagesKHR(ctx_.device, handle_, &n, images_.data()));
  for (VkImage img : images_) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format_;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView v;
    IGNIS_VK(vkCreateImageView(ctx_.device, &vi, nullptr, &v));
    views_.push_back(v);
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s;
    IGNIS_VK(vkCreateSemaphore(ctx_.device, &si, nullptr, &s));
    render_done_.push_back(s);
  }
  return true;
}

VkResult Swapchain::acquire(VkSemaphore signal, uint32_t& index) {
  return vkAcquireNextImageKHR(ctx_.device, handle_, UINT64_MAX, signal, VK_NULL_HANDLE, &index);
}

VkResult Swapchain::present(uint32_t index, VkSemaphore wait) {
  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &wait;
  pi.swapchainCount = 1;
  pi.pSwapchains = &handle_;
  pi.pImageIndices = &index;
  return vkQueuePresentKHR(ctx_.queue, &pi);
}

}  // namespace ignis::vk
