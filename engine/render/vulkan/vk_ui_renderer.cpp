#include "vk_ui_renderer.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>


namespace ignis {
namespace {

struct UiPush {
  float screen[2];
  uint32_t tex;
  uint32_t flags;
};

template <class F>
void submit_once(VulkanBackend& be, F&& record) {
  vk::Context& ctx = be.context();
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  pi.queueFamilyIndex = ctx.family;
  VkCommandPool pool;
  IGNIS_VK(vkCreateCommandPool(ctx.device, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cb;
  IGNIS_VK(vkAllocateCommandBuffers(ctx.device, &ai, &cb));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  IGNIS_VK(vkBeginCommandBuffer(cb, &bi));
  record(cb);
  IGNIS_VK(vkEndCommandBuffer(cb));
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  IGNIS_VK(vkQueueSubmit(ctx.queue, 1, &si, VK_NULL_HANDLE));
  IGNIS_VK(vkQueueWaitIdle(ctx.queue));
  vkDestroyCommandPool(ctx.device, pool, nullptr);
}

bool is_srgb(VkFormat f) { return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB; }

}  // namespace

VkUiRenderer::VkUiRenderer(VulkanBackend& be) : be_(&be) {
  if (!be.bindless_supported()) throw std::runtime_error("VkUiRenderer needs descriptor indexing (bindless)");
  VkDescriptorSetLayout bl = be.bindless_layout();
  VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(UiPush)};
  VkPipelineLayoutCreateInfo plc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  plc.setLayoutCount = 1;
  plc.pSetLayouts = &bl;
  plc.pushConstantRangeCount = 1;
  plc.pPushConstantRanges = &pcr;
  IGNIS_VK(vkCreatePipelineLayout(be.device(), &plc, nullptr, &layout_));
  be.defer_destroy([l = layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); });
  vs_ = be.create_shader_module(be.shaders().get("ui.vert"));
  fs_ = be.create_shader_module(be.shaders().get("ui.frag"));
  shader_gen_ = be.shaders().generation();
  vbufs_.resize(4);
  ibufs_.resize(4);
  pipeline(be.backbuffer_format_hint());
}

void VkUiRenderer::reload_shaders() {
  if (shader_gen_ == be_->shaders().generation()) return;
  be_->wait_idle();
  shader_gen_ = be_->shaders().generation();
  vs_ = be_->create_shader_module(be_->shaders().get("ui.vert"));
  fs_ = be_->create_shader_module(be_->shaders().get("ui.frag"));
  pipes_.clear();   // rebuilt on use; the old ones go with the backend
}

VkUiRenderer::~VkUiRenderer() {
  be_->wait_idle();
  vk::Context& ctx = be_->context();
  for (auto* r : {&vbufs_, &ibufs_})
    for (Buf& b : *r)
      if (b.buffer) vmaDestroyBuffer(ctx.vma, b.buffer, b.alloc);
  destroy_image(atlas_);
  for (Image& i : images_) destroy_image(i);
}

VkUiRenderer::Image VkUiRenderer::create_image(VkFormat fmt, uint32_t w, uint32_t h, const void* pixels, size_t bytes) {
  vk::Context& ctx = be_->context();
  Image g;
  g.width = w;
  g.height = h;
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = fmt;
  ii.extent = {w, h, 1};
  ii.mipLevels = 1;
  ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo ac{};
  ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  IGNIS_VK(vmaCreateImage(ctx.vma, &ii, &ac, &g.image, &g.alloc, nullptr));
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = std::max<size_t>(bytes, 4);
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VmaAllocationCreateInfo sc{};
  sc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  sc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
  VkBuffer stg;
  VmaAllocation stg_alloc;
  VmaAllocationInfo info{};
  IGNIS_VK(vmaCreateBuffer(ctx.vma, &bi, &sc, &stg, &stg_alloc, &info));
  std::memcpy(info.pMappedData, pixels, bytes);
  vmaFlushAllocation(ctx.vma, stg_alloc, 0, VK_WHOLE_SIZE);
  be_->wait_idle();
  submit_once(*be_, [&](VkCommandBuffer cb) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.image = g.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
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
    VkBufferImageCopy r{};
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(cb, stg, g.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
    b.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cb, &di);
  });
  vmaDestroyBuffer(ctx.vma, stg, stg_alloc);
  VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = g.image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = fmt;
  vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  IGNIS_VK(vkCreateImageView(ctx.device, &vi, nullptr, &g.view));
  g.slot = be_->bindless_add_image(g.view);
  return g;
}

