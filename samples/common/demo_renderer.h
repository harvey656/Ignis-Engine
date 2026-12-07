// Shared by the vk_triangle sample and the headless Vulkan test:
// draws an HDR triangle into a transient RGBA16F target, then tone-maps to the backbuffer.
#pragma once
#include "render/render_graph.h"
#include "render/vulkan/vk_backend.h"
#include "tonemap.frag.spv.h"
#include "fullscreen.vert.spv.h"
#include "triangle.frag.spv.h"
#include "triangle.vert.spv.h"

namespace ignis {

class DemoRenderer {
public:
  explicit DemoRenderer(VulkanBackend& be) {
    VkDevice dev = be.device();
    auto vs_tri = be.create_shader_module(spv_triangle_vert, sizeof(spv_triangle_vert));
    auto fs_tri = be.create_shader_module(spv_triangle_frag, sizeof(spv_triangle_frag));
    auto vs_full = be.create_shader_module(spv_fullscreen_vert, sizeof(spv_fullscreen_vert));
    auto fs_tone = be.create_shader_module(spv_tonemap_frag, sizeof(spv_tonemap_frag));

    // set 0 / binding 0: combined image sampler (HDR input of the tonemap pass)
    VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 1;
    dl.pBindings = &b;
    vk::check(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &set_layout_), "vkCreateDescriptorSetLayout");
    be.defer_destroy([l = set_layout_](VkDevice d) { vkDestroyDescriptorSetLayout(d, l, nullptr); });

    VkPipelineLayoutCreateInfo plc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    vk::check(vkCreatePipelineLayout(dev, &plc, nullptr, &layout_tri_), "vkCreatePipelineLayout");
    be.defer_destroy([l = layout_tri_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); });
    plc.setLayoutCount = 1;
    plc.pSetLayouts = &set_layout_;
    vk::check(vkCreatePipelineLayout(dev, &plc, nullptr, &layout_tone_), "vkCreatePipelineLayout");
    be.defer_destroy([l = layout_tone_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); });

    pipe_scene_ = make_pipeline(be, vs_tri, fs_tri, layout_tri_, VK_FORMAT_R16G16B16A16_SFLOAT);
    backbuffer_format_ = be.backbuffer_format_hint();
    pipe_tone_ = make_pipeline(be, vs_full, fs_tone, layout_tone_, backbuffer_format_);
  }

  // Build + compile + execute one frame through the render graph.
  void render(VulkanBackend& be, uint32_t frame_counter = 0) {
    RenderGraph g;
    auto bb = g.import_resource("backbuffer", Usage::Undefined, Usage::Present);
    auto hdr = g.create_image("hdr", {be.width(), be.height(), Format::RGBA16_FLOAT});

    g.add_pass("scene", QueueType::Graphics, [&](PassBuilder& b) { b.write(hdr, Usage::ColorTarget); },
               [&, hdr](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 begin_rendering(vkb, vkb.image(hdr), 0.02f, 0.02f, 0.04f);
                 vkCmdBindPipeline(vkb.cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_scene_);
                 vkCmdDraw(vkb.cmd(), 3, 1, 0, 0);
                 vkCmdEndRendering(vkb.cmd());
               });
    g.add_pass("tonemap", QueueType::Graphics, [&](PassBuilder& b) { b.read(hdr, Usage::ShaderRead); b.write(bb, Usage::ColorTarget); },
               [&, hdr, bb](PassContext& c) {
                 auto& vkb = static_cast<VulkanBackend&>(c.backend);
                 VkDescriptorSet set = vkb.alloc_frame_set(set_layout_);
                 VkDescriptorImageInfo ii{vkb.linear_sampler(), vkb.image(hdr).view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                 VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                 w.dstSet = set;
                 w.descriptorCount = 1;
                 w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                 w.pImageInfo = &ii;
                 vkUpdateDescriptorSets(vkb.device(), 1, &w, 0, nullptr);
                 begin_rendering(vkb, vkb.image(bb), 0, 0, 0);
                 vkCmdBindPipeline(vkb.cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_tone_);
                 vkCmdBindDescriptorSets(vkb.cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, layout_tone_, 0, 1, &set, 0, nullptr);
                 vkCmdDraw(vkb.cmd(), 3, 1, 0, 0);
                 vkCmdEndRendering(vkb.cmd());
               });
    (void)frame_counter;
    be.bind_backbuffer(bb);
    last_plan_ = g.compile();
    g.execute(last_plan_, be);
  }

  const CompiledGraph& last_plan() const { return last_plan_; }

private:
  static void begin_rendering(VulkanBackend& be, const ImageRef& target, float r, float g, float b) {
    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = target.view;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.clearValue.color = {{r, g, b, 1.0f}};
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {target.width, target.height}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    vkCmdBeginRendering(be.cmd(), &ri);
    VkViewport vp{0, 0, float(target.width), float(target.height), 0, 1};
    VkRect2D sc{{0, 0}, {target.width, target.height}};
    vkCmdSetViewport(be.cmd(), 0, 1, &vp);
    vkCmdSetScissor(be.cmd(), 0, 1, &sc);
  }

  static VkPipeline make_pipeline(VulkanBackend& be, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout,
                                  VkFormat color_format) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = vps.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState cba{};
    cba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2;
    ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rc{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rc.colorAttachmentCount = 1;
    rc.pColorAttachmentFormats = &color_format;
    VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rc};
    pi.stageCount = 2;
    pi.pStages = stages;
    pi.pVertexInputState = &vin;
    pi.pInputAssemblyState = &ia;
    pi.pViewportState = &vps;
    pi.pRasterizationState = &rs;
    pi.pMultisampleState = &ms;
    pi.pColorBlendState = &cb;
    pi.pDynamicState = &ds;
    pi.layout = layout;
    VkPipeline p;
    vk::check(vkCreateGraphicsPipelines(be.device(), VK_NULL_HANDLE, 1, &pi, nullptr, &p), "vkCreateGraphicsPipelines");
    be.defer_destroy([p](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
    return p;
  }

  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_tri_ = VK_NULL_HANDLE, layout_tone_ = VK_NULL_HANDLE;
  VkPipeline pipe_scene_ = VK_NULL_HANDLE, pipe_tone_ = VK_NULL_HANDLE;
  VkFormat backbuffer_format_ = VK_FORMAT_UNDEFINED;
  CompiledGraph last_plan_;
};

}  // namespace ignis
