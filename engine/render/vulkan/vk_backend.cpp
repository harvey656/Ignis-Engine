#include "vk_backend.h"

#include <algorithm>
#include <cstring>

#include "render/render_graph.h"

namespace ignis {

using vk::check;

namespace {

VkFormat to_vk(Format f) {
  switch (f) {
    case Format::RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case Format::RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    case Format::BGRA8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case Format::BGRA8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case Format::RGBA16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case Format::R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
    case Format::D32_FLOAT: return VK_FORMAT_D32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
  }
}

VkImageAspectFlags aspect_of(Format f) { return f == Format::D32_FLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
bool is_depth_vk(VkFormat f) { return f == VK_FORMAT_D32_SFLOAT; }

struct State {
  VkImageLayout layout;
  VkPipelineStageFlags2 stage;
  VkAccessFlags2 access;
};

State state_of(Usage u, bool headless) {
  switch (u) {
    case Usage::ShaderRead:
      return {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    case Usage::ColorTarget:
      return {VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    case Usage::DepthTarget:
      return {VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    case Usage::StorageRead:
      return {VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
              VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case Usage::StorageWrite:
      return {VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
              VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case Usage::TransferSrc:
      return {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
    case Usage::TransferDst:
      return {VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
    case Usage::Present:
      if (headless)  // offscreen target: "presented" means readable by the readback copy
        return {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
      return {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_NONE, 0};
    default:
      return {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
  }
}

VkImageUsageFlags image_usage_from_mask(uint32_t mask) {
  VkImageUsageFlags f = 0;
  auto has = [&](Usage u) { return (mask & usage_bit(u)) != 0; };
  if (has(Usage::ShaderRead)) f |= VK_IMAGE_USAGE_SAMPLED_BIT;
  if (has(Usage::ColorTarget)) f |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (has(Usage::DepthTarget)) f |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  if (has(Usage::StorageRead) || has(Usage::StorageWrite)) f |= VK_IMAGE_USAGE_STORAGE_BIT;
  if (has(Usage::TransferSrc)) f |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  if (has(Usage::TransferDst)) f |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  return f;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------

std::unique_ptr<VulkanBackend> VulkanBackend::create(const VulkanBackendDesc& desc, std::string* error) {
  std::unique_ptr<VulkanBackend> be(new VulkanBackend());
  try {
    be->init(desc);
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return nullptr;
  }
  return be;
}

void VulkanBackend::init(const VulkanBackendDesc& desc) {
  vk::ContextDesc cd;
  cd.app_name = desc.app_name;
  cd.validation = desc.validation;
  cd.instance_extensions = desc.instance_extensions;
  cd.create_surface = desc.create_surface;
  ctx_ = vk::Context::create(cd);
  VkDevice dev = ctx_->device;

  if (desc.create_surface) {
    drawable_size_ = desc.drawable_size;
    uint32_t w = desc.width, h = desc.height;
    if (drawable_size_) drawable_size_(w, h);
    req_w_ = w;
    req_h_ = h;
    swapchain_ = std::make_unique<vk::Swapchain>(*ctx_, w, h);
  } else {
    // Offscreen target + readback buffer.
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_SRGB;
    ii.extent = {desc.width, desc.height, 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    ac.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    IGNIS_VK(vmaCreateImage(ctx_->vma, &ii, &ac, &headless_.image, &headless_alloc_, nullptr));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = headless_.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    IGNIS_VK(vkCreateImageView(dev, &vi, nullptr, &headless_.view));
    headless_.format = ii.format;
    headless_.width = desc.width;
    headless_.height = desc.height;

    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = uint64_t(desc.width) * desc.height * 4;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo bc{};
    bc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    bc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    IGNIS_VK(vmaCreateBuffer(ctx_->vma, &bi, &bc, &readback_buf_, &readback_alloc_, &info));
    readback_ptr_ = info.pMappedData;
  }

  for (Frame& f : frames_) {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = ctx_->family;
    IGNIS_VK(vkCreateCommandPool(dev, &pi, nullptr, &f.pool));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = f.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    IGNIS_VK(vkAllocateCommandBuffers(dev, &ai, &f.cmd));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    IGNIS_VK(vkCreateFence(dev, &fi, nullptr, &f.fence));
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    IGNIS_VK(vkCreateSemaphore(dev, &si, nullptr, &f.image_available));
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64},
                                    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 64}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 128;
    dp.poolSizeCount = 3;
    dp.pPoolSizes = sizes;
    IGNIS_VK(vkCreateDescriptorPool(dev, &dp, nullptr, &f.dpool));
  }

  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  IGNIS_VK(vkCreateSampler(dev, &sci, nullptr, &sampler_));
}

VulkanBackend::~VulkanBackend() { shutdown(); }

void VulkanBackend::shutdown() {
  if (!ctx_) return;
  VkDevice dev = ctx_->device;
  vkDeviceWaitIdle(dev);
  for (auto it = deferred_.rbegin(); it != deferred_.rend(); ++it) (*it)(dev);
  deferred_.clear();
  destroy_transients();
  if (sampler_) vkDestroySampler(dev, sampler_, nullptr);
  for (Frame& f : frames_) {
    if (f.dpool) vkDestroyDescriptorPool(dev, f.dpool, nullptr);
    if (f.image_available) vkDestroySemaphore(dev, f.image_available, nullptr);
    if (f.fence) vkDestroyFence(dev, f.fence, nullptr);
    if (f.pool) vkDestroyCommandPool(dev, f.pool, nullptr);
  }
  swapchain_.reset();
  if (readback_buf_) vmaDestroyBuffer(ctx_->vma, readback_buf_, readback_alloc_);
  if (headless_.view) vkDestroyImageView(dev, headless_.view, nullptr);
  if (headless_.image) vmaDestroyImage(ctx_->vma, headless_.image, headless_alloc_);
  ctx_.reset();
}

void VulkanBackend::destroy_transients() {
  VkDevice dev = ctx_->device;
  for (auto& t : transient_) {
    if (t.view) vkDestroyImageView(dev, t.view, nullptr);
    if (t.image) vkDestroyImage(dev, t.image, nullptr);
  }
  transient_.clear();
  for (auto a : slot_allocs_) vmaFreeMemory(ctx_->vma, a);
  slot_allocs_.clear();
  realized_ = false;
}

VkShaderModule VulkanBackend::create_shader_module(const uint32_t* words, size_t bytes) {
  VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  si.codeSize = bytes;
  si.pCode = words;
  VkShaderModule m;
  IGNIS_VK(vkCreateShaderModule(ctx_->device, &si, nullptr, &m));
  defer_destroy([m](VkDevice d) { vkDestroyShaderModule(d, m, nullptr); });
  return m;
}

VkDescriptorSet VulkanBackend::alloc_frame_set(VkDescriptorSetLayout layout) {
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = frames_[frame_].dpool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &layout;
  VkDescriptorSet s;
  IGNIS_VK(vkAllocateDescriptorSets(ctx_->device, &ai, &s));
  return s;
}

void VulkanBackend::recreate_swapchain(uint32_t w, uint32_t h) {
  vkDeviceWaitIdle(ctx_->device);
  swapchain_->recreate(w, h);
  needs_recreate_ = false;
}

bool VulkanBackend::acquire() {
  Frame& f = frames_[frame_];
  IGNIS_VK(vkWaitForFences(ctx_->device, 1, &f.fence, VK_TRUE, UINT64_MAX));

  if (swapchain_) {
    uint32_t w = req_w_, h = req_h_;
    if (drawable_size_) drawable_size_(w, h);
    if (w == 0 || h == 0) return false;  // minimized
    if (needs_recreate_ || !swapchain_->valid() || w != req_w_ || h != req_h_) {
      req_w_ = w;
      req_h_ = h;
      recreate_swapchain(w, h);
      if (!swapchain_->valid()) return false;
    }
    VkResult r = swapchain_->acquire(f.image_available, image_index_);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
      recreate_swapchain(req_w_, req_h_);
      return false;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) check(r, "vkAcquireNextImageKHR");
    if (r == VK_SUBOPTIMAL_KHR) needs_recreate_ = true;
    VkExtent2D e = swapchain_->extent();
    backbuffer_ = {swapchain_->image(image_index_), swapchain_->view(image_index_), swapchain_->format(), e.width, e.height};
  } else {
    backbuffer_ = headless_;
  }

  IGNIS_VK(vkResetFences(ctx_->device, 1, &f.fence));
  IGNIS_VK(vkResetCommandPool(ctx_->device, f.pool, 0));
  IGNIS_VK(vkResetDescriptorPool(ctx_->device, f.dpool, 0));
  acquired_ = true;
  return true;
}

void VulkanBackend::bind_backbuffer(ResourceHandle h) { imports_[h.id] = backbuffer_; }

ImageRef VulkanBackend::image(ResourceHandle h) const {
  if (auto it = imports_.find(h.id); it != imports_.end()) return it->second;
  if (h.id < transient_.size() && transient_[h.id].image) {
    const auto& t = transient_[h.id];
    return {t.image, t.view, to_vk(t.desc.format), t.desc.width, t.desc.height};
  }
  throw std::runtime_error("VulkanBackend::image: resource has no GPU image bound");
}

void VulkanBackend::realize(const RenderGraph& g, const CompiledGraph& plan) {
  if (realized_ && plan.signature == realized_sig_) return;
  vkDeviceWaitIdle(ctx_->device);
  destroy_transients();
  VkDevice dev = ctx_->device;
  transient_.assign(g.resource_count(), {});

  for (const AliasSlot& slot : plan.slots) {
    VkMemoryRequirements need{};
    need.memoryTypeBits = ~0u;
    std::vector<uint32_t> made;
    for (uint32_t r : slot.resources) {
      const ResourceInfo& ri = g.resource(r);
      if (!ri.is_image) continue;
      VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
      ii.imageType = VK_IMAGE_TYPE_2D;
      ii.format = to_vk(ri.image.format);
      ii.extent = {ri.image.width, ri.image.height, 1};
      ii.mipLevels = 1;
      ii.arrayLayers = 1;
      ii.samples = VK_SAMPLE_COUNT_1_BIT;
      ii.tiling = VK_IMAGE_TILING_OPTIMAL;
      ii.usage = image_usage_from_mask(plan.resource_usage[r]);
      ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      TransientImage& t = transient_[r];
      IGNIS_VK(vkCreateImage(dev, &ii, nullptr, &t.image));
      t.desc = ri.image;
      VkMemoryRequirements mr;
      vkGetImageMemoryRequirements(dev, t.image, &mr);
      need.size = std::max(need.size, mr.size);
      need.alignment = std::max(need.alignment, mr.alignment);
      need.memoryTypeBits &= mr.memoryTypeBits;
      made.push_back(r);
    }
    if (made.empty()) {
      slot_allocs_.push_back(nullptr);
      continue;
    }
    if (need.memoryTypeBits == 0) throw std::runtime_error("aliased images have no common memory type");
    VmaAllocationCreateInfo ac{};
    // vmaAllocateMemory cannot infer intent from a bare requirement: be explicit.
    ac.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VmaAllocation alloc = nullptr;
    IGNIS_VK(vmaAllocateMemory(ctx_->vma, &need, &ac, &alloc, nullptr));
    slot_allocs_.push_back(alloc);
    for (uint32_t r : made) {
      TransientImage& t = transient_[r];
      IGNIS_VK(vmaBindImageMemory(ctx_->vma, alloc, t.image));  // every image at the slot's base => aliasing
      VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      vi.image = t.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format = to_vk(t.desc.format);
      vi.subresourceRange = {aspect_of(t.desc.format), 0, 1, 0, 1};
      IGNIS_VK(vkCreateImageView(dev, &vi, nullptr, &t.view));
    }
  }
  realized_sig_ = plan.signature;
  realized_ = true;
}

void VulkanBackend::begin_frame(uint64_t heap) {
  if (!acquired_) throw std::runtime_error("VulkanBackend::begin_frame without a successful acquire()");
  stats_.heap_bytes = heap;
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  IGNIS_VK(vkBeginCommandBuffer(cmd(), &bi));
}

void VulkanBackend::transition(uint32_t resource, Usage from, Usage to) {
  ImageRef img = image(ResourceHandle{resource});
  State s = state_of(from, headless());
  State d = state_of(to, headless());
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = s.stage;
  // From Undefined (first use, possibly aliased memory): depend on everything earlier in the queue.
  b.srcAccessMask = (from == Usage::Undefined) ? VK_ACCESS_2_MEMORY_WRITE_BIT : s.access;
  b.dstStageMask = d.stage;
  b.dstAccessMask = d.access;
  b.oldLayout = s.layout;
  b.newLayout = d.layout;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img.image;
  b.subresourceRange = {is_depth_vk(img.format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  pending_.push_back(b);
  ++stats_.barriers;
}

void VulkanBackend::flush_barriers() {
  if (pending_.empty()) return;
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = static_cast<uint32_t>(pending_.size());
  di.pImageMemoryBarriers = pending_.data();
  vkCmdPipelineBarrier2(cmd(), &di);
  pending_.clear();
}

void VulkanBackend::begin_pass(const std::string& name, bool) {
  flush_barriers();
  ++stats_.passes;
  if (ctx_->validation_active) {
    VkDebugUtilsLabelEXT l{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
    l.pLabelName = name.c_str();
    vkCmdBeginDebugUtilsLabelEXT(cmd(), &l);
  }
}

void VulkanBackend::end_pass() {
  if (ctx_->validation_active) vkCmdEndDebugUtilsLabelEXT(cmd());
}

void VulkanBackend::end_frame() {
  flush_barriers();  // final transitions (e.g. -> Present)
  VkCommandBuffer c = cmd();
  Frame& f = frames_[frame_];

  if (headless() && readback_requested_) {
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {headless_.width, headless_.height, 1};
    vkCmdCopyImageToBuffer(c, headless_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_buf_, 1, &region);
    VkBufferMemoryBarrier2 hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    hb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    hb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = readback_buf_;
    hb.size = VK_WHOLE_SIZE;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.bufferMemoryBarrierCount = 1;
    di.pBufferMemoryBarriers = &hb;
    vkCmdPipelineBarrier2(c, &di);
    readback_requested_ = false;
  }
  IGNIS_VK(vkEndCommandBuffer(c));

  VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
  ci.commandBuffer = c;
  VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  si.commandBufferInfoCount = 1;
  si.pCommandBufferInfos = &ci;
  if (swapchain_) {
    wait.semaphore = f.image_available;
    wait.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    signal.semaphore = swapchain_->render_done(image_index_);
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    si.waitSemaphoreInfoCount = 1;
    si.pWaitSemaphoreInfos = &wait;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = &signal;
  }
  IGNIS_VK(vkQueueSubmit2(ctx_->queue, 1, &si, f.fence));
  last_submitted_frame_ = frame_;
  have_submitted_ = true;

  if (swapchain_) {
    VkResult r = swapchain_->present(image_index_, signal.semaphore);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) needs_recreate_ = true;
    else check(r, "vkQueuePresentKHR");
  }
  acquired_ = false;
  imports_.clear();
  frame_ = (frame_ + 1) % kFramesInFlight;
  ++stats_.frames;
}

bool VulkanBackend::read_back(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
  if (!headless() || !have_submitted_ || !readback_ptr_) return false;
  IGNIS_VK(vkWaitForFences(ctx_->device, 1, &frames_[last_submitted_frame_].fence, VK_TRUE, UINT64_MAX));
  vmaInvalidateAllocation(ctx_->vma, readback_alloc_, 0, VK_WHOLE_SIZE);
  w = headless_.width;
  h = headless_.height;
  rgba.assign(static_cast<uint8_t*>(readback_ptr_), static_cast<uint8_t*>(readback_ptr_) + size_t(w) * h * 4);
  return true;
}

}  // namespace ignis