void VkUiRenderer::destroy_image(Image& i) {
  if (!i.image) return;
  be_->wait_idle();
  be_->bindless_remove_image(i.slot);
  vkDestroyImageView(be_->device(), i.view, nullptr);
  vmaDestroyImage(be_->context().vma, i.image, i.alloc);
  i = Image{};
}

uint32_t VkUiRenderer::add_texture(const uint8_t* rgba, uint32_t w, uint32_t h) {
  Image img = create_image(VK_FORMAT_R8G8B8A8_UNORM, w, h, rgba, size_t(w) * h * 4);
  for (size_t i = 0; i < images_.size(); ++i)
    if (!images_[i].image) { images_[i] = img; return uint32_t(i); }
  images_.push_back(img);
  return uint32_t(images_.size() - 1);
}

void VkUiRenderer::remove_texture(uint32_t id) {
  if (id < images_.size()) destroy_image(images_[id]);
}

void VkUiRenderer::sync_atlas(ui::GlyphAtlas& atlas) {
  if (atlas_.image && atlas_revision_ == atlas.revision() && atlas_.width == atlas.width()) return;
  destroy_image(atlas_);   // simple and rare: new glyphs appear in bursts, then the atlas settles
  atlas_ = create_image(VK_FORMAT_R8_UNORM, atlas.width(), atlas.height(), atlas.pixels(), size_t(atlas.width()) * atlas.height());
  atlas_revision_ = atlas.revision();
  uint32_t x, y, w, h;
  while (atlas.take_dirty(&x, &y, &w, &h)) {}
}

