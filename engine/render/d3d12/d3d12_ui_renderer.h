// Runtime UI on the D3D12 backend: draws a ui::UiFrame (engine/ui/draw.h) into a render-graph colour target as the last pass (after tone mapping), with
// straight-alpha blending. Same contract as VkUiRenderer. The renderer must be destroyed before the backend.
#pragma once
#include <vector>

#include "d3d12_backend.h"
#include "ui/draw.h"

namespace ignis {

class D3D12UiRenderer {
public:
  // Rebuilds the pipelines when the backend's shader library changed (hot reload: docs/SHADERS.md).
  void reload_shaders();
  explicit D3D12UiRenderer(D3D12Backend& be);   // needs bindless (resource binding tier 3); throws std::runtime_error otherwise
  ~D3D12UiRenderer();
  D3D12UiRenderer(const D3D12UiRenderer&) = delete;
  D3D12UiRenderer& operator=(const D3D12UiRenderer&) = delete;

  // RGBA8 pixels (straight alpha, sRGB-authored). Returns the id to put in ui::Node::texture; blocks until uploaded (load-time call).
  uint32_t add_texture(const uint8_t* rgba, uint32_t width, uint32_t height);
  void remove_texture(uint32_t id);   // waits for the GPU

  // Adds a "ui" pass to `g` that draws `frame` onto `target` (a colour-target image of frame.width x frame.height). The target keeps its contents unless
  // `clear` (4 floats, RGBA) is given. The frame and atlas must stay alive until the graph has executed. Uploads the atlas first when it changed.
  void add_pass(RenderGraph& g, ResourceHandle target, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float* clear = nullptr);
  // Whole frame into the backbuffer (acquire() must have succeeded): clear, then the UI.
  void render(D3D12Backend& be, const ui::UiFrame& frame, ui::GlyphAtlas& atlas, const float clear[4]);

private:
  struct Image {
    ComPtr<ID3D12Resource> res;
    uint32_t slot = ~0u;
  };
  struct Buf {
    ComPtr<ID3D12Resource> res;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  Image create_image(DXGI_FORMAT fmt, uint32_t w, uint32_t h, const uint8_t* pixels, uint32_t bytes_per_px);
  void destroy_image(Image& i);
  void sync_atlas(ui::GlyphAtlas& atlas);
  ID3D12PipelineState* pso(DXGI_FORMAT target);
  Buf& ring(std::vector<Buf>& r, uint32_t& next, size_t bytes);

  D3D12Backend* be_;
  ComPtr<ID3DBlob> vs_, ps_;
  std::vector<std::pair<DXGI_FORMAT, ComPtr<ID3D12PipelineState>>> psos_;
  uint64_t shader_gen_ = 0;
  bool reloaded_ = false;
  Image atlas_;
  uint32_t atlas_w_ = 0;
  uint64_t atlas_revision_ = 0;
  std::vector<Image> images_;
  std::vector<Buf> vbufs_, ibufs_;
  uint32_t vnext_ = 0, inext_ = 0;
};

}  // namespace ignis
