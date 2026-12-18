#include "vk_scene_renderer.h"

#include "render/cluster_jobs.h"
#include "render/occlusion.h"
#include "render/texture_bc.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>


namespace ignis {

namespace {

constexpr uint32_t kNone = ~0u;

struct Staging {
  VkBuffer buffer = VK_NULL_HANDLE;
  VmaAllocation alloc = nullptr;
  void* ptr = nullptr;
};

Staging make_staging(VmaAllocator vma, const void* data, size_t size) {
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = std::max<size_t>(size, 4);
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
  Staging s;
  VmaAllocationInfo info{};
  IGNIS_VK(vmaCreateBuffer(vma, &bi, &ac, &s.buffer, &s.alloc, &info));
  s.ptr = info.pMappedData;
  if (size) std::memcpy(s.ptr, data, size);
  return s;
}

void upload_buffer(VulkanBackend& be, BufferRef dst, const void* data, size_t size) {
  Staging st = make_staging(be.context().vma, data, size);
  be.submit_async(
      [&](VkCommandBuffer cb) {
        VkBufferCopy c{0, 0, size};
        vkCmdCopyBuffer(cb, st.buffer, dst.buffer, 1, &c);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cb, &di);
      },
      [&be, st] { vmaDestroyBuffer(be.context().vma, st.buffer, st.alloc); });
}

struct UploadPart { BufferRef dst; const void* data; size_t size; };
// Several buffers in one submission (one fence wait instead of one per buffer): a streamed mesh has vertices + indices + clusters (+ skin).
void upload_buffers(VulkanBackend& be, const std::vector<UploadPart>& parts) {
  if (parts.empty()) return;
  std::vector<Staging> st;
  st.reserve(parts.size());
  for (const UploadPart& p : parts) st.push_back(make_staging(be.context().vma, p.data, p.size));
  be.submit_async(
      [&](VkCommandBuffer cb) {
        for (size_t i = 0; i < parts.size(); ++i) {
          VkBufferCopy c{0, 0, parts[i].size};
          vkCmdCopyBuffer(cb, st[i].buffer, parts[i].dst.buffer, 1, &c);
        }
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        mb.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        mb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        mb.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        mb.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        vkCmdPipelineBarrier2(cb, &di);
      },
      [&be, st] { for (const Staging& x : st) vmaDestroyBuffer(be.context().vma, x.buffer, x.alloc); });
}

VkPipeline make_pipeline(VulkanBackend& be, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout, VkFormat color,
                         VkFormat depth, bool vertex_input, bool blend, VkCullModeFlags cull, VkCompareOp depth_op = VK_COMPARE_OP_LESS,
                         bool depth_write = true, bool skinned = false, const VkPipelineVertexInputStateCreateInfo* vin_override = nullptr, int blend_kind = 0) {
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
  VkVertexInputBindingDescription bind[2] = {{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX}, {1, sizeof(SkinVertex), VK_VERTEX_INPUT_RATE_VERTEX}};
  VkVertexInputAttributeDescription attrs[5] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)},
                                                {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
                                                {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)},
                                                {3, 1, VK_FORMAT_R16G16B16A16_UINT, offsetof(SkinVertex, joints)},
                                                {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(SkinVertex, weights)}};
  VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  if (vertex_input) {
    vin.vertexBindingDescriptionCount = skinned ? 2 : 1;
    vin.pVertexBindingDescriptions = bind;
    vin.vertexAttributeDescriptionCount = skinned ? 5 : 3;
    vin.pVertexAttributeDescriptions = attrs;
  }
  if (vin_override) vin = *vin_override;
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = vps.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = cull;
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;  // with the flipped (negative-height) viewport: CCW as seen on screen
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  if (depth != VK_FORMAT_UNDEFINED) {
    dss.depthTestEnable = VK_TRUE;
    dss.depthWriteEnable = (blend || !depth_write) ? VK_FALSE : VK_TRUE;
    dss.depthCompareOp = depth_op;
  }
  VkPipelineColorBlendAttachmentState cba{};
  cba.colorWriteMask = 0xF;
  if (blend) {
    cba.blendEnable = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    if (blend_kind == 1) {  // additive (particles): src * alpha + dst
      cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
      cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
      cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    } else if (blend_kind == 2) {  // premultiplied alpha
      cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    }
  }
  VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.attachmentCount = 1;
  cb.pAttachments = &cba;
  VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  ds.dynamicStateCount = 2;
  ds.pDynamicStates = dyn;
  VkPipelineRenderingCreateInfo rc{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rc.colorAttachmentCount = 1;
  rc.pColorAttachmentFormats = &color;
  rc.depthAttachmentFormat = depth;
  VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rc};
  pi.stageCount = 2;
  pi.pStages = stages;
  pi.pVertexInputState = &vin;
  pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vps;
  pi.pRasterizationState = &rs;
  pi.pMultisampleState = &ms;
  pi.pDepthStencilState = &dss;
  pi.pColorBlendState = &cb;
  pi.pDynamicState = &ds;
  pi.layout = layout;
  VkPipeline p;
  IGNIS_VK(vkCreateGraphicsPipelines(be.device(), be.pipeline_cache(), 1, &pi, nullptr, &p));
  be.defer_destroy([p](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
  return p;
}

}  // namespace

VkSceneRenderer::VkSceneRenderer(VulkanBackend& be) : be_(&be) {
  if (!be.bindless_supported()) throw std::runtime_error("VkSceneRenderer needs descriptor indexing (bindless)");
  make_pipelines();
  // one sampler per wrap mode: trilinear, no anisotropy (identical filtering on every backend)
  const VkSamplerAddressMode modes[3] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                         VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT};
  for (int w = 0; w < 3; ++w) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = modes[w];
    si.maxLod = VK_LOD_CLAMP_NONE;
    IGNIS_VK(vkCreateSampler(be.device(), &si, nullptr, &samplers_[w]));
  }
  {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    IGNIS_VK(vkCreateSampler(be.device(), &si, nullptr, &nearest_));
  }
  const uint8_t white[4] = {255, 255, 255, 255};
  white_ = upload_texture(make_texture(white, 1, 1, true));
  for (int w = 0; w < 3; ++w) {
    white_slot_[w] = be.bindless_add_image(white_.view, samplers_[w]);
    owned_slots_.push_back(white_slot_[w]);
  }
}

VkSceneRenderer::VkSceneRenderer(VulkanBackend& be, const SceneAssets& assets) : VkSceneRenderer(be) {
  set_assets(&assets);
  sync();
}

VkSceneRenderer::~VkSceneRenderer() {
  release_content();
  release_env();
  release_sky();
  release_gi();
  release_clouds();
  release_history();
  release_ae();
  be_->wait_idle();
  if (cloud_hist_.image) {
    vk::Context& c = be_->context();
    vkDestroyImageView(c.device, cloud_hist_.view, nullptr);
    vmaDestroyImage(c.vma, cloud_hist_.image, cloud_hist_.alloc);
    cloud_hist_ = {};
  }
  for (uint32_t s : owned_slots_) be_->bindless_remove_image(s);
  vk::Context& ctx = be_->context();
  if (white_.view) vkDestroyImageView(ctx.device, white_.view, nullptr);
  if (white_.image) vmaDestroyImage(ctx.vma, white_.image, white_.alloc);
  for (VkSampler s : samplers_) if (s) vkDestroySampler(ctx.device, s, nullptr);
  if (nearest_) vkDestroySampler(ctx.device, nearest_, nullptr);
  for (BlockBuf& b : blocks_) if (b.buffer) vmaDestroyBuffer(ctx.vma, b.buffer, b.alloc);
  for (ParticleBuf& b : particle_bufs_) if (b.buffer) vmaDestroyBuffer(ctx.vma, b.buffer, b.alloc);
  for (GpuUpload& u : gpu_upload_) if (u.buffer) vmaDestroyBuffer(ctx.vma, u.buffer, u.alloc);
  for (GpuUpload& u : cl_upload_) if (u.buffer) vmaDestroyBuffer(ctx.vma, u.buffer, u.alloc);
  release_clusters();
  for (auto& kv : gpu_sets_) release_gpu_set(kv.second);
  if (gpu_data_slot_ != ~0u) be_->bindless_remove_buffer(gpu_data_slot_);
  if (block_pool_) vkDestroyDescriptorPool(ctx.device, block_pool_, nullptr);
}

void VkSceneRenderer::set_assets(const SceneAssets* assets) {
  release_content();
  assets_ = assets;
}

void VkSceneRenderer::release_history() {
  if (!hist_.image) return;
  be_->wait_idle();
  vk::Context& ctx = be_->context();
  vkDestroyImageView(ctx.device, hist_.view, nullptr);
  vmaDestroyImage(ctx.vma, hist_.image, hist_.alloc);
  hist_ = {};
  hist_w_ = hist_h_ = 0;
  hist_valid_ = false;
}

void VkSceneRenderer::release_ae() {
  if (!ae_hist_.image) return;
  be_->wait_idle();
  vk::Context& ctx = be_->context();
  vkDestroyImageView(ctx.device, ae_hist_.view, nullptr);
  vmaDestroyImage(ctx.vma, ae_hist_.image, ae_hist_.alloc);
  ae_hist_ = {};
  ae_valid_ = false;
}

