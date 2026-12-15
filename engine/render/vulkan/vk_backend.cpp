#include "vk_backend.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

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
    case Format::RGBA32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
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

constexpr VkPipelineStageFlags2 kShaderStagesGfx = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                                                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;

// `queue`: 0 = graphics, 1 = async compute (compute-only families reject graphics stages).
State state_of(Usage u, bool headless, uint32_t queue) {
  const bool gfx = queue == 0;
  switch (u) {
    case Usage::ShaderRead:
      return {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              gfx ? (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
              VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
    case Usage::ColorTarget:
      return {VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
              VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT};
    case Usage::DepthTarget:
      return {VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
              VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    case Usage::StorageRead:
      return {VK_IMAGE_LAYOUT_GENERAL,
              gfx ? (VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
              VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case Usage::StorageWrite:
      return {VK_IMAGE_LAYOUT_GENERAL,
              gfx ? (VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
              VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case Usage::TransferSrc:
      return {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
    case Usage::TransferDst:
      return {VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
    case Usage::Present:
      if (headless)  // offscreen target: "presented" means readable by the readback copy
        return {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
      return {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    default:
      return {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
  }
}

struct BufState {
  VkPipelineStageFlags2 stage;
  VkAccessFlags2 access;
};

BufState buffer_state_of(Usage u, uint32_t queue) {
  const bool gfx = queue == 0;
  switch (u) {
    case Usage::StorageRead:
      return {gfx ? kShaderStagesGfx : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case Usage::StorageWrite:
      return {gfx ? (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT) : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
              VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
    case Usage::UniformRead:
      return {gfx ? kShaderStagesGfx : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_UNIFORM_READ_BIT};
    case Usage::VertexRead:
      return {VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT};
    case Usage::IndirectRead:
      return {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT};
    case Usage::TransferSrc:
      return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
    case Usage::TransferDst:
      return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
    default:
      return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
  }
}

VkBufferUsageFlags buffer_usage_from_mask(uint32_t mask) {
  VkBufferUsageFlags f = 0;
  auto has = [&](Usage u) { return (mask & usage_bit(u)) != 0; };
  if (has(Usage::StorageRead) || has(Usage::StorageWrite)) f |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  if (has(Usage::UniformRead)) f |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
  if (has(Usage::VertexRead)) f |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  if (has(Usage::IndirectRead)) f |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
  if (has(Usage::TransferSrc)) f |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  if (has(Usage::TransferDst)) f |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  return f;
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

  // Pipeline cache: seed from disk only if the header matches this exact driver/device (a stale or foreign blob
  // can crash or be silently ignored depending on the driver, so never hand it over unchecked).
  pipeline_cache_path_ = desc.pipeline_cache_path;
  std::vector<char> blob;
  if (!pipeline_cache_path_.empty()) {
    std::ifstream f(pipeline_cache_path_, std::ios::binary);
    if (f) blob.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    VkPipelineCacheHeaderVersionOne h{};
    bool ok = blob.size() >= sizeof h;
    if (ok) {
      std::memcpy(&h, blob.data(), sizeof h);
      ok = h.headerSize >= sizeof h && h.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           h.vendorID == ctx_->props.vendorID && h.deviceID == ctx_->props.deviceID &&
           std::memcmp(h.pipelineCacheUUID, ctx_->props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
    }
    if (!ok) blob.clear();
  }
  VkPipelineCacheCreateInfo pci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  pci.initialDataSize = blob.size();
  pci.pInitialData = blob.empty() ? nullptr : blob.data();
  IGNIS_VK(vkCreatePipelineCache(dev, &pci, nullptr, &pipeline_cache_));
  pipeline_cache_loaded_bytes_ = blob.size();

  if (desc.create_surface) {
    drawable_size_ = desc.drawable_size;
    uint32_t w = desc.width, h = desc.height;
    if (drawable_size_) drawable_size_(w, h);
    req_w_ = w;
    req_h_ = h;
    swapchain_ = std::make_unique<vk::Swapchain>(*ctx_, w, h, desc.present_mode);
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
    for (uint32_t q = 0; q < 2; ++q) {
      VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      pi.queueFamilyIndex = (q == 0) ? ctx_->family : ctx_->compute_family;
      IGNIS_VK(vkCreateCommandPool(dev, &pi, nullptr, &f.q[q].pool));
    }
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    IGNIS_VK(vkCreateFence(dev, &fi, nullptr, &f.fence));
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    IGNIS_VK(vkCreateSemaphore(dev, &si, nullptr, &f.image_available));
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 64},
                                    {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 64}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 128},
                                    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 16}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = 128;
    dp.poolSizeCount = 5;
    dp.pPoolSizes = sizes;
    IGNIS_VK(vkCreateDescriptorPool(dev, &dp, nullptr, &f.dpool));
  }

  VkSemaphoreTypeCreateInfo tci{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  tci.initialValue = 0;
  VkSemaphoreCreateInfo tsi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &tci};
  IGNIS_VK(vkCreateSemaphore(dev, &tsi, nullptr, &timeline_));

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
  if (pipeline_cache_) {
    if (!pipeline_cache_path_.empty()) save_pipeline_cache(pipeline_cache_path_);
    vkDestroyPipelineCache(dev, pipeline_cache_, nullptr);
  }
  if (bindless_pool_) vkDestroyDescriptorPool(dev, bindless_pool_, nullptr);
  if (bindless_layout_) vkDestroyDescriptorSetLayout(dev, bindless_layout_, nullptr);
  reclaim_async(true);
  for (RetiredFn& r : retired_fns_) r.fn();
  retired_fns_.clear();
  for (const RetiredBuffer& r : retired_buffers_) vmaDestroyBuffer(ctx_->vma, r.buffer, r.alloc);
  retired_buffers_.clear();
  for (size_t i = 0; i < device_buffers_.size(); ++i) vmaDestroyBuffer(ctx_->vma, device_buffers_[i], device_allocs_[i]);
  device_buffers_.clear();
  if (sampler_) vkDestroySampler(dev, sampler_, nullptr);
  for (Frame& f : frames_) {
    if (f.dpool) vkDestroyDescriptorPool(dev, f.dpool, nullptr);
    if (f.image_available) vkDestroySemaphore(dev, f.image_available, nullptr);
    if (f.fence) vkDestroyFence(dev, f.fence, nullptr);
    for (auto& q : f.q)
      if (q.pool) vkDestroyCommandPool(dev, q.pool, nullptr);
  }
  if (timeline_) vkDestroySemaphore(dev, timeline_, nullptr);
  for (size_t i = 0; i < host_buffers_.size(); ++i) vmaDestroyBuffer(ctx_->vma, host_buffers_[i].buffer, host_allocs_[i]);
  host_buffers_.clear();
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
  for (auto& b : transient_buffers_)
    if (b.buffer) vkDestroyBuffer(dev, b.buffer, nullptr);
  transient_buffers_.clear();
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

void VulkanBackend::set_present_mode(PresentMode m) {
  if (!swapchain_ || swapchain_->wanted() == m) return;
  swapchain_->set_mode(m);
  needs_recreate_ = true;
}

PresentMode VulkanBackend::present_mode() const { return swapchain_ ? swapchain_->active() : PresentMode::VSync; }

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

  bindless_retire();
  IGNIS_VK(vkResetFences(ctx_->device, 1, &f.fence));
  for (auto& q : f.q) {
    IGNIS_VK(vkResetCommandPool(ctx_->device, q.pool, 0));
    q.used = 0;
  }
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

BufferRef VulkanBackend::buffer(ResourceHandle h) const {
  if (auto it = imported_buffers_.find(h.id); it != imported_buffers_.end()) return it->second;
  if (h.id < transient_buffers_.size() && transient_buffers_[h.id].buffer) return {transient_buffers_[h.id].buffer, transient_buffers_[h.id].size};
  throw std::runtime_error("VulkanBackend::buffer: resource has no GPU buffer bound");
}

BufferRef VulkanBackend::create_device_buffer(VkDeviceSize size, VkBufferUsageFlags usage) {
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = std::max<VkDeviceSize>(size, 4);
  bi.usage = usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  const uint32_t families[2] = {ctx_->family, ctx_->compute_family};
  if (ctx_->compute_mode == vk::ComputeMode::Dedicated) {  // used from both queue families
    bi.sharingMode = VK_SHARING_MODE_CONCURRENT;
    bi.queueFamilyIndexCount = 2;
    bi.pQueueFamilyIndices = families;
  }
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  BufferRef r;
  VmaAllocation alloc;
  IGNIS_VK(vmaCreateBuffer(ctx_->vma, &bi, &ac, &r.buffer, &alloc, nullptr));
  r.size = bi.size;
  device_buffers_.push_back(r.buffer);
  device_allocs_.push_back(alloc);
  return r;
}

void VulkanBackend::destroy_device_buffer(BufferRef b) {
  for (size_t i = 0; i < device_buffers_.size(); ++i) {
    if (device_buffers_[i] != b.buffer) continue;
    vkDeviceWaitIdle(ctx_->device);
    vmaDestroyBuffer(ctx_->vma, device_buffers_[i], device_allocs_[i]);
    device_buffers_.erase(device_buffers_.begin() + long(i));
    device_allocs_.erase(device_allocs_.begin() + long(i));
    return;
  }
  throw std::runtime_error("destroy_device_buffer: not a buffer created by create_device_buffer (or already destroyed)");
}

void VulkanBackend::submit_async(const std::function<void(VkCommandBuffer)>& record, std::function<void()> cleanup) {
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  pi.queueFamilyIndex = ctx_->family;
  VkCommandPool pool;
  IGNIS_VK(vkCreateCommandPool(ctx_->device, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cb;
  IGNIS_VK(vkAllocateCommandBuffers(ctx_->device, &ai, &cb));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  IGNIS_VK(vkBeginCommandBuffer(cb, &bi));
  record(cb);
  IGNIS_VK(vkEndCommandBuffer(cb));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  IGNIS_VK(vkCreateFence(ctx_->device, &fi, nullptr, &fence));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  IGNIS_VK(vkQueueSubmit(ctx_->queue, 1, &si, fence));
  async_.push_back({fence, pool, std::move(cleanup)});
}

void VulkanBackend::reclaim_async(bool wait) {
  for (size_t i = 0; i < async_.size();) {
    AsyncSubmit& a = async_[i];
    if (wait) IGNIS_VK(vkWaitForFences(ctx_->device, 1, &a.fence, VK_TRUE, UINT64_MAX));
    if (vkGetFenceStatus(ctx_->device, a.fence) == VK_SUCCESS) {
      if (a.cleanup) a.cleanup();
      vkDestroyFence(ctx_->device, a.fence, nullptr);
      vkDestroyCommandPool(ctx_->device, a.pool, nullptr);
      async_.erase(async_.begin() + long(i));
    } else {
      ++i;
    }
  }
}

void VulkanBackend::retire_device_buffer(BufferRef b) {
  for (size_t i = 0; i < device_buffers_.size(); ++i) {
    if (device_buffers_[i] != b.buffer) continue;
    retired_buffers_.push_back({device_buffers_[i], device_allocs_[i], uint64_t(stats_.frames) + kFramesInFlight});
    device_buffers_.erase(device_buffers_.begin() + long(i));
    device_allocs_.erase(device_allocs_.begin() + long(i));
    return;
  }
  throw std::runtime_error("retire_device_buffer: not a buffer created by create_device_buffer (or already destroyed)");
}

size_t VulkanBackend::pipeline_cache_size() const {
  size_t n = 0;
  if (vkGetPipelineCacheData(ctx_->device, pipeline_cache_, &n, nullptr) != VK_SUCCESS) return 0;
  return n;
}

bool VulkanBackend::save_pipeline_cache(const std::string& path) const {
  size_t n = 0;
  if (vkGetPipelineCacheData(ctx_->device, pipeline_cache_, &n, nullptr) != VK_SUCCESS || n == 0) return false;
  std::vector<char> data(n);
  if (vkGetPipelineCacheData(ctx_->device, pipeline_cache_, &n, data.data()) == VK_INCOMPLETE) {}
  data.resize(n);
  const std::string tmp = path + ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), std::streamsize(data.size()));
    if (!f) return false;
  }
  std::remove(path.c_str());  // rename-over is not portable to Windows
  return std::rename(tmp.c_str(), path.c_str()) == 0;
}

// ---- bindless ---------------------------------------------------------------------------------------------------------

void VulkanBackend::bindless_init() {
  if (bindless_set_) return;
  if (!ctx_->bindless_supported) throw std::runtime_error("bindless requires Vulkan descriptor indexing, which this device lacks");
  VkDevice dev = ctx_->device;
  bindless_img_cap_ = std::min<uint32_t>(ctx_->bindless_max_images, 4096);
  bindless_buf_cap_ = std::min<uint32_t>(ctx_->bindless_max_buffers, 4096);
  VkDescriptorSetLayoutBinding b[2] = {
      {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, bindless_img_cap_, VK_SHADER_STAGE_ALL, nullptr},
      {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, bindless_buf_cap_, VK_SHADER_STAGE_ALL, nullptr}};
  VkDescriptorBindingFlags flags[2] = {VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT,
                                       VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT};
  VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
  bf.bindingCount = 2;
  bf.pBindingFlags = flags;
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &bf};
  li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
  li.bindingCount = 2;
  li.pBindings = b;
  IGNIS_VK(vkCreateDescriptorSetLayout(dev, &li, nullptr, &bindless_layout_));
  VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, bindless_img_cap_}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, bindless_buf_cap_}};
  VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pi.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
  pi.maxSets = 1;
  pi.poolSizeCount = 2;
  pi.pPoolSizes = ps;
  IGNIS_VK(vkCreateDescriptorPool(dev, &pi, nullptr, &bindless_pool_));
  VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  ai.descriptorPool = bindless_pool_;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &bindless_layout_;
  IGNIS_VK(vkAllocateDescriptorSets(dev, &ai, &bindless_set_));
}

VkDescriptorSetLayout VulkanBackend::bindless_layout() { bindless_init(); return bindless_layout_; }
VkDescriptorSet VulkanBackend::bindless_set() { bindless_init(); return bindless_set_; }

uint32_t VulkanBackend::bindless_alloc(std::vector<uint32_t>& free_list, uint32_t& next, uint32_t cap, const char* what) {
  if (!free_list.empty()) {
    uint32_t s = free_list.back();
    free_list.pop_back();
    return s;
  }
  if (next >= cap) throw std::runtime_error(std::string("bindless ") + what + " table is full");
  return next++;
}

void VulkanBackend::bindless_retire() {
  reclaim_async(false);
  for (size_t i = 0; i < retired_fns_.size();) {
    if (stats_.frames >= retired_fns_[i].retire_frame) {
      retired_fns_[i].fn();
      retired_fns_.erase(retired_fns_.begin() + long(i));
    } else {
      ++i;
    }
  }
  for (size_t i = 0; i < retired_buffers_.size();) {
    if (stats_.frames >= retired_buffers_[i].retire_frame) {
      vmaDestroyBuffer(ctx_->vma, retired_buffers_[i].buffer, retired_buffers_[i].alloc);
      retired_buffers_[i] = retired_buffers_.back();
      retired_buffers_.pop_back();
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

uint32_t VulkanBackend::bindless_add_image(VkImageView view, VkSampler sampler) {
  bindless_init();
  uint32_t slot = bindless_alloc(bindless_img_free_, bindless_img_next_, bindless_img_cap_, "image");
  VkDescriptorImageInfo ii{sampler ? sampler : sampler_, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = bindless_set_;
  w.dstBinding = 0;
  w.dstArrayElement = slot;
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = &ii;
  vkUpdateDescriptorSets(ctx_->device, 1, &w, 0, nullptr);
  return slot;
}

uint32_t VulkanBackend::bindless_add_buffer(VkBuffer buffer, VkDeviceSize range) {
  bindless_init();
  uint32_t slot = bindless_alloc(bindless_buf_free_, bindless_buf_next_, bindless_buf_cap_, "buffer");
  VkDescriptorBufferInfo bi{buffer, 0, range};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = bindless_set_;
  w.dstBinding = 1;
  w.dstArrayElement = slot;
  w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  w.pBufferInfo = &bi;
  vkUpdateDescriptorSets(ctx_->device, 1, &w, 0, nullptr);
  return slot;
}

void VulkanBackend::bindless_remove_image(uint32_t slot) {
  bindless_pending_.push_back({true, slot, stats_.frames + kFramesInFlight});
}
void VulkanBackend::bindless_remove_buffer(uint32_t slot) {
  bindless_pending_.push_back({false, slot, stats_.frames + kFramesInFlight});
}

HostBuffer VulkanBackend::create_host_buffer(VkDeviceSize size) {
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
  HostBuffer hb;
  VmaAllocation alloc;
  VmaAllocationInfo info{};
  IGNIS_VK(vmaCreateBuffer(ctx_->vma, &bi, &ac, &hb.buffer, &alloc, &info));
  hb.ptr = info.pMappedData;
  hb.size = size;
  host_buffers_.push_back(hb);
  host_allocs_.push_back(alloc);
  return hb;
}

void VulkanBackend::realize(const RenderGraph& g, const CompiledGraph& plan) {
  res_is_buffer_.assign(g.resource_count(), 0);
  for (uint32_t r = 0; r < g.resource_count(); ++r) res_is_buffer_[r] = g.resource(r).is_buffer;
  if (realized_ && plan.signature == realized_sig_) {
    res_last_queue_.assign(g.resource_count(), 0xFF);
    return;
  }
  vkDeviceWaitIdle(ctx_->device);
  destroy_transients();
  VkDevice dev = ctx_->device;
  transient_.assign(g.resource_count(), {});
  transient_buffers_.assign(g.resource_count(), {});
  res_last_queue_.assign(g.resource_count(), 0xFF);

  const uint32_t families[2] = {ctx_->family, ctx_->compute_family};

  for (const AliasSlot& slot : plan.slots) {
    VkMemoryRequirements need{};
    need.memoryTypeBits = ~0u;
    std::vector<uint32_t> made_images, made_buffers;
    for (uint32_t r : slot.resources) {
      const ResourceInfo& ri = g.resource(r);
      if (!ri.is_image && !ri.is_buffer) continue;
      // Used by both queues of a dedicated compute family => share without ownership transfers.
      const bool concurrent = ctx_->compute_mode == vk::ComputeMode::Dedicated && plan.resource_queues[r] == 3;
      VkMemoryRequirements mr;
      if (ri.is_image) {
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
        if (concurrent) {
          ii.sharingMode = VK_SHARING_MODE_CONCURRENT;
          ii.queueFamilyIndexCount = 2;
          ii.pQueueFamilyIndices = families;
        }
        TransientImage& t = transient_[r];
        IGNIS_VK(vkCreateImage(dev, &ii, nullptr, &t.image));
        t.desc = ri.image;
        vkGetImageMemoryRequirements(dev, t.image, &mr);
        made_images.push_back(r);
      } else {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = std::max<uint64_t>(ri.size, 4);
        bi.usage = buffer_usage_from_mask(plan.resource_usage[r]);
        if (concurrent) {
          bi.sharingMode = VK_SHARING_MODE_CONCURRENT;
          bi.queueFamilyIndexCount = 2;
          bi.pQueueFamilyIndices = families;
        }
        TransientBuffer& t = transient_buffers_[r];
        IGNIS_VK(vkCreateBuffer(dev, &bi, nullptr, &t.buffer));
        t.size = bi.size;
        vkGetBufferMemoryRequirements(dev, t.buffer, &mr);
        made_buffers.push_back(r);
      }
      need.size = std::max(need.size, mr.size);
      need.alignment = std::max(need.alignment, mr.alignment);
      need.memoryTypeBits &= mr.memoryTypeBits;
    }
    if (made_images.empty() && made_buffers.empty()) {
      slot_allocs_.push_back(nullptr);
      continue;
    }
    if (need.memoryTypeBits == 0) throw std::runtime_error("aliased resources have no common memory type");
    VmaAllocationCreateInfo ac{};
    // vmaAllocateMemory cannot infer intent from a bare requirement: be explicit.
    ac.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VmaAllocation alloc = nullptr;
    IGNIS_VK(vmaAllocateMemory(ctx_->vma, &need, &ac, &alloc, nullptr));
    slot_allocs_.push_back(alloc);
    for (uint32_t r : made_images) {
      TransientImage& t = transient_[r];
      IGNIS_VK(vmaBindImageMemory(ctx_->vma, alloc, t.image));  // every resource at the slot's base => aliasing
      VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      vi.image = t.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format = to_vk(t.desc.format);
      vi.subresourceRange = {aspect_of(t.desc.format), 0, 1, 0, 1};
      IGNIS_VK(vkCreateImageView(dev, &vi, nullptr, &t.view));
    }
    for (uint32_t r : made_buffers) IGNIS_VK(vmaBindBufferMemory(ctx_->vma, alloc, transient_buffers_[r].buffer));
  }
  realized_sig_ = plan.signature;
  realized_ = true;
}

// ---- batching ------------------------------------------------------------------------------------------------

VkCommandBuffer VulkanBackend::open_batch(uint32_t q) {
  if (open_[q] >= 0) return batches_[open_[q]].cmd;
  QueueFrame& qf = frames_[frame_].q[q];
  if (qf.used == qf.bufs.size()) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = qf.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer c;
    IGNIS_VK(vkAllocateCommandBuffers(ctx_->device, &ai, &c));
    qf.bufs.push_back(c);
  }
  VkCommandBuffer c = qf.bufs[qf.used++];
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  IGNIS_VK(vkBeginCommandBuffer(c, &bi));
  Batch b;
  b.queue = q;
  b.cmd = c;
  if (q == 0 && first_gfx_batch_ && swapchain_) {  // the first graphics batch consumes the acquired image
    VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    w.semaphore = frames_[frame_].image_available;
    w.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.waits.push_back(w);
  }
  if (q == 0) first_gfx_batch_ = false;
  batches_.push_back(std::move(b));
  open_[q] = static_cast<int>(batches_.size() - 1);
  return c;
}

void VulkanBackend::close_batch(uint32_t q, bool signal, uint64_t* signal_value) {
  if (open_[q] < 0) return;
  Batch& b = batches_[open_[q]];
  IGNIS_VK(vkEndCommandBuffer(b.cmd));
  if (signal) {
    VkSemaphoreSubmitInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    s.semaphore = timeline_;
    s.value = ++timeline_value_;
    s.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.signals.push_back(s);
    if (signal_value) *signal_value = s.value;
  }
  open_[q] = -1;
}

// Make queue `q` wait for a timeline value before its next batch (skipped if already implied).
void VulkanBackend::add_wait(uint32_t q, uint64_t value) {
  if (value <= waited_[q]) return;
  open_batch(q);
  Batch& b = batches_[open_[q]];
  VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  w.semaphore = timeline_;
  w.value = value;
  w.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  b.waits.push_back(w);
  waited_[q] = value;
  ++stats_.cross_queue_waits;
}

VkCommandBuffer VulkanBackend::cmd() {
  VkCommandBuffer c = open_batch(cur_queue_);
  flush_barriers();
  return c;
}

void VulkanBackend::begin_frame(uint64_t heap) {
  if (!acquired_) throw std::runtime_error("VulkanBackend::begin_frame without a successful acquire()");
  stats_.heap_bytes = heap;
  batches_.clear();
  open_[0] = open_[1] = -1;
  first_gfx_batch_ = true;
  waited_[0] = waited_[1] = 0;
  pass_signal_.clear();
  compute_used_ = false;
  cur_queue_ = 0;
  pending_.clear();
  pending_buf_.clear();
}

void VulkanBackend::begin_pass(const PassInfo& pass) {
  const uint32_t q = pass.queue == QueueType::Graphics ? 0u : 1u;
  cur_queue_ = q;
  cur_signals_ = pass.signals;
  cur_pass_ = pass.index;
  if (q == 1) compute_used_ = true;

  // Inter-queue dependencies: a new batch on this queue that waits for the producers' timeline values.
  uint64_t need = 0;
  for (uint32_t p : pass.wait_on) {
    auto it = pass_signal_.find(p);
    if (it == pass_signal_.end()) throw std::runtime_error("cross-queue wait on a pass that has not signalled");
    need = std::max(need, it->second);  // timeline values are monotonic: waiting on the max covers the rest
  }
  if (need > waited_[q]) {
    flush_barriers();
    close_batch(q, false);  // work recorded so far must not be delayed by the new wait
    add_wait(q, need);
  }
  open_batch(q);
  ++stats_.passes;
  if (ctx_->validation_active) {
    VkDebugUtilsLabelEXT l{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
    l.pLabelName = pass.name.c_str();
    vkCmdBeginDebugUtilsLabelEXT(cmd(), &l);
  }
}

void VulkanBackend::end_pass() {
  VkCommandBuffer c = cmd();  // flushes barriers still pending for this pass
  if (ctx_->validation_active) vkCmdEndDebugUtilsLabelEXT(c);
  if (cur_signals_) {
    uint64_t v = 0;
    close_batch(cur_queue_, true, &v);
    pass_signal_[cur_pass_] = v;
  }
  cur_signals_ = false;
  cur_queue_ = 0;  // trailing commands (final transitions, readback) belong to graphics
}

void VulkanBackend::transition(uint32_t resource, Usage from, Usage to) {
  const uint32_t q = cur_queue_;
  // Previous access on a different queue (or unknown): rely on the semaphore for ordering and use a
  // queue-agnostic source scope, since the producing stage may not exist on this queue family.
  const uint8_t last = resource < res_last_queue_.size() ? res_last_queue_[resource] : uint8_t(0xFF);
  const bool crossing = (last != 0xFF && last != q) || from == Usage::Undefined;
  if (resource < res_last_queue_.size()) res_last_queue_[resource] = static_cast<uint8_t>(q);

  const bool is_buffer = resource < res_is_buffer_.size() && res_is_buffer_[resource];
  if (is_buffer) {
    BufState s = buffer_state_of(from, q), d = buffer_state_of(to, q);
    VkBufferMemoryBarrier2 b{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    if (crossing) {
      b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    } else {
      b.srcStageMask = s.stage;
      b.srcAccessMask = s.access;
    }
    b.dstStageMask = d.stage;
    b.dstAccessMask = d.access;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.buffer = buffer(ResourceHandle{resource}).buffer;
    b.offset = 0;
    b.size = VK_WHOLE_SIZE;
    pending_buf_.push_back(b);
  } else {
    ImageRef img = image(ResourceHandle{resource});
    State s = state_of(from, headless(), q), d = state_of(to, headless(), q);
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    if (crossing) {
      b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    } else {
      b.srcStageMask = s.stage;
      b.srcAccessMask = s.access;
    }
    b.dstStageMask = d.stage;
    b.dstAccessMask = d.access;
    b.oldLayout = s.layout;
    b.newLayout = d.layout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image;
    b.subresourceRange = {VkImageAspectFlags(is_depth_vk(img.format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1};
    pending_.push_back(b);
  }
  ++stats_.barriers;
}

void VulkanBackend::flush_barriers() {
  if (pending_.empty() && pending_buf_.empty()) return;
  VkCommandBuffer c = open_batch(cur_queue_);
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = static_cast<uint32_t>(pending_.size());
  di.pImageMemoryBarriers = pending_.data();
  di.bufferMemoryBarrierCount = static_cast<uint32_t>(pending_buf_.size());
  di.pBufferMemoryBarriers = pending_buf_.data();
  vkCmdPipelineBarrier2(c, &di);
  pending_.clear();
  pending_buf_.clear();
}

void VulkanBackend::end_frame() {
  cur_queue_ = 0;
  VkCommandBuffer c = cmd();  // final transitions (e.g. -> Present) go to graphics

  if (headless() && readback_requested_) {
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {headless_.width, headless_.height, 1};
    vkCmdCopyImageToBuffer(c, headless_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback_buf_, 1, &region);
    VkBufferMemoryBarrier2 hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    hb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    hb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    // host read, and also order against the next frame's copy into the same buffer (WAW across frames)
    hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = readback_buf_;
    hb.size = VK_WHOLE_SIZE;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.bufferMemoryBarrierCount = 1;
    di.pBufferMemoryBarriers = &hb;
    vkCmdPipelineBarrier2(c, &di);
    readback_requested_ = false;
  }

  // Join: the frame fence lives on the last graphics submission, so it must (transitively) wait for all
  // async compute work of this frame.
  if (compute_used_) {
    uint64_t vc = 0;
    close_batch(1, true, &vc);
    if (vc == 0) {  // compute batch had already been closed with a signal; its value is the last one issued
      vc = timeline_value_;
    }
    if (vc > waited_[0]) {
      close_batch(0, false);
      add_wait(0, vc);  // opens a fresh (join) batch that carries the wait
    }
  }
  close_batch(0, false);

  // Submit in creation order (dependencies always point at earlier batches).
  int last_gfx = -1;
  for (int i = 0; i < static_cast<int>(batches_.size()); ++i)
    if (batches_[i].queue == 0) last_gfx = i;
  if (last_gfx < 0) throw std::runtime_error("frame recorded no graphics work");

  Frame& f = frames_[frame_];
  VkSemaphoreSubmitInfo present_signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  for (int i = 0; i < static_cast<int>(batches_.size()); ++i) {
    Batch& b = batches_[i];
    VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    ci.commandBuffer = b.cmd;
    std::vector<VkSemaphoreSubmitInfo> signals = b.signals;
    if (i == last_gfx && swapchain_) {
      present_signal.semaphore = swapchain_->render_done(image_index_);
      present_signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      signals.push_back(present_signal);
    }
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = static_cast<uint32_t>(b.waits.size());
    si.pWaitSemaphoreInfos = b.waits.data();
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &ci;
    si.signalSemaphoreInfoCount = static_cast<uint32_t>(signals.size());
    si.pSignalSemaphoreInfos = signals.data();
    IGNIS_VK(vkQueueSubmit2(b.queue == 0 ? ctx_->queue : ctx_->compute_queue, 1, &si, i == last_gfx ? f.fence : VK_NULL_HANDLE));
    ++stats_.submissions;
  }
  last_submitted_frame_ = frame_;
  have_submitted_ = true;

  if (swapchain_) {
    VkResult r = swapchain_->present(image_index_, present_signal.semaphore);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) needs_recreate_ = true;
    else check(r, "vkQueuePresentKHR");
  }
  acquired_ = false;
  imports_.clear();
  imported_buffers_.clear();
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
