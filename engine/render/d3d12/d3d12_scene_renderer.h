// D3D12 counterpart of VkSceneRenderer: same SceneAssets, same DrawList/DrawConstants, same lighting; HLSL (SM 5.1,
// compiled at startup) instead of GLSL. Meshes live in default-heap vertex/index buffers, textures (with their CPU mip
// chains) in default-heap textures registered in the backend's bindless table; the forward pass renders into an RGBA16F
// target with a D32 depth buffer, then a tonemap pass writes the backbuffer.
#pragma once
#include <vector>

#include "d3d12_backend.h"
#include "render/scene_assets.h"
#include "render/scene_view.h"

namespace ignis {

class D3D12SceneRenderer {
public:
  // Uploads `assets` (blocking, load time). Needs bindless (resource binding tier 3): throws std::runtime_error
  // otherwise. `assets` must outlive the renderer, and the renderer must be destroyed before the backend.
  D3D12SceneRenderer(D3D12Backend& be, const SceneAssets& assets);
  ~D3D12SceneRenderer();
  D3D12SceneRenderer(const D3D12SceneRenderer&) = delete;
  D3D12SceneRenderer& operator=(const D3D12SceneRenderer&) = delete;

  // acquire() must have succeeded. Propagate transforms before calling.
  SceneRenderStats render(D3D12Backend& be, World& world, Entity camera, const float clear_color[3] = nullptr);

private:
  struct GpuMesh {
    ComPtr<ID3D12Resource> vertices, indices;
    D3D12_VERTEX_BUFFER_VIEW vbv{};
    D3D12_INDEX_BUFFER_VIEW ibv{};
  };
  ComPtr<ID3D12Resource> upload_texture(D3D12Backend& be, const TextureData& t);
  ComPtr<ID3D12Resource> upload_buffer(D3D12Backend& be, const void* data, size_t size);
  uint32_t texture_slot(const MaterialData& m) const;

  D3D12Backend* be_;
  const SceneAssets* assets_;
  std::vector<GpuMesh> meshes_;
  std::vector<ComPtr<ID3D12Resource>> textures_;
  std::vector<uint32_t> slots_;        // every bindless slot we own (released in the destructor)
  std::vector<uint32_t> tex_slot_;     // texture index -> slot (kNone if unused)
  uint32_t white_slot_ = 0;
  ComPtr<ID3D12Resource> white_;
  ComPtr<ID3D12PipelineState> pso_[2][2];  // [blend][double_sided]
  ComPtr<ID3D12PipelineState> tone_pso_;
};

}  // namespace ignis