void VkSceneRenderer::ensure_ae() {
  if (ae_hist_.image) return;
  vk::Context& ctx = be_->context();
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = VK_FORMAT_R32_SFLOAT;
  ii.extent = {1, 1, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  IGNIS_VK(vmaCreateImage(ctx.vma, &ii, &ac, &ae_hist_.image, &ae_hist_.alloc, nullptr));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = ae_hist_.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = VK_FORMAT_R32_SFLOAT;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  IGNIS_VK(vkCreateImageView(ctx.device, &vi, nullptr, &ae_hist_.view));
  ae_valid_ = false;
}

void VkSceneRenderer::ensure_history(uint32_t w, uint32_t h) {
  if (hist_.image && hist_w_ == w && hist_h_ == h) return;
  release_history();
  vk::Context& ctx = be_->context();
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = hdr_format_;
  ii.extent = {w, h, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  IGNIS_VK(vmaCreateImage(ctx.vma, &ii, &ac, &hist_.image, &hist_.alloc, nullptr));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = hist_.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = hdr_format_;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  IGNIS_VK(vkCreateImageView(ctx.device, &vi, nullptr, &hist_.view));
  hist_w_ = w;
  hist_h_ = h;
  hist_valid_ = false;
}

// The clouds' history, at the cloud pass's size; a new size frees the old image once the frames using it have retired.
void VkSceneRenderer::ensure_cloud_history(uint32_t w, uint32_t h) {
  if (cloud_hist_.image && cloud_hist_w_ == w && cloud_hist_h_ == h) return;
  retire_texture(&cloud_hist_);
  vk::Context& ctx = be_->context();
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = hdr_format_;
  ii.extent = {w, h, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  IGNIS_VK(vmaCreateImage(ctx.vma, &ii, &ac, &cloud_hist_.image, &cloud_hist_.alloc, nullptr));
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = cloud_hist_.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = hdr_format_;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  IGNIS_VK(vkCreateImageView(ctx.device, &vi, nullptr, &cloud_hist_.view));
  cloud_hist_w_ = w;
  cloud_hist_h_ = h;
  cloud_hist_valid_ = false;
}

// The sky, cloud and environment images are replaced while rendering (the sky's several times a second while its clock runs): the old image is freed
// once the frames in flight that may still sample it have retired, and its bindless slot likewise -- no wait for the GPU.
void VkSceneRenderer::retire_texture(GpuTexture* t) {
  if (!t->image) return;
  VmaAllocator vma = be_->context().vma;
  VkDevice dev = be_->context().device;
  const GpuTexture g = *t;
  be_->retire_later([vma, dev, g]() {
    if (g.view) vkDestroyImageView(dev, g.view, nullptr);
    vmaDestroyImage(vma, g.image, g.alloc);
  });
  *t = {};
}

void VkSceneRenderer::release_sky() {
  for (uint32_t* s : {&sky_view_slot_, &sky_aer_slot_}) {
    if (*s != ~0u) be_->bindless_remove_image(*s);
    *s = ~0u;
  }
  retire_texture(&sky_view_tex_);
  retire_texture(&sky_aer_tex_);
  sky_id_ = 0;
}

void VkSceneRenderer::release_gi() {
  for (uint32_t* s : {&gi_irr_slot_, &gi_dist_slot_}) {
    if (*s != ~0u) be_->bindless_remove_image(*s);
    *s = ~0u;
  }
  if (gi_irr_tex_.image) retire_texture(&gi_irr_tex_);
  if (gi_dist_tex_.image) retire_texture(&gi_dist_tex_);
  gi_id_ = 0;
}

void VkSceneRenderer::release_clouds() {
  if (cloud_slot_ != ~0u) be_->bindless_remove_image(cloud_slot_);
  cloud_slot_ = ~0u;
  retire_texture(&cloud_tex_);
  if (cloud_detail_slot_ != ~0u) be_->bindless_remove_image(cloud_detail_slot_);
  cloud_detail_slot_ = ~0u;
  if (cloud_detail_tex_.image) retire_texture(&cloud_detail_tex_);
  cloud_id_ = 0;
}

void VkSceneRenderer::release_env() {
  if (env_slot_ != ~0u) be_->bindless_remove_image(env_slot_);
  env_slot_ = ~0u;
  retire_texture(&env_tex_);
  env_id_ = 0;
}

// Push constants of shaders/cluster_cull.comp.
struct CullPush {
  uint32_t jobs, cmds, counts, job_count;
  uint32_t mode, n_cmds, pyr_slot, pyr_dims;
  float vp[16];
};
static_assert(sizeof(CullPush) == 96);

// Size of the GPU pyramid's level 0 (powers of two, so every level halves exactly) and its level count.
static void hiz_dims(uint32_t width, uint32_t height, uint32_t* pw, uint32_t* ph, uint32_t* levels) {
  auto half_pow2 = [](uint32_t n) { uint32_t p = 1; while (p < n) p <<= 1; return std::clamp(p / 2, 16u, 512u); };
  *pw = half_pow2(width);
  *ph = half_pow2(height);
  uint32_t l = 1;
  for (uint32_t m = std::max(*pw, *ph); m > 1; m >>= 1) ++l;
  *levels = l;
}

void VkSceneRenderer::release_clusters() {
  for (uint32_t* slot : {&cl_slot_jobs_, &cl_slot_cmds_, &cl_slot_counts_})
    if (*slot != ~0u) { be_->bindless_remove_buffer(*slot); *slot = ~0u; }
  for (BufferRef* b : {&cl_jobs_, &cl_cmds_, &cl_counts_})
    if (b->buffer) { be_->destroy_device_buffer(*b); *b = {}; }
  if (hiz_slot_ != ~0u) { be_->bindless_remove_buffer(hiz_slot_); hiz_slot_ = ~0u; }
  if (hiz_buf_.buffer) { be_->destroy_device_buffer(hiz_buf_); hiz_buf_ = {}; }
  if (hiz2_slot_ != ~0u) { be_->bindless_remove_buffer(hiz2_slot_); hiz2_slot_ = ~0u; }
  if (hiz2_buf_.buffer) { be_->destroy_device_buffer(hiz2_buf_); hiz2_buf_ = {}; }
  for (ShadowHiz& sh : hiz_sh_) {
    if (sh.slot != ~0u) be_->bindless_remove_buffer(sh.slot);
    if (sh.buf.buffer) be_->destroy_device_buffer(sh.buf);
  }
  hiz_sh_.clear();
  hiz_ready_ = false;
}

GpuCullReport VkSceneRenderer::cull_report() {
  GpuCullReport r;
  const std::vector<uint32_t> sel = cluster_selected();
  for (size_t i = 0; i < sel.size() && i < last_job_kind_.size(); ++i) {
    const uint8_t k = last_job_kind_[i];
    ++r.jobs[k];
    r.empty[k] += sel[i] == 0;
  }
  return r;
}

std::vector<uint32_t> VkSceneRenderer::cluster_selected() {
  be_->wait_idle();
  std::vector<uint32_t> out(cl_job_count_, 0);
  if (cl_readback_.ptr && cl_job_count_ && cl_readback_.size >= size_t(cl_job_count_) * 12) {
    const uint32_t* c = static_cast<const uint32_t*>(cl_readback_.ptr);
    for (uint32_t j = 0; j < cl_job_count_; ++j) out[j] = c[j] + c[2 * cl_job_count_ + j];
  }
  return out;
}

std::vector<uint32_t> VkSceneRenderer::cluster_late() {
  be_->wait_idle();
  std::vector<uint32_t> out(cl_job_count_, 0);
  if (cl_readback_.ptr && cl_job_count_ && cl_readback_.size >= size_t(cl_job_count_) * 12) {
    const uint32_t* c = static_cast<const uint32_t*>(cl_readback_.ptr);
    for (uint32_t j = 0; j < cl_job_count_; ++j) out[j] = c[2 * cl_job_count_ + j];
  }
  return out;
}

void VkSceneRenderer::release_content() {
  if (meshes_.empty() && textures_.empty()) return;
  be_->wait_idle();
  vk::Context& ctx = be_->context();
  for (GpuMesh& m : meshes_) {
    if (m.vertices.buffer) be_->destroy_device_buffer(m.vertices);
    if (m.indices.buffer) be_->destroy_device_buffer(m.indices);
    if (m.skin.buffer) be_->destroy_device_buffer(m.skin);
    if (m.slot_clusters != ~0u) be_->bindless_remove_buffer(m.slot_clusters);
    if (m.clusters.buffer) be_->destroy_device_buffer(m.clusters);
    for (uint32_t* slot : {&m.slot_dst, &m.slot_base, &m.slot_delta, &m.slot_w})
      if (*slot != ~0u) be_->bindless_remove_buffer(*slot);
    if (m.base.buffer) be_->destroy_device_buffer(m.base);
    if (m.deltas.buffer) be_->destroy_device_buffer(m.deltas);
    if (m.weights.buffer) be_->destroy_device_buffer(m.weights);
  }
  meshes_.clear();
  morph_pending_.clear();
  for (GpuTexture& t : textures_) {
    vkDestroyImageView(ctx.device, t.view, nullptr);
    vmaDestroyImage(ctx.vma, t.image, t.alloc);
  }
  textures_.clear();
  // the three white slots are kept: they belong to the renderer, not the content
  std::vector<uint32_t> keep(owned_slots_.begin(), owned_slots_.begin() + 3);
  for (size_t i = 3; i < owned_slots_.size(); ++i) be_->bindless_remove_image(owned_slots_[i]);
  owned_slots_ = keep;
  for (auto& s : slots_) s.clear();
}

void VkSceneRenderer::create_mesh_buffers(const MeshData& m, GpuMesh* out) {
  VulkanBackend& be = *be_;
  GpuMesh& g = *out;
  g.vcount = m.vertices.size(); g.icount = m.indices.size(); g.ccount = m.clusters.size(); g.layout_rev = m.layout_revision;
  if (!m.vertices.empty() && !m.indices.empty()) {
    const size_t vb = m.vertices.size() * sizeof(Vertex), ib = m.indices.size() * sizeof(uint32_t);
    ++up_meshes_;
    up_bytes_ += vb + ib + m.clusters.size() * sizeof(ClusterInfo) + m.skin.size() * sizeof(SkinVertex);
    g.vertices = be.create_device_buffer(vb, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | (m.morphs.empty() ? 0u : unsigned(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)));
    g.indices = be.create_device_buffer(ib, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    std::vector<UploadPart> parts{{g.vertices, m.vertices.data(), vb}, {g.indices, m.indices.data(), ib}};
    if (!m.clusters.empty()) {
      g.clusters = be.create_device_buffer(m.clusters.size() * sizeof(ClusterInfo), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
      parts.push_back({g.clusters, m.clusters.data(), m.clusters.size() * sizeof(ClusterInfo)});
      g.slot_clusters = be.bindless_add_buffer(g.clusters.buffer);
    }
    if (m.skin.size() == m.vertices.size()) {
      const size_t sb = m.skin.size() * sizeof(SkinVertex);
      g.skin = be.create_device_buffer(sb, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
      parts.push_back({g.skin, m.skin.data(), sb});
    }
    upload_buffers(be, parts);   // one submission for the whole mesh
  }
}

void VkSceneRenderer::sync() {
  if (!assets_) return;
  struct Timer {
    double* acc;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~Timer() { *acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
  } sync_timer{&sync_ms_};
  VulkanBackend& be = *be_;
  for (size_t i = meshes_.size(); i < assets_->meshes.size(); ++i) {
    const MeshData& m = assets_->meshes[i];
    GpuMesh g;
    create_mesh_buffers(m, &g);
    g.revision = m.morph_gpu ? m.revision - 1 : m.revision;  // (a GPU-morphed mesh still needs its first blend)
    meshes_.push_back(g);
  }
  for (size_t i = 0; i < meshes_.size() && i < assets_->meshes.size(); ++i) {  // morphed meshes
    const MeshData& m = assets_->meshes[i];
    GpuMesh& g = meshes_[i];
    if (g.revision == m.revision) continue;
    g.revision = m.revision;
    if (m.morph_gpu && gpu_morph() && !m.base.empty() && !m.morphs.empty()) {  // blended by a compute pass in the next frame
      if (g.base.buffer == VK_NULL_HANDLE) {
        const size_t nv = m.base.size(), nt = std::min<size_t>(m.morphs.size(), kMaxMorphTargets);
        std::vector<float> deltas(nt * nv * 6, 0.f);
        for (size_t t = 0; t < nt; ++t) {
          const MorphTargetData& mt = m.morphs[t];
          for (size_t v = 0; v < nv; ++v) {
            for (size_t a = 0; a < 3; ++a) {
              if (mt.dpos.size() == nv * 3) deltas[(t * nv + v) * 6 + a] = mt.dpos[v * 3 + a];
              if (mt.dnorm.size() == nv * 3) { deltas[(t * nv + v) * 6 + 3 + a] = mt.dnorm[v * 3 + a]; g.morph_flags |= 1u; }
            }
          }
        }
        const VkBufferUsageFlags su = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        g.base = be.create_device_buffer(nv * sizeof(Vertex), su);
        g.deltas = be.create_device_buffer(std::max<size_t>(deltas.size(), 1) * 4, su);
        g.weights = be.create_device_buffer(kMaxMorphTargets * 4, su);
        upload_buffer(be, g.base, m.base.data(), nv * sizeof(Vertex));
        upload_buffer(be, g.deltas, deltas.data(), deltas.size() * 4);
        g.slot_dst = be.bindless_add_buffer(g.vertices.buffer);
        g.slot_base = be.bindless_add_buffer(g.base.buffer);
        g.slot_delta = be.bindless_add_buffer(g.deltas.buffer);
        g.slot_w = be.bindless_add_buffer(g.weights.buffer);
        g.targets = uint32_t(nt);
      }
      g.pending_w = m.morph_applied;
      g.pending_w.resize(kMaxMorphTargets, 0.f);
      if (std::find(morph_pending_.begin(), morph_pending_.end(), uint32_t(i)) == morph_pending_.end()) morph_pending_.push_back(uint32_t(i));
    } else if (m.vertices.size() != g.vcount || m.indices.size() != g.icount || m.clusters.size() != g.ccount || m.layout_revision != g.layout_rev) {  // the mesh was rebuilt (re-clustered): new buffers
      if (g.vertices.buffer) be.retire_device_buffer(g.vertices);   // freed once the frames in flight are done with them: no GPU idle for a streamed mesh
      if (g.indices.buffer) be.retire_device_buffer(g.indices);
      if (g.skin.buffer) be.retire_device_buffer(g.skin);
      if (g.slot_clusters != ~0u) be.bindless_remove_buffer(g.slot_clusters);
      if (g.clusters.buffer) be.retire_device_buffer(g.clusters);
      g.vertices = g.indices = g.skin = g.clusters = {};
      g.slot_clusters = ~0u;
      create_mesh_buffers(m, &g);
    } else if (g.vertices.buffer && !m.vertices.empty()) {  // CPU morphing: same buffer, new vertices (the upload waits for the GPU)
      if (g.slot_dst == ~0u && g.vertices.size == m.vertices.size() * sizeof(Vertex)) {
        // a fresh buffer instead of overwriting one that frames in flight may be reading; the old one is retired
        BufferRef nv = be.create_device_buffer(g.vertices.size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | (m.morphs.empty() ? 0u : unsigned(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)));
        upload_buffer(be, nv, m.vertices.data(), m.vertices.size() * sizeof(Vertex));
        be.retire_device_buffer(g.vertices);
        g.vertices = nv;
      } else {
        vkQueueWaitIdle(be.context().queue);  // frames in flight may still be reading the old vertices
        upload_buffer(be, g.vertices, m.vertices.data(), m.vertices.size() * sizeof(Vertex));
      }
    }
  }
  for (size_t i = 0; i < textures_.size() && i < assets_->textures.size(); ++i) {  // textures rewritten in place (TextureData::revision, e.g. a painted terrain): upload again
    const TextureData& td = assets_->textures[i];
    if (td.revision == textures_[i].revision || td.mips.empty()) continue;
    for (auto& per_wrap : slots_)
      if (i < per_wrap.size() && per_wrap[i] != kNone) {
        be.bindless_remove_image(per_wrap[i]);
        owned_slots_.erase(std::remove(owned_slots_.begin(), owned_slots_.end(), per_wrap[i]), owned_slots_.end());
        per_wrap[i] = kNone;
      }
    {  // frames in flight may still sample the old image: free it after they retire (no GPU idle)
      vk::Context& ctx = be.context();
      const GpuTexture old = textures_[i];
      be.retire_later([&ctx, old] {
        vkDestroyImageView(ctx.device, old.view, nullptr);
        vmaDestroyImage(ctx.vma, old.image, old.alloc);
      });
    }
    textures_[i] = upload_texture(td);
    textures_[i].revision = td.revision;
  }
  for (size_t i = textures_.size(); i < assets_->textures.size(); ++i) {
    textures_.push_back(upload_texture(assets_->textures[i]));
    textures_.back().revision = assets_->textures[i].revision;
  }
  for (int w = 0; w < 3; ++w) slots_[w].resize(assets_->textures.size(), kNone);
  for (const MaterialData& m : assets_->materials)
    for (int t : {m.texture, m.mr_texture, m.normal_texture, m.occlusion_texture, m.emissive_texture}) {
      if (t < 0 || size_t(t) >= textures_.size()) continue;
      uint32_t& slot = slots_[int(m.wrap)][size_t(t)];
      if (slot == kNone) {
        slot = be.bindless_add_image(textures_[size_t(t)].view, samplers_[int(m.wrap)]);
        owned_slots_.push_back(slot);
      }
    }
  for (const MaterialData& m : assets_->materials) {  // the detail pattern tiles, its weights do not: their samplers do not depend on the material's wrap mode
    const int ts[19] = {m.detail_texture, m.splat_texture, m.splat_texture2, m.layers[0].albedo, m.layers[0].normal, m.layers[1].albedo, m.layers[1].normal,
                        m.layers[2].albedo, m.layers[2].normal, m.layers[3].albedo, m.layers[3].normal, m.layers[4].albedo, m.layers[4].normal,
                        m.layers[5].albedo, m.layers[5].normal, m.layers[6].albedo, m.layers[6].normal, m.layers[7].albedo, m.layers[7].normal};
    for (int k = 0; k < 19; ++k) {
      const int t = ts[k];
      if (t < 0 || size_t(t) >= textures_.size()) continue;
      const int w = k == 1 || k == 2 ? int(WrapMode::Clamp) : int(WrapMode::Repeat);   // the weights do not tile; patterns and layers do
      uint32_t& slot = slots_[w][size_t(t)];
      if (slot == kNone) {
        slot = be.bindless_add_image(textures_[size_t(t)].view, samplers_[w]);
        owned_slots_.push_back(slot);
      }
    }
  }
}

VkSceneRenderer::GpuTexture VkSceneRenderer::upload_texture(const TextureData& tex) {
  VulkanBackend& be = *be_;
  if (tex.mips.empty() || tex.width == 0 || tex.height == 0) throw std::runtime_error("empty texture");
  vk::Context& ctx = be.context();
  TextureData decoded;  // block-compressed texture on a device without BC support: upload it decoded
  if (is_block_compressed(tex.format) && !ctx.bc_supported) decoded = decode_bc_texture(tex);
  const TextureData& t = decoded.mips.empty() ? tex : decoded;
  auto vk_format = [&]() -> VkFormat {
    switch (t.format) {
      case TextureFormat::BC1: return t.srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
      case TextureFormat::BC3: return t.srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
      case TextureFormat::BC4: return VK_FORMAT_BC4_UNORM_BLOCK;
      case TextureFormat::BC5: return VK_FORMAT_BC5_UNORM_BLOCK;
      case TextureFormat::BC7: return t.srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
      case TextureFormat::RGBA8: break;
    }
    return t.half_float ? VK_FORMAT_R16G16B16A16_SFLOAT : (t.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM);
  };
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = vk_format();
  ii.extent = {t.width, t.height, 1};
  ii.mipLevels = uint32_t(t.mips.size());
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  GpuTexture g;
  IGNIS_VK(vmaCreateImage(ctx.vma, &ii, &ac, &g.image, &g.alloc, nullptr));

  std::vector<uint8_t> all;
  std::vector<VkBufferImageCopy> regions;
  for (size_t m = 0; m < t.mips.size(); ++m) {
    VkBufferImageCopy r{};
    r.bufferOffset = all.size();
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, uint32_t(m), 0, 1};
    r.imageExtent = {t.mip_width(m), t.mip_height(m), 1};
    regions.push_back(r);
    all.insert(all.end(), t.mips[m].begin(), t.mips[m].end());
  }
  Staging st = make_staging(ctx.vma, all.data(), all.size());
  be.submit_async([&](VkCommandBuffer cb) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.image = g.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    b.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &di);
    vkCmdCopyBufferToImage(cb, st.buffer, g.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, uint32_t(regions.size()), regions.data());
    b.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cb, &di);
  }, [&be, st] { vmaDestroyBuffer(be.context().vma, st.buffer, st.alloc); });

  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = g.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = ii.format;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, ii.mipLevels, 0, 1};
  IGNIS_VK(vkCreateImageView(ctx.device, &vi, nullptr, &g.view));
  return g;
}

uint32_t VkSceneRenderer::texture_slot(const MaterialData& m, int texture) const {
  const int w = int(m.wrap);
  if (texture >= 0 && size_t(texture) < slots_[w].size() && slots_[w][size_t(texture)] != kNone) return slots_[w][size_t(texture)];
  return white_slot_[w];
}

VkDescriptorSet VkSceneRenderer::upload_block(const std::vector<float>& data) {
  vk::Context& ctx = be_->context();
  BlockBuf& b = blocks_[block_next_++ % kBlockRing];
  const size_t bytes = data.size() * sizeof(float);
  if (b.capacity < bytes) {
    if (b.buffer) be_->retire_later([&ctx, buf = b.buffer, al = b.alloc] { vmaDestroyBuffer(ctx.vma, buf, al); });   // frames in flight may still read it
    size_t cap = std::max<size_t>(b.capacity * 2, 64 * 1024);
    while (cap < bytes) cap *= 2;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = cap;
    bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    IGNIS_VK(vmaCreateBuffer(ctx.vma, &bi, &ac, &b.buffer, &b.alloc, &info));
    b.ptr = info.pMappedData;
    b.capacity = cap;
    VkDescriptorBufferInfo dbi{b.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = b.set;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
  }
  std::memcpy(b.ptr, data.data(), bytes);
  vmaFlushAllocation(ctx.vma, b.alloc, 0, VK_WHOLE_SIZE);
  return b.set;
}

void VkSceneRenderer::release_gpu_set(GpuSet& s) {
  for (GpuEmitter& e : s.em) {
    if (e.slot_state != ~0u) be_->bindless_remove_buffer(e.slot_state);
    if (e.slot_inst != ~0u) be_->bindless_remove_buffer(e.slot_inst);
    if (e.state.buffer) be_->destroy_device_buffer(e.state);
    if (e.inst.buffer) be_->destroy_device_buffer(e.inst);
    e = GpuEmitter{};
  }
  s.em.clear();
}

bool VkSceneRenderer::particle_state(uint64_t key, uint32_t emitter, std::vector<float>* words) {
  auto it = gpu_sets_.find(key);
  if (it == gpu_sets_.end() || emitter >= it->second.em.size() || !it->second.em[emitter].readback.ptr) return false;
  be_->wait_idle();
  const GpuEmitter& e = it->second.em[emitter];
  words->resize(size_t(e.capacity) * gpu_particles::kStateWords);
  std::memcpy(words->data(), e.readback.ptr, words->size() * sizeof(float));
  return true;
}

VkBuffer VkSceneRenderer::upload_particles(const std::vector<ParticleInstance>& inst) {
  vk::Context& ctx = be_->context();
  ParticleBuf& b = particle_bufs_[particle_next_++ % 4];
  const size_t bytes = inst.size() * sizeof(ParticleInstance);
  if (b.capacity < bytes) {
    if (b.buffer) be_->retire_later([&ctx, buf = b.buffer, al = b.alloc] { vmaDestroyBuffer(ctx.vma, buf, al); });
    size_t cap = std::max<size_t>(b.capacity * 2, 256 * 1024);
    while (cap < bytes) cap *= 2;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = cap;
    bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    IGNIS_VK(vmaCreateBuffer(ctx.vma, &bi, &ac, &b.buffer, &b.alloc, &info));
    b.ptr = info.pMappedData;
    b.capacity = cap;
  }
  std::memcpy(b.ptr, inst.data(), bytes);
  vmaFlushAllocation(ctx.vma, b.alloc, 0, VK_WHOLE_SIZE);
  return b.buffer;
}

void VkSceneRenderer::make_pipelines() {
  VulkanBackend& be = *be_;
  shader_gen_ = be.shaders().generation();
  VkDevice dev = be.device();
  VkShaderModule vs = be.create_shader_module(be.shaders().get("mesh.vert"));
  VkShaderModule fs = be.create_shader_module(be.shaders().get("mesh.frag"));
  VkShaderModule svs = be.create_shader_module(be.shaders().get("shadow.vert"));
  VkShaderModule sfs = be.create_shader_module(be.shaders().get("shadow.frag"));
  VkShaderModule skin_vs = be.create_shader_module(be.shaders().get("mesh_skin.vert"));
  VkShaderModule skin_svs = be.create_shader_module(be.shaders().get("shadow_skin.vert"));
  mesh_vs_ = vs; mesh_skin_vs_ = skin_vs; shadow_vs_ = svs; shadow_skin_vs_ = skin_svs;   // material graphs reuse the vertex stages
  if (!block_layout_) {   // layouts, the descriptor pool and sets: once (reload_shaders() only rebuilds pipelines)
    VkDescriptorSetLayoutBinding sb{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sl.bindingCount = 1;
    sl.pBindings = &sb;
    IGNIS_VK(vkCreateDescriptorSetLayout(dev, &sl, nullptr, &block_layout_));
    be.defer_destroy([l = block_layout_](VkDevice d) { vkDestroyDescriptorSetLayout(d, l, nullptr); });
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBlockRing};
    VkDescriptorPoolCreateInfo pc{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pc.maxSets = kBlockRing;
    pc.poolSizeCount = 1;
    pc.pPoolSizes = &ps;
    IGNIS_VK(vkCreateDescriptorPool(dev, &pc, nullptr, &block_pool_));
    for (BlockBuf& b : blocks_) {
      VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
      ai.descriptorPool = block_pool_;
      ai.descriptorSetCount = 1;
      ai.pSetLayouts = &block_layout_;
      IGNIS_VK(vkAllocateDescriptorSets(dev, &ai, &b.set));
    }
  }
  VkDescriptorSetLayout bl = be.bindless_layout();
  VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PrepassConstants)};  // DrawConstants and PostConstants use the first 96 bytes
  VkPipelineLayoutCreateInfo plc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  VkDescriptorSetLayout sets[2] = {bl, block_layout_};
  plc.setLayoutCount = 2;
  plc.pSetLayouts = sets;
  plc.pushConstantRangeCount = 1;
  plc.pPushConstantRanges = &pcr;
  if (!layout_) {
    IGNIS_VK(vkCreatePipelineLayout(dev, &plc, nullptr, &layout_));
    be.defer_destroy([l = layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); });
  }
  {  // morph targets on the GPU: a compute pass at the start of the frame writes into the vertex buffers (see sync())
    VkPushConstantRange mpc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 7 * 4};
    VkPipelineLayoutCreateInfo mlc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    mlc.setLayoutCount = 1;
    mlc.pSetLayouts = &bl;
    mlc.pushConstantRangeCount = 1;
    mlc.pPushConstantRanges = &mpc;
    if (!morph_layout_) IGNIS_VK(vkCreatePipelineLayout(dev, &mlc, nullptr, &morph_layout_));
    VkShaderModule cs = be.create_shader_module(be.shaders().get("morph.comp"));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
    ci.layout = morph_layout_;
    IGNIS_VK(vkCreateComputePipelines(dev, be.pipeline_cache(), 1, &ci, nullptr, &morph_pipeline_));
    be.defer_destroy([p = morph_pipeline_](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
    if (!morph_layout_owned_) { morph_layout_owned_ = true; be.defer_destroy([l = morph_layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); }); }
  }
  {  // GPU particle simulation (shaders/particle_sim.comp): one compute pipeline, three modes picked by a push constant
    VkPushConstantRange ppc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 * 4};
    VkPipelineLayoutCreateInfo plc2{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plc2.setLayoutCount = 1;
    plc2.pSetLayouts = &bl;
    plc2.pushConstantRangeCount = 1;
    plc2.pPushConstantRanges = &ppc;
    if (!psim_layout_) IGNIS_VK(vkCreatePipelineLayout(dev, &plc2, nullptr, &psim_layout_));
    VkShaderModule cs = be.create_shader_module(be.shaders().get("particle_sim.comp"));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
    ci.layout = psim_layout_;
    IGNIS_VK(vkCreateComputePipelines(dev, be.pipeline_cache(), 1, &ci, nullptr, &psim_pipeline_));
    be.defer_destroy([p = psim_pipeline_](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
    if (!psim_layout_owned_) { psim_layout_owned_ = true; be.defer_destroy([l = psim_layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); }); }
  }
  if (be.context().indirect_count_supported) {  // GPU cluster selection (shaders/cluster_cull.comp)
    VkPushConstantRange cpc{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CullPush)};
    VkPipelineLayoutCreateInfo clc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    clc.setLayoutCount = 1;
    clc.pSetLayouts = &bl;
    clc.pushConstantRangeCount = 1;
    clc.pPushConstantRanges = &cpc;
    if (!cull_layout_) IGNIS_VK(vkCreatePipelineLayout(dev, &clc, nullptr, &cull_layout_));
    VkShaderModule cs = be.create_shader_module(be.shaders().get("cluster_cull.comp"));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
    ci.layout = cull_layout_;
    IGNIS_VK(vkCreateComputePipelines(dev, be.pipeline_cache(), 1, &ci, nullptr, &cull_pipeline_));
    be.defer_destroy([p = cull_pipeline_](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
    if (!cull_layout_owned_) { cull_layout_owned_ = true; be.defer_destroy([l = cull_layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); }); }
    VkPushConstantRange hpc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 11 * 4};  // GPU Hi-Z build (shaders/hiz_build.comp)
    VkPipelineLayoutCreateInfo hlc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    hlc.setLayoutCount = 1;
    hlc.pSetLayouts = &bl;
    hlc.pushConstantRangeCount = 1;
    hlc.pPushConstantRanges = &hpc;
    if (!hiz_layout_) IGNIS_VK(vkCreatePipelineLayout(dev, &hlc, nullptr, &hiz_layout_));
    VkShaderModule hs = be.create_shader_module(be.shaders().get("hiz_build.comp"));
    VkComputePipelineCreateInfo hci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    hci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, hs, "main", nullptr};
    hci.layout = hiz_layout_;
    IGNIS_VK(vkCreateComputePipelines(dev, be.pipeline_cache(), 1, &hci, nullptr, &hiz_pipeline_));
    be.defer_destroy([p = hiz_pipeline_](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
    if (!hiz_layout_owned_) { hiz_layout_owned_ = true; be.defer_destroy([l = hiz_layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); }); }
  }
  for (int blend = 0; blend < 2; ++blend)
    for (int dbl = 0; dbl < 2; ++dbl)
      pipelines_[blend][dbl] = make_pipeline(be, vs, fs, layout_, hdr_format_, depth_format_, true, blend != 0,
                                             dbl ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT);

  {
    VkShaderModule kvs = be.create_shader_module(be.shaders().get("sky.vert"));
    VkShaderModule kfs = be.create_shader_module(be.shaders().get("sky.frag"));
    sky_pipeline_ = make_pipeline(be, kvs, kfs, layout_, hdr_format_, depth_format_, false, false, VK_CULL_MODE_NONE, VK_COMPARE_OP_LESS_OR_EQUAL, false);
    VkShaderModule cfs = be.create_shader_module(be.shaders().get("sky_clouds.frag"));
    cloud_pipeline_ = make_pipeline(be, kvs, cfs, layout_, hdr_format_, VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  }
  shadow_pipeline_ = make_pipeline(be, svs, sfs, layout_, VK_FORMAT_R32_SFLOAT, depth_format_, true, false, VK_CULL_MODE_NONE);
  shadow_skin_pipeline_ = make_pipeline(be, skin_svs, sfs, layout_, VK_FORMAT_R32_SFLOAT, depth_format_, true, false, VK_CULL_MODE_NONE, VK_COMPARE_OP_LESS, true, true);
  for (int blend = 0; blend < 2; ++blend)
    for (int dbl = 0; dbl < 2; ++dbl)
      skin_pipelines_[blend][dbl] = make_pipeline(be, skin_vs, fs, layout_, hdr_format_, depth_format_, true, blend != 0,
                                                  dbl ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT, VK_COMPARE_OP_LESS, true, true);

  {  // particles: per-instance vertex input (ParticleInstance), blended, depth-tested without writing
    VkShaderModule pvs = be.create_shader_module(be.shaders().get("particle.vert"));
    VkShaderModule pfs = be.create_shader_module(be.shaders().get("particle.frag"));
    VkVertexInputBindingDescription pb{0, sizeof(ParticleInstance), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription pa[4] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, pos)},
                                               {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, color)},
                                               {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, vel)},
                                               {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleInstance, frame)}};
    VkPipelineVertexInputStateCreateInfo pv{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    pv.vertexBindingDescriptionCount = 1;
    pv.pVertexBindingDescriptions = &pb;
    pv.vertexAttributeDescriptionCount = 4;
    pv.pVertexAttributeDescriptions = pa;
    for (int k = 0; k < 3; ++k)
      particle_pipelines_[k] = make_pipeline(be, pvs, pfs, layout_, hdr_format_, depth_format_, false, true, VK_CULL_MODE_NONE, VK_COMPARE_OP_LESS_OR_EQUAL,
                                             false, false, &pv, k);
  }

  tone_vs_ = be.create_shader_module(be.shaders().get("fullscreen.vert"));
  tone_fs_ = be.create_shader_module(be.shaders().get("post_tonemap.frag"));
  prepass_vs_ = be.create_shader_module(be.shaders().get("prepass.vert"));
  prepass_skin_vs_ = be.create_shader_module(be.shaders().get("prepass_skin.vert"));
  prepass_pipeline_ = make_pipeline(be, prepass_vs_,
                                    be.create_shader_module(be.shaders().get("prepass.frag")), layout_, VK_FORMAT_R32G32B32A32_SFLOAT,
                                    depth_format_, true, false, VK_CULL_MODE_NONE);
  prepass_skin_pipeline_ = make_pipeline(be, prepass_skin_vs_,
                                         be.create_shader_module(be.shaders().get("prepass.frag")), layout_, VK_FORMAT_R32G32B32A32_SFLOAT,
                                         depth_format_, true, false, VK_CULL_MODE_NONE, VK_COMPARE_OP_LESS, true, true);
  ssao_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("ssao.frag")), layout_, VK_FORMAT_R32_SFLOAT,
                                 VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  blur_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("ssao_blur.frag")), layout_, VK_FORMAT_R32_SFLOAT,
                                 VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  taa_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("taa.frag")), layout_, hdr_format_,
                                VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  dof_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("dof.frag")), layout_, hdr_format_,
                                VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  shafts_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("shafts.frag")), layout_, hdr_format_,
                                   VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  bloom_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("bloom.frag")), layout_, hdr_format_,
                                  VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  ae_lum_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("exposure_lum.frag")), layout_,
                                  VK_FORMAT_R32_SFLOAT, VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  ae_adapt_pipeline_ = make_pipeline(be, tone_vs_, be.create_shader_module(be.shaders().get("exposure_adapt.frag")), layout_,
                                    VK_FORMAT_R32_SFLOAT, VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  tonemap_pipeline(be.backbuffer_format_hint());
}

