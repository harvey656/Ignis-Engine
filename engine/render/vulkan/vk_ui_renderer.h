// Runtime UI on the Vulkan backend: draws a ui::UiFrame (engine/ui/draw.h) into a render-graph colour target as the last pass (after tone mapping), with
// straight-alpha blending. Owns the glyph-atlas texture and the images UI nodes refer to (UiTextureId = Node::texture).
#pragma once
#include <cstdint>
#include <vector>

#include "ui/draw.h"
#include "vk_backend.h"

namespace ignis {

class VkUiRenderer {
public:
  // Rebuilds the pipelines when the backend's shader library changed (hot reload: docs/SHADERS.md).
  void reload_shaders();
  explicit VkUiRenderer(VulkanBackend& be);   // needs bindless (VulkanBackend::bindless_supported()); throws std::runtime_error otherwise
  ~VkUiRenderer();
  VkUiRenderer(const VkUiRenderer&) = delete;
  VkUiRenderer& operator=(const VkUiRenderer&) = delete;

  // RGBA8 pixels (straight alpha, sRGB-authored). Returns the id to put in ui::Node::texture; blocks until uploaded (load-time call).
  uint32_t add_texture(const uint8_t* rgba, uint32_t width, uint32_t height);
  void remove_texture(uint32_t id);   // waits for the GPU

  // Adds a "ui" pass to `g` that draws `frame` onto `target` (a colour-target image of frame.width x frame.height). The target keeps its contents unless
  // `clear` (4 floats, RGBA) is given. The frame and atlas must stay alive until the graph has executed. Uploads the atlas first when it changed (this
  // waits for the GPU: it happens when new glyphs appear, not every frame).
  void add_pass(RenderGraph& g, ResourceHandle target, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float* clear = nullptr);
  // Whole frame into the backbuffer (acquire() must have succeeded): clear, then the UI.
  void render(VulkanBackend& be, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float clear[4]);

private:
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    uint32_t slot = ~0u, width = 0, height = 0;
  };
  struct Buf {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  Image create_image(VkFormat fmt, uint32_t w, uint32_t h, const void* pixels, size_t bytes);
  void destroy_image(Image& i);
  void sync_atlas(ui::GlyphAtlas& atlas);
  VkPipeline pipeline(VkFormat target);
  Buf& ring(std::vector<Buf>& r, uint32_t& next, size_t bytes, VkBufferUsageFlags usage);

  VulkanBackend* be_;
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkShaderModule vs_ = VK_NULL_HANDLE, fs_ = VK_NULL_HANDLE;
  std::vector<std::pair<VkFormat, VkPipeline>> pipes_;
  uint64_t shader_gen_ = 0;
  Image atlas_;
  uint64_t atlas_revision_ = 0;
  std::vector<Image> images_;      // by texture id (image == null: free)
  std::vector<Buf> vbufs_, ibufs_;
  uint32_t vnext_ = 0, inext_ = 0;
};

}  // namespace ignis
