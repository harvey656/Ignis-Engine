// Forward renderer for SceneAssets + a World on the Vulkan backend: uploads meshes (device-local vertex/index
// buffers) and textures (mip chains, bindless table), then draws the culled DrawList into an HDR target with a depth
// buffer and tone-maps to the backbuffer, all through the render graph.
#pragma once
#include <vector>

#include "render/scene_assets.h"
#include "render/scene_view.h"
#include "vk_backend.h"

namespace ignis {

struct SceneRenderStats {
  uint32_t draws = 0;
  uint32_t culled = 0;
  uint32_t opaque = 0, blend = 0;
};

class VkSceneRenderer {
public:
  // Uploads `assets` (blocking; call at load time, before the frame loop). The backend must support bindless
  // (VulkanBackend::bindless_supported()); throws std::runtime_error otherwise. The renderer keeps a pointer to
  // `assets`, which must outlive it. GPU objects are released by the backend at shutdown.
  VkSceneRenderer(VulkanBackend& be, const SceneAssets& assets);

  // acquire() must have succeeded. Propagate transforms before calling. Builds and executes one frame.
  SceneRenderStats render(VulkanBackend& be, World& world, Entity camera, const float clear_color[3] = nullptr);

private:
  struct GpuMesh {
    BufferRef vertices, indices;
  };
  struct GpuTexture {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
  };
  void upload_all(VulkanBackend& be);
  GpuTexture upload_texture(VulkanBackend& be, const TextureData& t);
  void make_pipelines(VulkanBackend& be);
  uint32_t texture_slot(const MaterialData& m) const;

  const SceneAssets* assets_;
  std::vector<GpuMesh> meshes_;
  std::vector<uint32_t> slots_[3];  // [wrap mode][texture index] -> bindless slot (kNone if unused)
  uint32_t white_slot_[3] = {0, 0, 0};
  VkSampler samplers_[3] = {};
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkPipeline pipelines_[2][2] = {};  // [blend][double_sided]
  VkDescriptorSetLayout tone_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout tone_layout_ = VK_NULL_HANDLE;
  VkPipeline tone_pipe_ = VK_NULL_HANDLE;
  VkFormat hdr_format_ = VK_FORMAT_R16G16B16A16_SFLOAT;
  VkFormat depth_format_ = VK_FORMAT_D32_SFLOAT;
};

}  // namespace ignis