void VkSceneRenderer::reload_shaders() {
  if (shader_gen_ == be_->shaders().generation()) return;
  be_->wait_idle();   // the old pipelines may be in flight; they are destroyed with the backend (a reload is a development action)
  tone_pipes_.clear();
  make_pipelines();
}

uint32_t VkSceneRenderer::material_graph_pipelines() const {
  uint32_t n = 0;
  for (const GraphPipes& g : graph_pipes_) n += g.ok;
  return n;
}

void VkSceneRenderer::update_graphs() {
  if (!assets_) return;
  VulkanBackend& be = *be_;
  ShaderLibrary& lib = be.shaders();
  if (graph_shader_gen_ != lib.generation()) {   // the engine's shaders changed (hot reload): every graph is rebuilt on them
    for (GraphPipes& g : graph_pipes_) g = GraphPipes{};
    graph_shader_gen_ = lib.generation();
  }
  const std::vector<MaterialGraphAsset>& graphs = assets_->material_graphs;
  graph_pipes_.resize(graphs.size());
  for (size_t i = 0; i < graphs.size(); ++i) {
    const MaterialGraphAsset& ga = graphs[i];
    GraphPipes& gp = graph_pipes_[i];
    const uint64_t want = ga.compiled.ok ? ga.compiled.hash : 0;
    if (gp.hash == want) continue;   // built (or failed) for this code already
    gp = GraphPipes{};
    gp.hash = want;
    if (!want) continue;
    auto fail = [&](const std::string& why) { graph_log_ += "material graph " + ga.name + ": " + why + "\n"; };
    const ShaderResult fs = lib.compile_graph(ga.compiled, "mesh.frag");
    if (!fs.ok) { fail(fs.log); continue; }
    try {
      VkShaderModule fm = be.create_shader_module(ShaderCode{fs.code.data(), fs.code.size()});
      for (int blend = 0; blend < 2; ++blend)
        for (int dbl = 0; dbl < 2; ++dbl) {
          const VkCullModeFlags cull = dbl ? VK_CULL_MODE_NONE : VK_CULL_MODE_BACK_BIT;
          gp.main[blend][dbl] = make_pipeline(be, mesh_vs_, fm, layout_, hdr_format_, depth_format_, true, blend != 0, cull);
          gp.skin[blend][dbl] = make_pipeline(be, mesh_skin_vs_, fm, layout_, hdr_format_, depth_format_, true, blend != 0, cull, VK_COMPARE_OP_LESS, true, true);
        }
      if (ga.compiled.usage.opacity) {   // cut-out graphs: the depth passes test the graph's Opacity too
        const ShaderResult sfs = lib.compile_graph(ga.compiled, "shadow.frag"), pfs = lib.compile_graph(ga.compiled, "prepass.frag");
        if (!sfs.ok || !pfs.ok) { fail(sfs.ok ? pfs.log : sfs.log); gp = GraphPipes{}; gp.hash = want; continue; }
        VkShaderModule sm = be.create_shader_module(ShaderCode{sfs.code.data(), sfs.code.size()});
        VkShaderModule pm = be.create_shader_module(ShaderCode{pfs.code.data(), pfs.code.size()});
        gp.shadow = make_pipeline(be, shadow_vs_, sm, layout_, VK_FORMAT_R32_SFLOAT, depth_format_, true, false, VK_CULL_MODE_NONE);
        gp.shadow_skin = make_pipeline(be, shadow_skin_vs_, sm, layout_, VK_FORMAT_R32_SFLOAT, depth_format_, true, false, VK_CULL_MODE_NONE, VK_COMPARE_OP_LESS, true, true);
        gp.prepass = make_pipeline(be, prepass_vs_, pm, layout_, VK_FORMAT_R32G32B32A32_SFLOAT, depth_format_, true, false, VK_CULL_MODE_NONE);
        gp.prepass_skin = make_pipeline(be, prepass_skin_vs_, pm, layout_, VK_FORMAT_R32G32B32A32_SFLOAT, depth_format_, true, false, VK_CULL_MODE_NONE,
                                        VK_COMPARE_OP_LESS, true, true);
      }
      gp.ok = true;
      ++graph_builds_;
    } catch (const std::exception& e) {
      fail(e.what());
      gp = GraphPipes{};
      gp.hash = want;
    }
  }
}

