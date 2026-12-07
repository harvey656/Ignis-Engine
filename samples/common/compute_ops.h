// Compute helper used by tests: runs ops.comp (generate / double / increment) over storage buffers.
#pragma once
#include <cstdint>
#include "ops.comp.spv.h"
#include "render/vulkan/vk_backend.h"

namespace ignis {

class ComputeOps {
public:
  explicit ComputeOps(VulkanBackend& be) {
    VkDevice dev = be.device();
    VkShaderModule cs = be.create_shader_module(spv_ops_comp, sizeof(spv_ops_comp));
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dl.bindingCount = 2;
    dl.pBindings = b;
    vk::check(vkCreateDescriptorSetLayout(dev, &dl, nullptr, &set_layout_), "vkCreateDescriptorSetLayout");
    be.defer_destroy([l = set_layout_](VkDevice d) { vkDestroyDescriptorSetLayout(d, l, nullptr); });
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 8};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &set_layout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pcr;
    vk::check(vkCreatePipelineLayout(dev, &pl, nullptr, &layout_), "vkCreatePipelineLayout");
    be.defer_destroy([l = layout_](VkDevice d) { vkDestroyPipelineLayout(d, l, nullptr); });
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr};
    ci.layout = layout_;
    vk::check(vkCreateComputePipelines(dev, be.pipeline_cache(), 1, &ci, nullptr, &pipeline_), "vkCreateComputePipelines");
    be.defer_destroy([p = pipeline_](VkDevice d) { vkDestroyPipeline(d, p, nullptr); });
  }

  // mode 0: out[i] = i*3+7   mode 1: out[i] = in[i]*2   mode 2: out[i] = in[i]+1
  void dispatch(VulkanBackend& be, uint32_t mode, BufferRef in, BufferRef out, uint32_t count) {
    VkDescriptorSet set = be.alloc_frame_set(set_layout_);
    VkDescriptorBufferInfo bi[2] = {{in.buffer, 0, VK_WHOLE_SIZE}, {out.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[2]{};
    for (int i = 0; i < 2; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = set;
      w[i].dstBinding = uint32_t(i);
      w[i].descriptorCount = 1;
      w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[i].pBufferInfo = &bi[i];
    }
    vkUpdateDescriptorSets(be.device(), 2, w, 0, nullptr);
    VkCommandBuffer c = be.cmd();
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    uint32_t pc[2] = {mode, count};
    vkCmdPushConstants(c, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, pc);
    vkCmdDispatch(c, (count + 63) / 64, 1, 1);
  }

private:
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkPipeline pipeline_ = VK_NULL_HANDLE;
};

}  // namespace ignis