VkPipeline VkUiRenderer::pipeline(VkFormat fmt) {
  for (auto& p : pipes_)
    if (p.first == fmt) return p.second;
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_, "main", nullptr};
  stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs_, "main", nullptr};
  VkVertexInputBindingDescription bind{0, sizeof(ui::UiVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription attrs[5];
  for (uint32_t i = 0; i < 5; ++i) attrs[i] = {i, 0, VK_FORMAT_R32G32B32A32_SFLOAT, i * 16};
  VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vin.vertexBindingDescriptionCount = 1;
  vin.pVertexBindingDescriptions = &bind;
  vin.vertexAttributeDescriptionCount = 5;
  vin.pVertexAttributeDescriptions = attrs;
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vps.viewportCount = vps.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
  rs.lineWidth = 1.f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  VkPipelineColorBlendAttachmentState cba{};
  cba.colorWriteMask = 0xF;
  cba.blendEnable = VK_TRUE;
  cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  cba.colorBlendOp = VK_BLEND_OP_ADD;
  cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  cba.alphaBlendOp = VK_BLEND_OP_ADD;
  VkPipelineColorBlendStateCreateInfo cbs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cbs.attachmentCount = 1;
  cbs.pAttachments = &cba;
  VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  ds.dynamicStateCount = 2;
  ds.pDynamicStates = dyn;
  VkPipelineRenderingCreateInfo rc{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rc.colorAttachmentCount = 1;
  rc.pColorAttachmentFormats = &fmt;
  VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rc};
  pi.stageCount = 2;
  pi.pStages = stages;
  pi.pVertexInputState = &vin;
  pi.pInputAssemblyState = &ia;
  pi.pViewportState = &vps;
  pi.pRasterizationState = &rs;
  pi.pMultisampleState = &ms;
  pi.pDepthStencilState = &dss;
  pi.pColorBlendState = &cbs;
  pi.pDynamicState = &ds;
  pi.layout = layout_;
  VkPipeline p;
  IGNIS_VK(vkCreateGraphicsPipelines(be_->device(), be_->pipeline_cache(), 1, &pi, nullptr, &p));
  be_->defer_destroy([p](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
  pipes_.push_back({fmt, p});
  return p;
}

VkUiRenderer::Buf& VkUiRenderer::ring(std::vector<Buf>& r, uint32_t& next, size_t bytes, VkBufferUsageFlags usage) {
  Buf& b = r[next++ % r.size()];
  if (b.capacity < bytes) {
    vk::Context& ctx = be_->context();
    be_->wait_idle();
    if (b.buffer) vmaDestroyBuffer(ctx.vma, b.buffer, b.alloc);
    size_t cap = std::max<size_t>(b.capacity * 2, 64 * 1024);
    while (cap < bytes) cap *= 2;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = cap;
    bi.usage = usage;
    VmaAllocationCreateInfo ac{};
    ac.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    ac.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    IGNIS_VK(vmaCreateBuffer(ctx.vma, &bi, &ac, &b.buffer, &b.alloc, &info));
    b.ptr = info.pMappedData;
    b.capacity = cap;
  }
  return b;
}

void VkUiRenderer::add_pass(RenderGraph& g, ResourceHandle target, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float* clear) {
  sync_atlas(atlas);
  float clr[4] = {0, 0, 0, 0};
  const bool do_clear = clear != nullptr;
  if (clear) std::memcpy(clr, clear, sizeof clr);
  g.add_pass("ui", QueueType::Graphics, [=](PassBuilder& b) { b.write(target, Usage::ColorTarget); },
             [=, this, &frame](PassContext& c) {
               auto& vkb = static_cast<VulkanBackend&>(c.backend);
               const ImageRef tgt = vkb.image(target);
               VkCommandBuffer cb = vkb.cmd();
               VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
               ca.imageView = tgt.view;
               ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
               ca.loadOp = do_clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
               ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
               ca.clearValue.color = {{clr[0], clr[1], clr[2], clr[3]}};
               VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
               ri.renderArea = {{0, 0}, {tgt.width, tgt.height}};
               ri.layerCount = 1;
               ri.colorAttachmentCount = 1;
               ri.pColorAttachments = &ca;
               vkCmdBeginRendering(cb, &ri);
               if (!frame.batches.empty() && !frame.indices.empty()) {
                 Buf& vb = ring(vbufs_, vnext_, frame.vertices.size() * sizeof(ui::UiVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
                 Buf& ib = ring(ibufs_, inext_, frame.indices.size() * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
                 std::memcpy(vb.ptr, frame.vertices.data(), frame.vertices.size() * sizeof(ui::UiVertex));
                 std::memcpy(ib.ptr, frame.indices.data(), frame.indices.size() * 4);
                 vmaFlushAllocation(vkb.context().vma, vb.alloc, 0, VK_WHOLE_SIZE);
                 vmaFlushAllocation(vkb.context().vma, ib.alloc, 0, VK_WHOLE_SIZE);
                 VkViewport vp{0, 0, float(tgt.width), float(tgt.height), 0, 1};
                 vkCmdSetViewport(cb, 0, 1, &vp);
                 vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline(tgt.format));
                 VkDescriptorSet set = vkb.bindless_set();
                 vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
                 VkDeviceSize off = 0;
                 vkCmdBindVertexBuffers(cb, 0, 1, &vb.buffer, &off);
                 vkCmdBindIndexBuffer(cb, ib.buffer, 0, VK_INDEX_TYPE_UINT32);
                 UiPush pc{{float(tgt.width), float(tgt.height)}, ~0u, is_srgb(tgt.format) ? 1u : 0u};
                 for (const ui::UiBatch& b : frame.batches) {
                   if (b.index_count == 0) continue;
                   int32_t x = std::clamp(b.clip[0], 0, int32_t(tgt.width)), y = std::clamp(b.clip[1], 0, int32_t(tgt.height));
                   int32_t w = std::clamp(b.clip[2], 0, int32_t(tgt.width) - x), h = std::clamp(b.clip[3], 0, int32_t(tgt.height) - y);
                   if (w <= 0 || h <= 0) continue;
                   VkRect2D sc{{x, y}, {uint32_t(w), uint32_t(h)}};
                   vkCmdSetScissor(cb, 0, 1, &sc);
                   uint32_t slot = ~0u;
                   if (b.texture == ui::kAtlasTexture) slot = atlas_.slot;
                   else if (b.texture != ui::kSolidTexture && b.texture < images_.size()) slot = images_[b.texture].slot;
                   if (b.texture != ui::kSolidTexture && slot == ~0u) continue;   // unknown texture: skip rather than sample garbage
                   pc.tex = slot;
                   vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
                   vkCmdDrawIndexed(cb, b.index_count, 1, b.first_index, 0, 0);
                 }
               }
               vkCmdEndRendering(cb);
             });
}

void VkUiRenderer::render(VulkanBackend& be, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float clear[4]) {
  RenderGraph g;
  auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
  add_pass(g, bb, frame, atlas, clear);
  be.bind_backbuffer(bb);
  CompiledGraph plan = g.compile();
  g.execute(plan, be);
}

}  // namespace ignis