VkPipeline VkSceneRenderer::tonemap_pipeline(VkFormat fmt) {
  auto it = tone_pipes_.find(fmt);
  if (it != tone_pipes_.end()) return it->second;
  VkPipeline p = make_pipeline(*be_, tone_vs_, tone_fs_, layout_, fmt, VK_FORMAT_UNDEFINED, false, false, VK_CULL_MODE_NONE);
  tone_pipes_[fmt] = p;
  return p;
}

SceneRenderStats VkSceneRenderer::render(VulkanBackend& be, World& world, Entity camera, const float clear[3]) {
  SceneRenderOptions opt;
  if (clear)
    for (int i = 0; i < 3; ++i) opt.clear_color[i] = clear[i];
  return render(be, world, camera, opt);
}

SceneRenderStats VkSceneRenderer::render(VulkanBackend& be, World& world, Entity camera, const SceneRenderOptions& options) {
  const float aspect = float(be.width()) / float(std::max(be.height(), 1u));
  ViewSpec view;
  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  SceneRenderOptions opt = options;
  opt.draw_scene = view_from_camera(world, camera, aspect, &view);  // no usable camera: just the cleared background
  SceneRenderStats stats = add_passes(g, world, view, bb, be.width(), be.height(), opt);
  be.bind_backbuffer(bb);
  CompiledGraph plan = g.compile();
  g.execute(plan, be);
  return stats;
}

SceneRenderStats VkSceneRenderer::add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle target, uint32_t width,
                                             uint32_t height, const SceneRenderOptions& opt) {
  update_graphs();
  struct FrameState {
    DrawList dl;
    std::vector<SceneLight> lights;
    std::vector<std::vector<DrawItem>> tile_casters;  // per shadow-atlas tile
    Environment env;
    ShadowSetup shadow;
    uint32_t shadow_slot = ~0u;
    uint32_t env_slot = ~0u;
    uint32_t ao_slot = ~0u;
    bool hiz_use = false;                // the cluster jobs test against the GPU pyramid
    bool two_phase = false;              // late re-test of the clusters only the old pyramid hid (SceneRenderOptions::hiz_two_phase)
    Mat4 unjit_vp, prev_vp;  // TAA: this and the previous frame's view-projection without jitter
    SkinPalette palette;     // joint matrices of the skins in use
    std::vector<uint32_t> transient_slots;  // bindless slots added this frame; freed together once the last pass has recorded
    VkDescriptorSet block = VK_NULL_HANDLE;
    ParticleFrame particles;
    WindFrame wind;
    float time = 0.f;   // SceneRenderOptions::time
    SkyFrame sky;   // valid when has_sky (its table pointers are not used after the upload)
    bool has_sky = false;
    GiFrame gi;     // valid when has_gi (its atlas pointers are cleared after the upload)
    bool has_gi = false;
    std::vector<MaterialData> extra_materials;  // tinted copies of materials made for mesh particles (indices follow the assets')
    struct GpuJob {
      GpuEmitter* em;
      const GpuEmitterRun* run;
      uint32_t base;   // float offset of the run's data in the frame's upload
      bool clear;      // zero the state before the steps (new buffers, play())
    };
    std::vector<GpuJob> gpu_jobs;
    VkBuffer gpu_upload = VK_NULL_HANDLE;
    size_t gpu_upload_bytes = 0;
    // GPU cluster culling: one job per (clustered draw, view); draws find theirs by the DrawItem's address (the lists are not modified after this point)
    std::unordered_map<const DrawItem*, uint32_t> cl_job_of;
    std::vector<float> cl_data;          // 72 floats per job, then the depth pyramid (see shaders/cluster_cull.comp)
    std::vector<uint32_t> cl_cmd_base;   // per job: first command of its slice
    uint32_t cl_commands = 0;
    std::vector<uint8_t> job_kind;   // GpuCullReport kind per job
    uint32_t first_item_job = 0, item_jobs = 0;   // whole-item occlusion jobs (non-clustered submeshes), the last jobs
    VkBuffer cl_upload = VK_NULL_HANDLE;
  };
  auto st = std::make_shared<FrameState>();
  st->env = opt.env;
  const bool scene = assets_ && opt.draw_scene;
  if (scene && opt.particles) st->particles = *opt.particles;
  if (scene && opt.wind) st->wind = *opt.wind;
  st->time = opt.time;
  if (scene && !st->particles.gpu.empty()) {  // GPU particles: make sure every emitter has its buffers and gather this frame's data into one upload
    using namespace gpu_particles;
    ++gpu_frame_;
    size_t total = 0;
    for (const GpuParticleSet& set : st->particles.gpu)
      for (const GpuEmitterRun& run : set.emitters) total += run.data.size();
    GpuUpload& up = gpu_upload_[gpu_upload_next_++ % 4];
    const size_t bytes = std::max<size_t>(total * sizeof(float), 4);
    if (up.capacity < bytes) {
      vk::Context& ctx = be_->context();
      if (up.buffer) be_->retire_later([&ctx, buf = up.buffer, al = up.alloc] { vmaDestroyBuffer(ctx.vma, buf, al); });
      size_t cap = std::max<size_t>(up.capacity * 2, 256 * 1024);
      while (cap < bytes) cap *= 2;
      VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      bi.size = cap;
      bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      VmaAllocationCreateInfo ac{};
      ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
      ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
      VmaAllocationInfo info{};
      IGNIS_VK(vmaCreateBuffer(ctx.vma, &bi, &ac, &up.buffer, &up.alloc, &info));
      up.ptr = info.pMappedData;
      up.capacity = cap;
    }
    if (gpu_data_.size < bytes) {  // the device-side copy of the upload
      if (gpu_data_slot_ != ~0u) be_->bindless_remove_buffer(gpu_data_slot_);
      if (gpu_data_.buffer) be_->retire_device_buffer(gpu_data_);
      size_t cap = std::max<size_t>(gpu_data_.size * 2, 256 * 1024);
      while (cap < bytes) cap *= 2;
      gpu_data_ = be_->create_device_buffer(cap, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
      gpu_data_slot_ = be_->bindless_add_buffer(gpu_data_.buffer);
    }
    uint32_t base = 0;
    for (const GpuParticleSet& set : st->particles.gpu) {
      GpuSet& gs = gpu_sets_[set.key];
      gs.last_frame = gpu_frame_;
      if (gs.em.size() != set.emitters.size()) {
        release_gpu_set(gs);
        gs.em.resize(set.emitters.size());
      }
      for (size_t i = 0; i < set.emitters.size(); ++i) {
        const GpuEmitterRun& run = set.emitters[i];
        GpuEmitter& e = gs.em[i];
        bool fresh = false;
        if (e.capacity != run.capacity) {
          if (e.slot_state != ~0u) be_->bindless_remove_buffer(e.slot_state);
          if (e.slot_inst != ~0u) be_->bindless_remove_buffer(e.slot_inst);
          if (e.state.buffer) be_->destroy_device_buffer(e.state);
          if (e.inst.buffer) be_->destroy_device_buffer(e.inst);
          e.state = be_->create_device_buffer(VkDeviceSize(run.capacity) * kStateWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
          e.inst = be_->create_device_buffer(VkDeviceSize(run.capacity) * kInstanceWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
          e.slot_state = be_->bindless_add_buffer(e.state.buffer);
          e.slot_inst = be_->bindless_add_buffer(e.inst.buffer);
          e.capacity = run.capacity;
          fresh = true;
        }
        if (gpu_readback_ && !e.readback.ptr) e.readback = be_->create_host_buffer(VkDeviceSize(run.capacity) * kStateWords * 4);
        std::memcpy(static_cast<float*>(up.ptr) + base, run.data.data(), run.data.size() * sizeof(float));
        st->gpu_jobs.push_back({&e, &run, base, set.reset || fresh});
        base += uint32_t(run.data.size());
      }
    }
    vmaFlushAllocation(be_->context().vma, up.alloc, 0, VK_WHOLE_SIZE);
    st->gpu_upload = up.buffer;
    st->gpu_upload_bytes = size_t(base) * sizeof(float);
    for (auto it = gpu_sets_.begin(); it != gpu_sets_.end();) {  // effects that stopped appearing
      if (it->second.last_frame + 4 < gpu_frame_) {
        be_->wait_idle();
        release_gpu_set(it->second);
        it = gpu_sets_.erase(it);
      } else ++it;
    }
  }
  Mat4 unjit_vp{};
  uint32_t occluded = 0, lod_draws = 0;
  uint32_t hiz_pw = 0, hiz_ph = 0, hiz_pl = 0;
  // HDR environment: (re)upload when the map changed
  if (opt.env.map && opt.env.map->id != env_id_) {
    release_env();
    env_tex_ = upload_texture(opt.env.map->texture);
    env_slot_ = be_->bindless_add_image(env_tex_.view, samplers_[0]);  // repeat: the map wraps horizontally
    env_id_ = opt.env.map->id;
  } else if (!opt.env.map && env_tex_.image) {
    release_env();
  }
  st->env_slot = opt.env.map ? env_slot_ : ~0u;
  // physical sky: (re)upload its tables when they changed
  if (opt.sky && opt.sky->view_lut && opt.sky->aerial_lut && opt.sky->lut_id != sky_id_) {
    release_sky();
    sky_view_tex_ = upload_texture(*opt.sky->view_lut);
    sky_view_slot_ = be_->bindless_add_image(sky_view_tex_.view, samplers_[0]);   // repeat: azimuth wraps
    sky_aer_tex_ = upload_texture(*opt.sky->aerial_lut);
    sky_aer_slot_ = be_->bindless_add_image(sky_aer_tex_.view, samplers_[1]);     // clamp
    sky_id_ = opt.sky->lut_id;
  } else if (!opt.sky && sky_view_tex_.image) {
    release_sky();
  }
  if (opt.sky && opt.sky->cloud_noise && opt.sky->cloud_noise_id != cloud_id_) {
    release_clouds();
    cloud_tex_ = upload_texture(*opt.sky->cloud_noise);
    cloud_slot_ = be_->bindless_add_image(cloud_tex_.view, samplers_[0]);   // repeat: the pattern tiles
    if (opt.sky->cloud_detail) {   // the 3D atlas wraps by its borders: clamp keeps the slices apart
      cloud_detail_tex_ = upload_texture(*opt.sky->cloud_detail);
      cloud_detail_slot_ = be_->bindless_add_image(cloud_detail_tex_.view, samplers_[1]);
    }
    cloud_id_ = opt.sky->cloud_noise_id;
  }
  // Lumina GI: (re)upload the probe atlases when they changed
  if (opt.gi && opt.gi->irradiance && opt.gi->distance && opt.gi->id != gi_id_) {
    release_gi();
    gi_irr_tex_ = upload_texture(*opt.gi->irradiance);
    gi_irr_slot_ = be_->bindless_add_image(gi_irr_tex_.view, samplers_[1]);   // clamp: tiles carry their own borders
    gi_dist_tex_ = upload_texture(*opt.gi->distance);
    gi_dist_slot_ = be_->bindless_add_image(gi_dist_tex_.view, samplers_[1]);
    gi_id_ = opt.gi->id;
  } else if (!opt.gi && gi_irr_tex_.image) {
    release_gi();
  }
  st->has_gi = opt.gi && gi_irr_tex_.image;
  if (st->has_gi) { st->gi = *opt.gi; st->gi.irradiance = st->gi.distance = nullptr; }
  st->has_sky = opt.sky && sky_view_tex_.image;
  if (st->has_sky) st->sky = *opt.sky;
  if (scene) {
    st->palette = build_skin_palette(world, *assets_);
    ViewSpec lod_view = view;
    lod_view.lod_scale = opt.lod_scale;
    lod_view.force_lod = opt.force_lod;
    st->dl = build_draw_list(world, *assets_, lod_view, &st->palette);
    for (const DrawItem& it : st->dl.opaque) lod_draws += it.lod > 0;
    for (const DrawItem& it : st->dl.blend) lod_draws += it.lod > 0;
    if (!st->particles.meshes.empty()) append_particle_meshes(&st->dl, *assets_, st->particles, &st->extra_materials);
    if (opt.occlusion) {
      const size_t before = st->dl.opaque.size();
      opt.occlusion->cull(&st->dl, *assets_, width, height);
      occluded = uint32_t(before - st->dl.opaque.size());
    }
    if (opt.taa) {
      unjit_vp = st->dl.view_proj;
      st->unjit_vp = unjit_vp;
      const float jx = (halton(taa_frame_ % 8, 2) - 0.5f) * 2.f / float(width), jy = (halton(taa_frame_ % 8, 3) - 0.5f) * 2.f / float(height);
      st->dl.proj = jitter_projection(st->dl.proj, jx, jy);
      st->dl.view_proj = st->dl.proj * st->dl.view;
    }
    if (opt.taa) motion_.apply(&st->dl, &st->palette);
    else motion_.reset();
    st->lights = gather_lights(world, opt.env, opt.shadows);
    append_particle_lights(&st->lights, st->particles);
    const std::vector<DrawItem> casters = opt.shadows ? build_shadow_casters(world, *assets_, &st->palette, &lod_view) : std::vector<DrawItem>{};
    st->shadow = build_shadow_setup(world, *assets_, st->lights, view, casters, opt.shadows);
    for (const ShadowTile& t : st->shadow.tiles) st->tile_casters.push_back(cull_casters(casters, *assets_, t.view_proj));
  }
  if (scene && opt.clusters && gpu_clusters()) {  // GPU cluster culling jobs
    const float pxs = 0.5f * float(height) * st->dl.proj.at(1, 1);
    float planes[6][4];
    frustum_planes_normalized(st->dl.view_proj, planes);
    auto fill_tile_job = [&](float* f, const ShadowHiz& sh) { cluster_jobs::set_tile_pyramid(f, sh.w, sh.h, sh.levels, sh.vp, sh.slot); };
    auto add_job = [&](const DrawItem& it, bool frustum) {
      if (it.mesh >= meshes_.size() || it.mesh >= assets_->meshes.size() || it.submesh >= assets_->meshes[it.mesh].submeshes.size()) return;
      const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
      const GpuMesh& gm = meshes_[it.mesh];
      if (!sm.cluster_count || gm.slot_clusters == ~0u || gm.vertices.buffer == VK_NULL_HANDLE) return;
      if (it.skin_offset != ~0u && sm.skinned) return;
      const uint32_t job = uint32_t(st->cl_cmd_base.size());
      st->cl_job_of[&it] = job;
      st->cl_cmd_base.push_back(st->cl_commands);
      st->cl_commands += sm.cluster_count;
      cluster_jobs::append_job(&st->cl_data, gm.slot_clusters, sm.cluster_count, st->cl_cmd_base.back(), frustum ? cluster_jobs::kFlagFrustumOcclusion : 0u, it.model, pxs,
                               opt.cluster_pixels, st->dl.camera_position, planes);
    };
    for (const DrawItem& it : st->dl.opaque) add_job(it, true);
    for (const DrawItem& it : st->dl.blend) add_job(it, true);
    st->job_kind.assign(st->cl_cmd_base.size(), 0);
    // Shadow tiles: a pyramid per tile from last frame's shadow atlas (see the hiz_build_shadow pass), valid while the light looks the same way
    std::vector<uint8_t> sh_use(st->tile_casters.size(), 0);
    const bool sh_hiz = opt.gpu_hiz && opt.shadows && cull_pipeline_ != VK_NULL_HANDLE && hiz_pipeline_ != VK_NULL_HANDLE && !st->shadow.tiles.empty() &&
                        st->tile_casters.size() == st->shadow.tiles.size();
    if (sh_hiz) {
      if (hiz_sh_.size() < st->shadow.tiles.size()) hiz_sh_.resize(st->shadow.tiles.size());
      for (size_t t = 0; t < st->shadow.tiles.size(); ++t) {
        ShadowHiz& sh = hiz_sh_[t];
        const ShadowTile& tile = st->shadow.tiles[t];
        uint32_t pw = 0, ph = 0, pl = 0;
        hiz_dims(tile.rect[2], tile.rect[2], &pw, &ph, &pl);
        if (sh.w != pw || sh.h != ph || !sh.buf.buffer) {
          if (sh.slot != ~0u) be_->bindless_remove_buffer(sh.slot);
          if (sh.buf.buffer) be_->retire_device_buffer(sh.buf);
          size_t words = 0;
          for (uint32_t l = 0; l < pl; ++l) words += size_t(std::max(pw >> l, 1u)) * std::max(ph >> l, 1u);
          sh.buf = be_->create_device_buffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
          sh.slot = be_->bindless_add_buffer(sh.buf.buffer);
          sh.w = pw; sh.h = ph; sh.levels = pl;
          sh.ready = false;
        }
        sh_use[t] = sh.ready && cluster_jobs::shadow_view_compatible(sh.vp, sh.perspective, tile.view_proj, tile.perspective);
      }
    }
    for (size_t t = 0; t < st->tile_casters.size(); ++t) {
      const uint32_t j0 = uint32_t(st->cl_cmd_base.size());
      for (const DrawItem& it : st->tile_casters[t]) add_job(it, false);
      st->job_kind.resize(st->cl_cmd_base.size(), 2);
      if (sh_use[t]) for (uint32_t j = j0; j < st->cl_cmd_base.size(); ++j) fill_tile_job(st->cl_data.data() + size_t(j) * 72, hiz_sh_[t]);
    }
    // GPU Hi-Z: the pyramid of the previous frame's depth, in its own buffer (hiz_build.comp writes it at the end of this frame's passes)
    hiz_dims(width, height, &hiz_pw, &hiz_ph, &hiz_pl);
    // Item jobs: plain (non-clustered) opaque and blended submeshes of the main view, and the casters of every shadow tile that has a pyramid, get one job with one synthetic
    // cluster so the same shader occlusion-tests them as a whole
    const bool main_items = opt.gpu_hiz && cull_pipeline_ != VK_NULL_HANDLE && hiz_ready_ && hiz_w_ == hiz_pw && hiz_h_ == hiz_ph;
    bool any_tile = false;
    for (uint8_t u : sh_use) any_tile = any_tile || u;
    if (main_items || any_tile) {
      struct ItemRef { const DrawItem* it; int tile; };
      std::vector<ItemRef> items;
      auto eligible = [&](const DrawItem& it) {
        if (it.mesh >= meshes_.size() || it.mesh >= assets_->meshes.size() || it.submesh >= assets_->meshes[it.mesh].submeshes.size()) return false;
        const MeshData& md = assets_->meshes[it.mesh];
        const SubMesh& sm = md.submeshes[it.submesh];
        return !(sm.cluster_count || sm.index_count == 0 || sm.skinned || !md.morphs.empty() || meshes_[it.mesh].vertices.buffer == VK_NULL_HANDLE);
      };
      if (main_items) {
        for (const DrawItem& it : st->dl.opaque) if (eligible(it)) items.push_back({&it, -1});
        for (const DrawItem& it : st->dl.blend) if (eligible(it)) items.push_back({&it, -1});
      }
      for (size_t t = 0; t < st->tile_casters.size(); ++t)
        if (sh_use[t]) for (const DrawItem& it : st->tile_casters[t]) if (eligible(it)) items.push_back({&it, int(t)});
      st->first_item_job = uint32_t(st->cl_cmd_base.size());
      st->item_jobs = uint32_t(items.size());
      const size_t first_item_job = st->cl_cmd_base.size();
      for (const ItemRef& ir : items) {
        const DrawItem& it = *ir.it;
        const uint32_t job = uint32_t(st->cl_cmd_base.size());
        st->cl_job_of[&it] = job;
        st->cl_cmd_base.push_back(st->cl_commands);
        st->job_kind.push_back(ir.tile >= 0 ? 3 : 1);
        st->cl_commands += 1;
        float* f = cluster_jobs::append_job(&st->cl_data, cl_slot_jobs_, 1, st->cl_cmd_base.back(), cluster_jobs::kFlagFrustumOcclusion | cluster_jobs::kFlagItem, it.model,
                                            pxs, opt.cluster_pixels, st->dl.camera_position, planes);
        if (ir.tile >= 0) fill_tile_job(f, hiz_sh_[size_t(ir.tile)]);
      }
      // their records follow the last job: bounding sphere, error 0 (always accepted), no parent, the submesh's index range and base vertex
      const uint32_t rec0 = uint32_t(st->cl_data.size());
      for (size_t k = 0; k < items.size(); ++k) {
        const MeshData& imd = assets_->meshes[items[k].it->mesh];
        const SubMesh& sm = imd.submeshes[items[k].it->submesh];
        uint32_t first = 0, count = 0;
        lod_range(imd, sm, items[k].it->lod, &first, &count);
        cluster_jobs::append_item_record(&st->cl_data, sm, first, count);
        const uint32_t off = rec0 + uint32_t(k) * 12;
        std::memcpy(st->cl_data.data() + (first_item_job + k) * 72 + 69, &off, 4);
      }
    }
    if (opt.gpu_hiz && opt.clusters && cull_pipeline_ != VK_NULL_HANDLE && !st->cl_cmd_base.empty()) {
      if (hiz_w_ != hiz_pw || hiz_h_ != hiz_ph || !hiz_buf_.buffer) {
        be_->wait_idle();
        if (hiz_slot_ != ~0u) be_->bindless_remove_buffer(hiz_slot_);
        if (hiz_buf_.buffer) be_->destroy_device_buffer(hiz_buf_);
        size_t words = 0;
        for (uint32_t l = 0; l < hiz_pl; ++l) words += size_t(std::max(hiz_pw >> l, 1u)) * std::max(hiz_ph >> l, 1u);
        hiz_buf_ = be_->create_device_buffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        hiz_slot_ = be_->bindless_add_buffer(hiz_buf_.buffer);
        hiz_w_ = hiz_pw; hiz_h_ = hiz_ph; hiz_levels_ = hiz_pl;
        hiz_ready_ = false;
        if (hiz2_slot_ != ~0u) { be_->bindless_remove_buffer(hiz2_slot_); hiz2_slot_ = ~0u; }
        if (hiz2_buf_.buffer) { be_->destroy_device_buffer(hiz2_buf_); hiz2_buf_ = {}; }
      }
      if (opt.hiz_two_phase && !hiz2_buf_.buffer) {
        size_t words = 0;
        for (uint32_t l = 0; l < hiz_pl; ++l) words += size_t(std::max(hiz_pw >> l, 1u)) * std::max(hiz_ph >> l, 1u);
        hiz2_buf_ = be_->create_device_buffer(words * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        hiz2_slot_ = be_->bindless_add_buffer(hiz2_buf_.buffer);
      }
      st->two_phase = opt.hiz_two_phase && hiz2_buf_.buffer && hiz_pipeline_ != VK_NULL_HANDLE;
    }
    if (opt.gpu_hiz && opt.clusters && hiz_ready_ && hiz_w_ == hiz_pw && hiz_h_ == hiz_ph && !st->cl_cmd_base.empty()) {
      st->hiz_use = true;
      for (uint32_t j = 0; j < st->cl_cmd_base.size(); ++j) {
        float* f = st->cl_data.data() + size_t(j) * 72;
        uint32_t fl;
        std::memcpy(&fl, f + 3, 4);
        if (!(fl & 1u) || (fl & 8u)) continue;
        const uint32_t w[4] = {0, hiz_w_, hiz_h_, hiz_levels_};
        std::memcpy(f + 48, w, sizeof w);
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) f[52 + r * 4 + c] = hiz_vp_.at(r, c);
        const uint32_t slot1 = hiz_slot_ + 1;
        std::memcpy(f + 68, &slot1, 4);
        if (st->two_phase) { fl |= 2u; std::memcpy(f + 3, &fl, 4); }   // queue what only the old pyramid hides
      }
    } else if (opt.occlusion && !st->cl_cmd_base.empty()) {  // the occluders' depth pyramid, appended to the jobs: main-view jobs test their clusters against it
      OcclusionDepth od;
      if (opt.occlusion->depth_pyramid(&od) && od.levels > 0) {
        const uint32_t jobs_n = uint32_t(st->cl_cmd_base.size()), poff = uint32_t(st->cl_data.size());
        st->cl_data.insert(st->cl_data.end(), od.data.begin(), od.data.end());
        for (uint32_t j = 0; j < jobs_n; ++j) {
          float* f = st->cl_data.data() + size_t(j) * 72;
          uint32_t fl;
          std::memcpy(&fl, f + 3, 4);
          if (!(fl & 1u) || (fl & 8u)) continue;
          const uint32_t w[4] = {poff, od.width, od.height, od.levels};
          std::memcpy(f + 48, w, sizeof w);
          for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) f[52 + r * 4 + c] = od.view_proj.at(r, c);
        }
      }
    }
    cl_job_count_ = uint32_t(st->cl_cmd_base.size());
    last_job_kind_ = st->job_kind;
    if (!st->cl_cmd_base.empty()) {
      vk::Context& ctx = be_->context();
      auto grow = [&](BufferRef* b, uint32_t* slot, size_t bytes, VkBufferUsageFlags usage) {
        if (b->size >= bytes) return;
        if (*slot != ~0u) be_->bindless_remove_buffer(*slot);
        if (b->buffer) be_->retire_device_buffer(*b);   // in-flight frames keep using the old one
        size_t cap = std::max<size_t>(b->size * 2, 64 * 1024);
        while (cap < bytes) cap *= 2;
        *b = be_->create_device_buffer(cap, usage | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        *slot = be_->bindless_add_buffer(b->buffer);
      };
      const size_t jb = st->cl_data.size() * 4;
      grow(&cl_jobs_, &cl_slot_jobs_, jb, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
      grow(&cl_cmds_, &cl_slot_cmds_, size_t(st->cl_commands) * 44, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);   // commands | late commands | late list
      grow(&cl_counts_, &cl_slot_counts_, st->cl_cmd_base.size() * 12,   // phase 1 | queued | phase 2
            VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
      GpuUpload& up = cl_upload_[cl_upload_next_++ % 4];
      if (up.capacity < jb) {
        if (up.buffer) be_->retire_later([&ctx, buf = up.buffer, al = up.alloc] { vmaDestroyBuffer(ctx.vma, buf, al); });
        size_t cap = std::max<size_t>(up.capacity * 2, 64 * 1024);
        while (cap < jb) cap *= 2;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = cap;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo ac{};
        ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        IGNIS_VK(vmaCreateBuffer(ctx.vma, &bi, &ac, &up.buffer, &up.alloc, &info));
        up.ptr = info.pMappedData;
        up.capacity = cap;
      }
      for (uint32_t k = 0; k < st->item_jobs; ++k) std::memcpy(st->cl_data.data() + size_t(st->first_item_job + k) * 72, &cl_slot_jobs_, 4);   // item jobs read their record from the jobs buffer
      std::memcpy(up.ptr, st->cl_data.data(), jb);
      vmaFlushAllocation(ctx.vma, up.alloc, 0, VK_WHOLE_SIZE);
      st->cl_upload = up.buffer;
      if (cl_readback_on_ && cl_readback_.size < cl_job_count_ * 12) cl_readback_ = be_->create_host_buffer(std::max<size_t>(size_t(cl_job_count_) * 12, 4096));
    }
  }
  SceneRenderStats stats;
  stats.cluster_jobs = uint32_t(st->cl_cmd_base.size());
  stats.mesh_uploads = up_meshes_; stats.mesh_upload_bytes = up_bytes_;
  stats.sync_ms = float(sync_ms_);
  up_meshes_ = 0; up_bytes_ = 0; sync_ms_ = 0.0;
  stats.occluded = occluded;
  stats.lod_draws = lod_draws;
  stats.culled = uint32_t(st->dl.culled);
  stats.opaque = uint32_t(st->dl.opaque.size());
  stats.blend = uint32_t(st->dl.blend.size());
  stats.particles = uint32_t(st->particles.instances.size() + st->particles.meshes.size());
  for (const auto& j : st->gpu_jobs) stats.particles += j.em->capacity;
  stats.lights = uint32_t(st->lights.size());
  stats.shadow = !st->shadow.empty();
  stats.shadow_tiles = uint32_t(st->shadow.tiles.size());
  stats.ibl = opt.env.map != nullptr;
  stats.gi = opt.gi && gi_irr_tex_.image;
  for (const auto& tc : st->tile_casters) stats.shadow_draws += uint32_t(tc.size());
  for (const auto* list : {&st->dl.opaque, &st->dl.blend})
    for (const DrawItem& it : *list)
      if (it.mesh < meshes_.size() && meshes_[it.mesh].vertices.buffer != VK_NULL_HANDLE) ++stats.draws;
  const float cc[3] = {opt.clear_color[0], opt.clear_color[1], opt.clear_color[2]};
  const bool background = scene && opt.env.draw_background;
  const bool use_shadow = !st->shadow.empty();
  const bool want_ssao = scene && opt.ssao && !st->dl.opaque.empty();
  const bool want_bloom = opt.bloom;
  const bool want_taa = scene && opt.taa;
  const bool want_soft = scene && (!st->particles.empty() || !st->particles.gpu.empty()) && st->particles.any_soft();  // soft particles read the pre-pass depth
  const bool want_dof = scene && opt.dof && opt.dof_blur > 0.f && !st->dl.opaque.empty();
  const bool want_prepass = want_ssao || want_taa || want_soft || want_dof || st->two_phase;
  stats.taa = want_taa;
  stats.ssao = want_ssao;
  stats.bloom = want_bloom;
  stats.post_passes = (want_ssao ? 3u : 0u) + (want_bloom ? uint32_t(kBloomLevels) : 0u) + (want_taa ? 2u : 0u);
  if ((want_taa || want_soft || want_dof || st->two_phase) && !want_ssao) stats.post_passes += 1;  // depth pre-pass only
  if (want_dof) stats.post_passes += 1;
  stats.dof = want_dof;

  auto hdr = g.create_image("hdr", {width, height, Format::RGBA16_FLOAT});
  auto depth = g.create_image("depth", {width, height, Format::D32_FLOAT});
  ResourceHandle sh_color{}, sh_depth{};
  if (use_shadow) {
    sh_color = g.create_image("shadow_atlas", {sceneblock::kShadowAtlasW, sceneblock::kShadowAtlasH, Format::R32_FLOAT});
    sh_depth = g.create_image("shadow_depth", {sceneblock::kShadowAtlasW, sceneblock::kShadowAtlasH, Format::D32_FLOAT});
  }

  ResourceHandle ao_depth{}, ao_z{}, ao_raw{}, ao_img{}, bloom_img[kBloomLevels]{};
  if (want_prepass) {
    ao_depth = g.create_image("ao_depth", {width, height, Format::RGBA32_FLOAT});  // r depth, gb motion vector
    ao_z = g.create_image("ao_z", {width, height, Format::D32_FLOAT});
  }
  ResourceHandle taa_out{}, taa_hist{};
  Mat4 taa_reproj{};
  bool taa_valid = false;
  if (want_taa) {
    ensure_history(width, height);
    taa_valid = hist_valid_;
    const bool had_history = hist_valid_;
    if (taa_valid) {
      Mat4 inv;
      if (invert(unjit_vp, &inv)) taa_reproj = prev_vp_ * inv;
      else taa_valid = false;
    }
    st->prev_vp = taa_valid ? prev_vp_ : unjit_vp;
    prev_vp_ = unjit_vp;
    ++taa_frame_;
    hist_valid_ = true;
    taa_out = g.create_image("taa", {width, height, Format::RGBA16_FLOAT});
    taa_hist = g.import_resource("taa_history", had_history ? Usage::ShaderRead : Usage::Undefined, Usage::ShaderRead);
    be_->bind_image(taa_hist, ImageRef{hist_.image, hist_.view, hdr_format_, width, height});
  } else {
    hist_valid_ = false;
  }
  if (want_ssao) {
    ao_raw = g.create_image("ao_raw", {width, height, Format::R32_FLOAT});
    ao_img = g.create_image("ao", {width, height, Format::R32_FLOAT});
  }
  if (want_bloom)
    for (int i = 0; i < kBloomLevels; ++i) {
      uint32_t bw, bh;
      bloom_level_size(width, height, i, &bw, &bh);
      bloom_img[i] = g.create_image("bloom", {bw, bh, Format::RGBA16_FLOAT});
    }

  // Packs + uploads the scene block once per frame (the shadow pass needs it before the forward pass does).
  auto ensure_block = [this, st, ao_strength = opt.ssao_strength, softness = opt.shadow_softness](uint32_t shadow_slot) {
    if (st->block != VK_NULL_HANDLE) return;
    SceneBlockInputs in;
    in.list = &st->dl;
    in.assets = assets_;
    in.extra_materials = &st->extra_materials;
    in.lights = &st->lights;
    in.env = &st->env;
    in.shadow = &st->shadow;
    in.shadow_slot = shadow_slot;
    in.env_slot = st->env_slot;
    in.ao_strength = ao_strength;
    in.shadow_softness = softness;
    in.palette = &st->palette;
    in.wind = &st->wind;
    in.sky = st->has_sky ? &st->sky : nullptr;
    in.sky_view_slot = sky_view_slot_;
    in.sky_aerial_slot = sky_aer_slot_;
    in.sky_noise_slot = cloud_slot_;
    in.sky_detail_slot = cloud_detail_slot_;
    in.gi = st->has_gi ? &st->gi : nullptr;
    in.gi_irradiance_slot = gi_irr_slot_;
    in.gi_distance_slot = gi_dist_slot_;
    in.unjit_vp = &st->unjit_vp;
    in.prev_vp = &st->prev_vp;
    in.time = st->time;
    std::vector<float> data;
    pack_scene_block(in, [this](const MaterialData& m, int t) { return texture_slot(m, t); }, &data);
    st->block = upload_block(data);
  };

  if (!morph_pending_.empty()) {  // morph targets: blend base + deltas into the vertex buffers before anything draws from them
    g.add_pass("morph", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 VkCommandBuffer cb = vkb.cmd();
                 // earlier frames may still be reading these vertices / weights: order everything before against the writes below, and the writes against everything after
                 auto barrier = [&](VkPipelineStageFlags2 src, VkAccessFlags2 sa, VkPipelineStageFlags2 dst, VkAccessFlags2 da) {
                   VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                   mb.srcStageMask = src; mb.srcAccessMask = sa; mb.dstStageMask = dst; mb.dstAccessMask = da;
                   VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                   di.memoryBarrierCount = 1;
                   di.pMemoryBarriers = &mb;
                   vkCmdPipelineBarrier2(cb, &di);
                 };
                 barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
                 for (uint32_t mi : morph_pending_) vkCmdUpdateBuffer(cb, meshes_[mi].weights.buffer, 0, kMaxMorphTargets * 4, meshes_[mi].pending_w.data());
                 barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
                 VkDescriptorSet set = vkb.bindless_set();
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, morph_pipeline_);
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, morph_layout_, 0, 1, &set, 0, nullptr);
                 for (uint32_t mi : morph_pending_) {
                   const GpuMesh& m = meshes_[mi];
                   const uint32_t nv = uint32_t(m.base.size / sizeof(Vertex));
                   const uint32_t pc[7] = {m.slot_dst, m.slot_base, m.slot_delta, m.slot_w, nv, m.targets, m.morph_flags};
                   vkCmdPushConstants(cb, morph_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
                   vkCmdDispatch(cb, (nv + 63) / 64, 1, 1);
                 }
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
                 morph_pending_.clear();
               });
  }
  if (!st->gpu_jobs.empty()) {  // GPU particles: replay the recorded steps, then build the instance buffers the draw reads
    g.add_pass("particle_sim", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this, st, readback = gpu_readback_](PassContext& c) {
                 using namespace gpu_particles;
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 VkCommandBuffer cb = vkb.cmd();
                 auto barrier = [&](VkPipelineStageFlags2 src, VkAccessFlags2 sa, VkPipelineStageFlags2 dst, VkAccessFlags2 da) {
                   VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                   mb.srcStageMask = src; mb.srcAccessMask = sa; mb.dstStageMask = dst; mb.dstAccessMask = da;
                   VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                   di.memoryBarrierCount = 1;
                   di.pMemoryBarriers = &mb;
                   vkCmdPipelineBarrier2(cb, &di);
                 };
                 // earlier frames may still be reading the buffers: order everything before against the writes below
                 barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
                 VkBufferCopy region{0, 0, st->gpu_upload_bytes};
                 if (region.size) vkCmdCopyBuffer(cb, st->gpu_upload, gpu_data_.buffer, 1, &region);
                 for (const auto& j : st->gpu_jobs)
                   if (j.clear) vkCmdFillBuffer(cb, j.em->state.buffer, 0, VK_WHOLE_SIZE, 0);
                 barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                         VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                 VkDescriptorSet set = vkb.bindless_set();
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, psim_pipeline_);
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, psim_layout_, 0, 1, &set, 0, nullptr);
                 auto dispatch = [&](const FrameState::GpuJob& j, uint32_t mode, uint32_t step_off, uint32_t count) {
                   const uint32_t pc[8] = {j.em->slot_state, gpu_data_slot_, j.em->slot_inst, j.em->capacity, mode, j.base, step_off, count};
                   vkCmdPushConstants(cb, psim_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
                   const uint32_t items = mode == 1 ? count : j.em->capacity;
                   vkCmdDispatch(cb, (items + 63) / 64, 1, 1);
                   barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                 };
                 for (const auto& j : st->gpu_jobs) {
                   for (const GpuEmitterRun::Step& step : j.run->steps) {
                     if (step.dt > 0.f) dispatch(j, 0, j.base + step.offset, 0);
                     if (step.spawns) dispatch(j, 1, j.base + step.offset, step.spawns);
                   }
                   dispatch(j, 2, j.base, 0);
                 }
                 if (readback) {
                   barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
                   for (const auto& j : st->gpu_jobs)
                     if (j.em->readback.buffer) {
                       VkBufferCopy rc{0, 0, VkDeviceSize(j.em->capacity) * kStateWords * 4};
                       vkCmdCopyBuffer(cb, j.em->state.buffer, j.em->readback.buffer, 1, &rc);
                     }
                 }
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
               });
  }
  if (!st->cl_cmd_base.empty()) {  // GPU cluster culling: choose each clustered draw's cut and build its indirect commands
    g.add_pass("cluster_cull", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [this, st](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 VkCommandBuffer cb = vkb.cmd();
                 auto barrier = [&](VkPipelineStageFlags2 src, VkAccessFlags2 sa, VkPipelineStageFlags2 dst, VkAccessFlags2 da) {
                   VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                   mb.srcStageMask = src; mb.srcAccessMask = sa; mb.dstStageMask = dst; mb.dstAccessMask = da;
                   VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                   di.memoryBarrierCount = 1;
                   di.pMemoryBarriers = &mb;
                   vkCmdPipelineBarrier2(cb, &di);
                 };
                 const uint32_t jobs = uint32_t(st->cl_cmd_base.size());
                 // earlier frames may still be drawing from the buffers written below
                 barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
                 VkBufferCopy region{0, 0, st->cl_data.size() * 4};
                 vkCmdCopyBuffer(cb, st->cl_upload, cl_jobs_.buffer, 1, &region);
                 vkCmdFillBuffer(cb, cl_counts_.buffer, 0, jobs * 12, 0);
                 barrier(VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                         VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                 VkDescriptorSet set = vkb.bindless_set();
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cull_pipeline_);
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cull_layout_, 0, 1, &set, 0, nullptr);
                 CullPush pc{};
                 pc.jobs = cl_slot_jobs_; pc.cmds = cl_slot_cmds_; pc.counts = cl_slot_counts_; pc.job_count = jobs; pc.mode = 0; pc.n_cmds = st->cl_commands;
                 vkCmdPushConstants(cb, cull_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
                 uint32_t widest = 1;
                 for (size_t j = 0; j < jobs; ++j) { uint32_t n; std::memcpy(&n, st->cl_data.data() + j * 72 + 1, 4); widest = std::max(widest, n); }
                 vkCmdDispatch(cb, (widest + 63) / 64, jobs, 1);
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
                 if (cl_readback_on_ && cl_readback_.buffer && !st->two_phase) {   // (two-phase: after the second phase)
                   VkBufferCopy rc{0, 0, jobs * 12};
                   vkCmdCopyBuffer(cb, cl_counts_.buffer, cl_readback_.buffer, 1, &rc);
                 }
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
               });
  }
  auto set_viewport = [](VkCommandBuffer cb, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    // Negative height flips Y so clip space is Y-up like D3D12 / GL (needs Vulkan 1.1+).
    VkViewport vp{float(x), float(y) + float(h), float(w), -float(h), 0, 1};
    VkRect2D sc{{x, y}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
  };
  // mode: 0 forward, 1 shadow caster, 2 depth pre-pass
  auto draw_items = [this, st](VkCommandBuffer cb, const std::vector<DrawItem>& items, int blend, int mode, uint32_t tile, VkPipeline* bound_pipe,
                           uint32_t aux = ~0u) {
    uint32_t bound_mesh = kNone;
    for (const DrawItem& it : items) {
      if (it.mesh >= meshes_.size()) continue;
      const GpuMesh& gm = meshes_[it.mesh];
      if (gm.vertices.buffer == VK_NULL_HANDLE) continue;
      const SubMesh& sm = assets_->meshes[it.mesh].submeshes[it.submesh];
      const MaterialData& mat = material_at(*assets_, st->extra_materials, it.material);
      const bool skinned = it.skin_offset != ~0u && sm.skinned && gm.skin.buffer != VK_NULL_HANDLE;
      VkPipeline pipe = mode == 1   ? (skinned ? shadow_skin_pipeline_ : shadow_pipeline_)
                        : mode == 2 ? (skinned ? prepass_skin_pipeline_ : prepass_pipeline_)
                                    : (skinned ? skin_pipelines_ : pipelines_)[blend][mat.double_sided ? 1 : 0];
      if (mat.graph >= 0 && size_t(mat.graph) < graph_pipes_.size() && graph_pipes_[size_t(mat.graph)].ok) {   // a material graph
        const GraphPipes& gp = graph_pipes_[size_t(mat.graph)];
        if (mode == 0) pipe = (skinned ? gp.skin : gp.main)[blend][mat.double_sided ? 1 : 0];
        else if (mode == 1 && gp.shadow) pipe = skinned ? gp.shadow_skin : gp.shadow;
        else if (mode == 2 && gp.prepass) pipe = skinned ? gp.prepass_skin : gp.prepass;
      }
      if (pipe != *bound_pipe) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); *bound_pipe = pipe; }
      if (it.mesh != bound_mesh) {
        VkBuffer vbs[2] = {gm.vertices.buffer, gm.skin.buffer ? gm.skin.buffer : gm.vertices.buffer};  // stream 1 is only read by skinned pipelines
        VkDeviceSize off[2] = {0, 0};
        vkCmdBindVertexBuffers(cb, 0, 2, vbs, off);
        vkCmdBindIndexBuffer(cb, gm.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        bound_mesh = it.mesh;
      }
      if (mode == 2) {
        PrepassConstants pc = make_prepass_constants(it, it.material);
        if (!skinned) pc.skin = ~0u;
        vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
      } else {
        DrawConstants dc = make_draw_constants(it, it.material, tile);
        dc.aux = aux;
        if (skinned) (mode == 1 ? dc.aux : dc.tile) = it.skin_offset;  // palette offset: forward in `tile` (unused there), shadow in `aux`
        vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof dc, &dc);
      }
      if (sm.cluster_count || st->item_jobs) {
        auto jit = st->cl_job_of.find(&it);
        if (jit != st->cl_job_of.end()) {  // GPU-selected clusters (or the one command of an item job)
          const uint32_t maxn = sm.cluster_count ? sm.cluster_count : 1u;
          vkCmdDrawIndexedIndirectCount(cb, cl_cmds_.buffer, VkDeviceSize(st->cl_cmd_base[jit->second]) * 20, cl_counts_.buffer, VkDeviceSize(jit->second) * 4,
                                        maxn, 20);
          if (st->two_phase && mode == 0)   // the clusters the second phase rescued
            vkCmdDrawIndexedIndirectCount(cb, cl_cmds_.buffer, VkDeviceSize(st->cl_commands + st->cl_cmd_base[jit->second]) * 20, cl_counts_.buffer,
                                          VkDeviceSize(2 * st->cl_cmd_base.size() + jit->second) * 4, maxn, 20);
          continue;
        }
      }
      uint32_t first = 0, count = 0;
      lod_range(assets_->meshes[it.mesh], sm, it.lod, &first, &count);
      vkCmdDrawIndexed(cb, count, 1, first, sm.base_vertex, 0);
    }
  };

  if (use_shadow) {
    g.add_pass("shadow", QueueType::Graphics, [=](PassBuilder& b) { b.write(sh_color, Usage::ColorTarget); b.write(sh_depth, Usage::DepthTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 ImageRef color = vkb.image(sh_color), dep = vkb.image(sh_depth);
                 st->shadow_slot = vkb.bindless_add_image(color.view, nearest_);
                 st->transient_slots.push_back(st->shadow_slot);
                 ensure_block(st->shadow_slot);
                 VkCommandBuffer cb = vkb.cmd();
                 VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                 ca.imageView = color.view;
                 ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                 ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                 ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                 ca.clearValue.color = {{1.f, 1.f, 1.f, 1.f}};
                 VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                 da.imageView = dep.view;
                 da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
                 da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                 da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                 da.clearValue.depthStencil = {1.f, 0};
                 VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                 ri.renderArea = {{0, 0}, {color.width, color.height}};
                 ri.layerCount = 1;
                 ri.colorAttachmentCount = 1;
                 ri.pColorAttachments = &ca;
                 ri.pDepthAttachment = &da;
                 vkCmdBeginRendering(cb, &ri);
                 VkDescriptorSet sets[2] = {vkb.bindless_set(), st->block};
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
                 VkPipeline bound = VK_NULL_HANDLE;
                 for (uint32_t t = 0; t < st->tile_casters.size(); ++t) {
                   const uint32_t* r = st->shadow.tiles[t].rect;
                   set_viewport(cb, int32_t(r[0]), int32_t(r[1]), r[2], r[2]);
                   draw_items(cb, st->tile_casters[t], 0, 1, t, &bound);
                 }
                 vkCmdEndRendering(cb);
               });
  }

  // Fullscreen pass helper: draws one triangle into `tgt` with `pcs` as push constants (bindless textures + scene block bound).
  auto run_post = [this, st](VulkanBackend& vkb, VkPipeline pipe, const ImageRef& tgt, const PostConstants& pcs) {
    VkCommandBuffer cb = vkb.cmd();
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = tgt.view;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {tgt.width, tgt.height}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(cb, &ri);
    VkViewport vp{0, 0, float(tgt.width), float(tgt.height), 0, 1};
    VkRect2D sc{{0, 0}, {tgt.width, tgt.height}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkDescriptorSet sets[2] = {vkb.bindless_set(), st->block};
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pcs, &pcs);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
  };
  auto sampled = [st](VulkanBackend& vkb, ResourceHandle h, VkSampler smp) {
    const uint32_t slot = vkb.bindless_add_image(vkb.image(h).view, smp);
    st->transient_slots.push_back(slot);
    return slot;
  };
  auto blank = []() {
    PostConstants pcs{};
    for (uint32_t& t : pcs.tex) t = ~0u;
    return pcs;
  };

  // ---- GPU Hi-Z: reduce a depth image to a pyramid (in `buf_slot`'s buffer) ----
  // One or more pyramids from regions of one image (the depth image; the shadow atlas, one region per tile)
  struct HizTarget { uint32_t slot, w, h, levels, x, y, rw, rh; };  // rw = 0: the whole image
  auto add_hiz_pass = [&](const char* name, ResourceHandle img, std::vector<HizTarget> targets) {
    g.add_pass(name, QueueType::Graphics, [=](PassBuilder& b) { b.read(img, Usage::ShaderRead); b.side_effect(); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 VkCommandBuffer cb = vkb.cmd();
                 const ImageRef di = vkb.image(img);
                 const uint32_t dslot = sampled(vkb, img, nearest_);
                 VkDescriptorSet set = vkb.bindless_set();
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, hiz_pipeline_);
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, hiz_layout_, 0, 1, &set, 0, nullptr);
                 auto barrier = [&](VkPipelineStageFlags2 src, VkAccessFlags2 sa, VkPipelineStageFlags2 dst, VkAccessFlags2 da) {
                   VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                   mb.srcStageMask = src; mb.srcAccessMask = sa; mb.dstStageMask = dst; mb.dstAccessMask = da;
                   VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                   dep.memoryBarrierCount = 1;
                   dep.pMemoryBarriers = &mb;
                   vkCmdPipelineBarrier2(cb, &dep);
                 };
                 // the previous frame's cull pass may still be reading the pyramid
                 barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                 for (const HizTarget& t : targets) {
                   uint32_t off = 0, prev_off = 0;
                   for (uint32_t l = 0; l < t.levels; ++l) {
                     const uint32_t lw = std::max(t.w >> l, 1u), lh = std::max(t.h >> l, 1u);
                     const uint32_t sw = l == 0 ? (t.rw ? t.rw : di.width) : std::max(t.w >> (l - 1), 1u), sh = l == 0 ? (t.rw ? t.rh : di.height) : std::max(t.h >> (l - 1), 1u);
                     const uint32_t pc[11] = {t.slot, dslot, l, off, prev_off, lw, lh, sw, sh, t.x, t.y};
                     vkCmdPushConstants(cb, hiz_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
                     vkCmdDispatch(cb, (lw + 7) / 8, (lh + 7) / 8, 1);
                     barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
                     prev_off = off;
                     off += lw * lh;
                   }
                 }
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                         VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
               });
  };

  // ---- shadow tiles: pyramids of this frame's shadow depth for the next frame's caster culling ----
  if (use_shadow && opt.gpu_hiz && opt.shadows && hiz_pipeline_ != VK_NULL_HANDLE && cull_pipeline_ != VK_NULL_HANDLE && hiz_sh_.size() >= st->shadow.tiles.size() &&
      st->tile_casters.size() == st->shadow.tiles.size()) {
    std::vector<HizTarget> targets;
    for (size_t t = 0; t < st->shadow.tiles.size(); ++t) {
      ShadowHiz& sh = hiz_sh_[t];
      const ShadowTile& tile = st->shadow.tiles[t];
      if (!sh.buf.buffer) continue;
      targets.push_back({sh.slot, sh.w, sh.h, sh.levels, tile.rect[0], tile.rect[1], tile.rect[2], tile.rect[2]});
      sh.vp = tile.view_proj;
      sh.perspective = tile.perspective != 0.f;
      sh.ready = true;
    }
    for (size_t t = st->shadow.tiles.size(); t < hiz_sh_.size(); ++t) hiz_sh_[t].ready = false;   // the light is gone
    if (!targets.empty()) add_hiz_pass("hiz_build_shadow", sh_color, targets);
  } else {
    for (ShadowHiz& sh : hiz_sh_) sh.ready = false;
  }

  // ---- ambient occlusion: depth pre-pass -> SSAO -> depth-aware blur (read by the forward pass) ----
  if (want_prepass) {
    g.add_pass("ssao_depth", QueueType::Graphics, [=](PassBuilder& b) { b.write(ao_depth, Usage::ColorTarget); b.write(ao_z, Usage::DepthTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 ensure_block(~0u);
                 ImageRef color = vkb.image(ao_depth), dep = vkb.image(ao_z);
                 VkCommandBuffer cb = vkb.cmd();
                 VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                 ca.imageView = color.view;
                 ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                 ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                 ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                 ca.clearValue.color = {{1.f, 0.f, 0.f, 0.f}};
                 VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                 da.imageView = dep.view;
                 da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
                 da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                 da.storeOp = st->two_phase ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;   // the two-phase Hi-Z reads it
                 da.clearValue.depthStencil = {1.f, 0};
                 VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                 ri.renderArea = {{0, 0}, {color.width, color.height}};
                 ri.layerCount = 1;
                 ri.colorAttachmentCount = 1;
                 ri.pColorAttachments = &ca;
                 ri.pDepthAttachment = &da;
                 vkCmdBeginRendering(cb, &ri);
                 set_viewport(cb, 0, 0, color.width, color.height);
                 VkDescriptorSet sets[2] = {vkb.bindless_set(), st->block};
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
                 VkPipeline bound = VK_NULL_HANDLE;
                 draw_items(cb, st->dl.opaque, 0, 2, 0, &bound);
                 vkCmdEndRendering(cb);
               });
  }
  if (st->two_phase && want_prepass && !st->cl_cmd_base.empty()) {
    // phase 2: a pyramid from the pre-pass depth (everything the previous pyramid let through), then the queued clusters are tested again with this frame's matrix
    add_hiz_pass("hiz_build_early", ao_z, {{hiz2_slot_, hiz_w_, hiz_h_, hiz_levels_, 0, 0, 0, 0}});
    const uint32_t hw = hiz_w_, hh = hiz_h_, hl = hiz_levels_;
    g.add_pass("cluster_cull_late", QueueType::Graphics, [](PassBuilder& b) { b.side_effect(); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 VkCommandBuffer cb = vkb.cmd();
                 auto barrier = [&](VkPipelineStageFlags2 src, VkAccessFlags2 sa, VkPipelineStageFlags2 dst, VkAccessFlags2 da) {
                   VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
                   mb.srcStageMask = src; mb.srcAccessMask = sa; mb.dstStageMask = dst; mb.dstAccessMask = da;
                   VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                   di.memoryBarrierCount = 1;
                   di.pMemoryBarriers = &mb;
                   vkCmdPipelineBarrier2(cb, &di);
                 };
                 const uint32_t jobs = uint32_t(st->cl_cmd_base.size());
                 barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
                 VkDescriptorSet set = vkb.bindless_set();
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cull_pipeline_);
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, cull_layout_, 0, 1, &set, 0, nullptr);
                 CullPush pc{};
                 pc.jobs = cl_slot_jobs_; pc.cmds = cl_slot_cmds_; pc.counts = cl_slot_counts_; pc.job_count = jobs; pc.mode = 2; pc.n_cmds = st->cl_commands;
                 pc.pyr_slot = hiz2_slot_; pc.pyr_dims = hw | (hh << 12) | (hl << 24);
                 for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) pc.vp[r * 4 + k] = st->dl.view_proj.at(r, k);
                 vkCmdPushConstants(cb, cull_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
                 uint32_t widest = 1;
                 for (size_t j = 0; j < jobs; ++j) { uint32_t n; std::memcpy(&n, st->cl_data.data() + j * 72 + 1, 4); widest = std::max(widest, n); }
                 vkCmdDispatch(cb, (widest + 63) / 64, jobs, 1);
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
                 if (cl_readback_on_ && cl_readback_.buffer) {
                   VkBufferCopy rc{0, 0, jobs * 12};
                   vkCmdCopyBuffer(cb, cl_counts_.buffer, cl_readback_.buffer, 1, &rc);
                 }
                 barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
               });
  }
  if (want_ssao) {
    float znear = 0.1f, zfar = 100.f;
    projection_near_far(view.proj, &znear, &zfar);
    g.add_pass("ssao", QueueType::Graphics, [=](PassBuilder& b) { b.read(ao_depth, Usage::ShaderRead); b.write(ao_raw, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, ao_depth, nearest_);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = opt.ssao_radius;
                 run_post(vkb, ssao_pipeline_, vkb.image(ao_raw), pcs);
               });
    g.add_pass("ssao_blur", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(ao_raw, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(ao_img, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, ao_raw, nearest_);
                 pcs.tex[1] = sampled(vkb, ao_depth, nearest_);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = znear;
                 pcs.p[3] = zfar;
                 run_post(vkb, blur_pipeline_, vkb.image(ao_img), pcs);
                 st->ao_slot = sampled(vkb, ao_img, nearest_);
               });
  }

  // ---- the clouds in their own pass: smaller than the screen and/or blended with the last frame's; the sky pass scales them up ----
  const bool sky_clouds = background && st->has_sky && st->sky.v[32] >= 0.5f;
  const bool want_clouds = sky_clouds && cloud_pipeline_ != VK_NULL_HANDLE && (st->sky.cloud_resolution > 0 || st->sky.cloud_temporal);
  const bool cloud_temporal = want_clouds && st->sky.cloud_temporal;
  const uint32_t cloud_frame = cloud_frame_++;
  ResourceHandle cloud_img{}, cloud_hist{};
  bool cloud_hist_ok = false;
  const Mat4 cloud_pvp = cloud_prev_vp_;
  cloud_prev_vp_ = st->dl.view_proj;
  if (want_clouds) {
    const uint32_t div = 1u << std::min(st->sky.cloud_resolution, 2u);
    const uint32_t cw = std::max(1u, (width + div - 1) / div), ch = std::max(1u, (height + div - 1) / div);
    cloud_img = g.create_image("clouds", {cw, ch, Format::RGBA16_FLOAT});
    if (cloud_temporal) {
      ensure_cloud_history(cw, ch);
      cloud_hist_ok = cloud_hist_valid_;
      cloud_hist = g.import_resource("cloud_history", cloud_hist_ok ? Usage::ShaderRead : Usage::Undefined, Usage::ShaderRead);
      be_->bind_image(cloud_hist, ImageRef{cloud_hist_.image, cloud_hist_.view, hdr_format_, cw, ch});
      cloud_hist_valid_ = true;
    }
    g.add_pass("clouds", QueueType::Graphics,
               [=](PassBuilder& b) { if (cloud_temporal) b.read(cloud_hist, Usage::ShaderRead); b.write(cloud_img, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 ensure_block(~0u);
                 PostConstants pcs = blank();
                 pcs.tex[1] = cloud_frame;
                 pcs.tex[2] = cloud_temporal ? 3u : 0u;
                 pcs.tex[3] = cloud_hist_ok ? sampled(vkb, cloud_hist, vkb.linear_sampler()) : ~0u;
                 pcs.tex[4] = cw;
                 pcs.tex[5] = ch;
                 std::memcpy(pcs.p, cloud_pvp.m, 64);
                 run_post(vkb, cloud_pipeline_, vkb.image(cloud_img), pcs);
               });
    if (cloud_temporal)
      g.add_pass("clouds_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(cloud_img, Usage::TransferSrc); b.write(cloud_hist, Usage::TransferDst); },
                 [=](PassContext& c) {
                   auto& vkb = static_cast<VulkanBackend&>(c.backend);
                   ImageRef src = vkb.image(cloud_img), dst = vkb.image(cloud_hist);
                   VkImageCopy r{};
                   r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                   r.extent = {src.width, src.height, 1};
                   vkCmdCopyImage(vkb.cmd(), src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                 });
  } else {
    cloud_hist_valid_ = false;
  }

  float shafts_p[8] = {};
  const bool want_shafts = background && st->has_sky && shafts_pipeline_ != VK_NULL_HANDLE &&
                           light_shafts_params(st->sky, st->dl.view_proj, width, height, shafts_p);
  if (want_shafts) stats.post_passes += 2;
  g.add_pass("forward", QueueType::Graphics,
             [=, this](PassBuilder& b) {
               b.write(hdr, Usage::ColorTarget);
               if (want_clouds) b.read(cloud_img, Usage::ShaderRead);
               b.write(depth, Usage::DepthTarget);
               if (use_shadow) b.read(sh_color, Usage::ShaderRead);
               if (want_ssao) b.read(ao_img, Usage::ShaderRead);
               if (want_soft) b.read(ao_depth, Usage::ShaderRead);
             },
             [=, this](PassContext& c) {
               auto& vkb = static_cast<VulkanBackend&>(c.backend);
               ImageRef color = vkb.image(hdr), dep = vkb.image(depth);
               ensure_block(~0u);
               VkCommandBuffer cb = vkb.cmd();
               VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
               ca.imageView = color.view;
               ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
               ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
               ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
               ca.clearValue.color = {{cc[0], cc[1], cc[2], 1.f}};
               VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
               da.imageView = dep.view;
               da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
               da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
               da.storeOp = want_shafts ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;   // the light shafts read it
               da.clearValue.depthStencil = {1.f, 0};
               VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
               ri.renderArea = {{0, 0}, {color.width, color.height}};
               ri.layerCount = 1;
               ri.colorAttachmentCount = 1;
               ri.pColorAttachments = &ca;
               ri.pDepthAttachment = &da;
               vkCmdBeginRendering(cb, &ri);
               set_viewport(cb, 0, 0, color.width, color.height);
               VkDescriptorSet sets[2] = {vkb.bindless_set(), st->block};
               vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 2, sets, 0, nullptr);
               VkPipeline bound = VK_NULL_HANDLE;
               draw_items(cb, st->dl.opaque, 0, 0, 0, &bound, st->ao_slot);
               if (background) {
                 // the cloud pass's image, or march the clouds here (their ray offsets move every frame under TAA, which averages them)
                 PostConstants sp = blank();
                 sp.tex[0] = want_clouds ? sampled(vkb, cloud_img, vkb.linear_sampler()) : ~0u;
                 sp.tex[1] = cloud_frame;
                 sp.tex[2] = want_taa && !want_clouds ? 1u : 0u;
                 vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof sp, &sp);
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, sky_pipeline_);
                 vkCmdDraw(cb, 3, 1, 0, 0);
                 bound = sky_pipeline_;
               }
               draw_items(cb, st->dl.blend, 1, 0, 0, &bound);
               if (!st->particles.empty() || !st->gpu_jobs.empty()) {
                 const uint32_t depth_slot = want_soft ? sampled(vkb, ao_depth, nearest_) : kNone;
                 ParticleConstants pc{};
                 bool ortho = false;
                 float pn = 0.1f, pf = 100.f;
                 if (!particle_near_far(st->dl.proj.m, &pn, &pf, &ortho)) { pn = 0.1f; pf = 100.f; }
                 const Mat4& v = st->dl.view;  // rows of the view matrix are the camera's axes
                 pc.right[0] = v.m[0]; pc.right[1] = v.m[4]; pc.right[2] = v.m[8];
                 pc.up[0] = v.m[1]; pc.up[1] = v.m[5]; pc.up[2] = v.m[9];
                 pc.near_plane = pn;
                 pc.far_plane = pf;
                 VkPipeline last = VK_NULL_HANDLE;
                 auto draw_batch = [&](const ParticleBatch& pb) {
                   VkPipeline pipe = particle_pipelines_[std::min<uint32_t>(uint32_t(pb.blend), 2u)];
                   if (pipe != last) { vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe); last = pipe; }
                   const MaterialData* pm = pb.material < assets_->materials.size() ? &assets_->materials[pb.material] : nullptr;
                   pc.texture = pm && pm->texture >= 0 ? texture_slot(*pm, pm->texture) : kNone;
                   pc.depth = depth_slot;
                   pc.columns = std::max(pb.columns, 1u);
                   pc.rows = std::max(pb.rows, 1u);
                   pc.soft_distance = pb.soft_distance;
                   pc.stretch_speed = pb.stretch_speed;
                   pc.stretch_length = pb.stretch_length;
                   pc.flags = (ortho ? kParticleOrtho : 0u) | (pb.blend == ParticleBlend::Premultiplied ? kParticlePremultiplied : 0u) |
                              (pb.mode == ParticleMode::Stretched ? kParticleStretched : 0u) | (pb.lit ? kParticleLit : 0u) | (pb.ribbon ? kParticleRibbon : 0u);
                   vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
                   vkCmdDraw(cb, 6, pb.count, 0, pb.first);
                 };
                 if (!st->particles.empty()) {
                   VkBuffer inst = upload_particles(st->particles.instances);
                   VkDeviceSize zero = 0;
                   vkCmdBindVertexBuffers(cb, 0, 1, &inst, &zero);
                   for (const ParticleBatch& pb : st->particles.batches)
                     if (pb.count && pb.first + pb.count <= st->particles.instances.size()) draw_batch(pb);
                 }
                 for (const auto& j : st->gpu_jobs) {  // GPU-simulated emitters: the instance buffer was written by the sim pass
                   ParticleBatch pb = j.run->batch;
                   pb.first = 0;
                   pb.count = j.em->capacity;
                   VkDeviceSize zero = 0;
                   vkCmdBindVertexBuffers(cb, 0, 1, &j.em->inst.buffer, &zero);
                   draw_batch(pb);
                 }
                 bound = VK_NULL_HANDLE;
               }
               vkCmdEndRendering(cb);
             });

  // ---- GPU Hi-Z for the next frame: this frame's depth ----
  if (scene && opt.gpu_hiz && opt.clusters && hiz_buf_.buffer && hiz_pipeline_ != VK_NULL_HANDLE) {
    add_hiz_pass("hiz_build", depth, {{hiz_slot_, hiz_w_, hiz_h_, hiz_levels_, 0, 0, 0, 0}});
    hiz_vp_ = st->dl.view_proj;  // what the depth is rendered with (jittered with TAA)
    hiz_ready_ = true;
  }

  // ---- temporal AA: resolve against the history, then copy the result back into it ----
  if (want_taa) {
    g.add_pass("taa_resolve", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.read(taa_hist, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(taa_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, hdr, nearest_);
                 pcs.tex[1] = sampled(vkb, taa_hist, vkb.linear_sampler());
                 pcs.tex[2] = sampled(vkb, ao_depth, nearest_);
                 pcs.tex[4] = taa_valid ? 1u : 0u;
                 std::memcpy(&pcs.tex[5], &opt.taa_blend, 4);
                 std::memcpy(pcs.p, taa_reproj.m, 64);
                 run_post(vkb, taa_pipeline_, vkb.image(taa_out), pcs);
               });
    g.add_pass("taa_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(taa_out, Usage::TransferSrc); b.write(taa_hist, Usage::TransferDst); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 ImageRef src = vkb.image(taa_out), dst = vkb.image(taa_hist);
                 VkImageCopy r{};
                 r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                 r.extent = {src.width, src.height, 1};
                 vkCmdCopyImage(vkb.cmd(), src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
               });
  }
  const ResourceHandle taa_lit = want_taa ? taa_out : hdr;
  // ---- depth of field: blur by the circle of confusion of the pre-pass depth ----
  ResourceHandle dof_out{};
  if (want_dof) {
    dof_out = g.create_image("dof", {width, height, Format::RGBA16_FLOAT});
    float znear = 0.1f, zfar = 100.f;
    projection_near_far(view.proj, &znear, &zfar);
    g.add_pass("dof", QueueType::Graphics, [=](PassBuilder& b) { b.read(taa_lit, Usage::ShaderRead); b.read(ao_depth, Usage::ShaderRead); b.write(dof_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, taa_lit, vkb.linear_sampler());
                 pcs.tex[1] = sampled(vkb, ao_depth, nearest_);
                 pcs.p[0] = float(width);
                 pcs.p[1] = float(height);
                 pcs.p[2] = znear;
                 pcs.p[3] = zfar;
                 pcs.p[4] = opt.dof_focus;
                 pcs.p[5] = opt.dof_range;
                 pcs.p[6] = opt.dof_blur;
                 run_post(vkb, dof_pipeline_, vkb.image(dof_out), pcs);
               });
  }
  const ResourceHandle lit_dof = want_dof ? dof_out : taa_lit;
  // ---- light shafts: the bright sky round the light blurred towards it (half size), then added on ----
  ResourceHandle lit = lit_dof;
  if (want_shafts) {
    const ResourceHandle rays = g.create_image("shafts", {std::max(1u, width / 2), std::max(1u, height / 2), Format::RGBA16_FLOAT});
    const ResourceHandle out = g.create_image("shafted", {width, height, Format::RGBA16_FLOAT});
    const uint32_t frame = cloud_frame;
    g.add_pass("shafts", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit_dof, Usage::ShaderRead); b.read(depth, Usage::ShaderRead); b.write(rays, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, lit_dof, vkb.linear_sampler());
                 pcs.tex[1] = sampled(vkb, depth, nearest_);
                 pcs.tex[3] = 0u;
                 pcs.tex[4] = frame;
                 std::memcpy(pcs.p, shafts_p, sizeof shafts_p);
                 run_post(vkb, shafts_pipeline_, vkb.image(rays), pcs);
               });
    g.add_pass("shafts_add", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit_dof, Usage::ShaderRead); b.read(rays, Usage::ShaderRead); b.write(out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, lit_dof, nearest_);
                 pcs.tex[1] = sampled(vkb, rays, vkb.linear_sampler());
                 pcs.tex[3] = 1u;
                 run_post(vkb, shafts_pipeline_, vkb.image(out), pcs);
               });
    lit = out;
  }

  // ---- auto exposure: meter the image, adapt last frame's exposure towards the target (stored after tone mapping) ----
  ResourceHandle ae_out{}, ae_hist{};
  if (opt.auto_exposure && opt.draw_scene) {
    ensure_ae();
    const bool had = ae_valid_;
    ae_valid_ = true;
    const ResourceHandle ae_grid = g.create_image("ae_grid", {64, 64, Format::R32_FLOAT});
    ae_out = g.create_image("ae", {1, 1, Format::R32_FLOAT});
    ae_hist = g.import_resource("ae_history", had ? Usage::ShaderRead : Usage::Undefined, Usage::ShaderRead);
    be_->bind_image(ae_hist, ImageRef{ae_hist_.image, ae_hist_.view, VK_FORMAT_R32_SFLOAT, 1, 1});
    g.add_pass("ae_meter", QueueType::Graphics, [=](PassBuilder& b) { b.read(lit, Usage::ShaderRead); b.write(ae_grid, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, lit, vkb.linear_sampler());
                 run_post(vkb, ae_lum_pipeline_, vkb.image(ae_grid), pcs);
               });
    g.add_pass("ae_adapt", QueueType::Graphics,
               [=](PassBuilder& b) { b.read(ae_grid, Usage::ShaderRead); b.read(ae_hist, Usage::ShaderRead); b.write(ae_out, Usage::ColorTarget); },
               [=, this](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 PostConstants pcs = blank();
                 pcs.tex[0] = sampled(vkb, ae_grid, nearest_);
                 pcs.tex[1] = sampled(vkb, ae_hist, nearest_);
                 pcs.tex[2] = had ? 1u : 0u;
                 auto_exposure_constants(opt, pcs.p);
                 run_post(vkb, ae_adapt_pipeline_, vkb.image(ae_out), pcs);
               });
  } else {
    ae_valid_ = false;
  }

  // ---- bloom: threshold + 13-tap downsample chain, composited during tone mapping ----
  if (want_bloom)
    for (int i = 0; i < kBloomLevels; ++i) {
      const ResourceHandle src = i == 0 ? lit : bloom_img[i - 1], dst = bloom_img[i];
      g.add_pass("bloom_down", QueueType::Graphics, [=](PassBuilder& b) { b.read(src, Usage::ShaderRead); b.write(dst, Usage::ColorTarget); },
                 [=, this](PassContext& c) {
                   auto& vkb = static_cast<VulkanBackend&>(c.backend);
                   ImageRef si = vkb.image(src);
                   PostConstants pcs = blank();
                   pcs.tex[0] = sampled(vkb, src, vkb.linear_sampler());
                   pcs.p[0] = 1.f / float(si.width);
                   pcs.p[1] = 1.f / float(si.height);
                   pcs.p[2] = i == 0 ? opt.bloom_threshold : -1.f;
                   pcs.p[3] = 0.5f * opt.bloom_threshold + 0.01f;
                   run_post(vkb, bloom_pipeline_, vkb.image(dst), pcs);
                 });
    }

  g.add_pass("tonemap", QueueType::Graphics,
             [=](PassBuilder& b) {
               b.read(lit, Usage::ShaderRead);
               if (want_bloom)
                 for (int i = 0; i < kBloomLevels; ++i) b.read(bloom_img[i], Usage::ShaderRead);
               if (ae_out.valid()) b.read(ae_out, Usage::ShaderRead);
               b.write(target, Usage::ColorTarget);
             },
             [=, this](PassContext& c) {
               auto& vkb = static_cast<VulkanBackend&>(c.backend);
               PostConstants pcs = blank();
               pcs.tex[0] = sampled(vkb, lit, vkb.linear_sampler());
               if (want_bloom) {
                 for (int i = 0; i < kBloomLevels; ++i) pcs.tex[1 + i] = sampled(vkb, bloom_img[i], vkb.linear_sampler());
                 pcs.p[0] = opt.bloom_intensity;
               }
               pcs.p[1] = opt.exposure; pcs.p[2] = opt.contrast; pcs.p[3] = opt.saturation; pcs.p[4] = opt.vignette;
               if (ae_out.valid()) pcs.tex[5] = sampled(vkb, ae_out, nearest_);
               ImageRef tgt = vkb.image(target);
               run_post(vkb, tonemap_pipeline(tgt.format), tgt, pcs);
               for (uint32_t slot : st->transient_slots) vkb.bindless_remove_image(slot);
               st->transient_slots.clear();
             });
  if (ae_out.valid())
    g.add_pass("ae_store", QueueType::Graphics, [=](PassBuilder& b) { b.read(ae_out, Usage::TransferSrc); b.write(ae_hist, Usage::TransferDst); },
               [=](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 ImageRef src = vkb.image(ae_out), dst = vkb.image(ae_hist);
                 VkImageCopy r{};
                 r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                 r.extent = {1, 1, 1};
                 vkCmdCopyImage(vkb.cmd(), src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
               });
  return stats;
}

}  // namespace ignis
