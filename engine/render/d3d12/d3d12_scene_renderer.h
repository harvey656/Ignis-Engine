// D3D12 counterpart of VkSceneRenderer: same SceneAssets, same DrawList/DrawConstants, same lighting; HLSL (SM 5.1,
// compiled at startup) instead of GLSL. Meshes live in default-heap vertex/index buffers, textures (with their CPU mip
// chains) in default-heap textures registered in the backend's bindless table; the forward pass renders into an RGBA16F
// target with a D32 depth buffer, then a tonemap pass writes the backbuffer.
#pragma once
#include <unordered_map>
#include <vector>

#include "d3d12_backend.h"
#include "render/scene_assets.h"
#include "render/scene_view.h"

namespace ignis {

class D3D12SceneRenderer {
public:
  // Pipelines only; no content until set_assets()+sync(). Needs bindless (resource binding tier 3): throws
  // std::runtime_error otherwise. The renderer must be destroyed before the backend.
  explicit D3D12SceneRenderer(D3D12Backend& be);
  // Convenience: renderer + set_assets(&assets) + sync(). `assets` must outlive the renderer.
  D3D12SceneRenderer(D3D12Backend& be, const SceneAssets& assets);
  ~D3D12SceneRenderer();
  D3D12SceneRenderer(const D3D12SceneRenderer&) = delete;
  D3D12SceneRenderer& operator=(const D3D12SceneRenderer&) = delete;

  // Switches to another asset set (frees the previous content). Call sync() afterwards.
  void set_assets(const SceneAssets* assets);
  // Uploads whatever was appended since the last sync (blocking). Existing entries must not change.
  void sync();
  void release_content();

  // Adds "forward" (HDR colour + depth, transient, sized like the target) and "tonemap" (into `target`, a colour-target
  // image of width x height) passes to `g`. The graph must be executed before the World changes.
  SceneRenderStats add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle target, uint32_t width, uint32_t height,
                              const SceneRenderOptions& opt);

  // Whole frame into the backbuffer (acquire() must have succeeded). Propagate transforms before calling.
  SceneRenderStats render(D3D12Backend& be, World& world, Entity camera, const float clear_color[3] = nullptr);
  // Same with full options (environment, shadows); `opt.draw_scene` is set from the camera.
  SceneRenderStats render(D3D12Backend& be, World& world, Entity camera, const SceneRenderOptions& opt);

private:
  struct GpuMesh {
    ComPtr<ID3D12Resource> vertices, indices, skin;  // skin: SkinVertex stream (only for meshes with skinned submeshes)
    D3D12_VERTEX_BUFFER_VIEW vbv{}, skin_vbv{};
    D3D12_INDEX_BUFFER_VIEW ibv{};
    uint32_t revision = 0;  // MeshData::revision the vertex buffer reflects (morphing meshes are uploaded again when it changes)
    size_t vertex_count = 0;
  };
  ComPtr<ID3D12Resource> upload_texture(D3D12Backend& be, const TextureData& t);
  ComPtr<ID3D12Resource> upload_buffer(D3D12Backend& be, const void* data, size_t size);
  uint32_t texture_slot(int texture) const;
  // Copies the packed scene block into the next ring buffer (growing it if needed); returns its GPU address.
  D3D12_GPU_VIRTUAL_ADDRESS upload_block(const std::vector<float>& data);
  ID3D12PipelineState* tonemap_pso(DXGI_FORMAT target_format);

  D3D12Backend* be_;
  const SceneAssets* assets_ = nullptr;
  std::vector<GpuMesh> meshes_;
  std::vector<ComPtr<ID3D12Resource>> textures_;
  std::vector<uint32_t> slots_;        // bindless slots of asset textures (released with the content)
  std::vector<uint32_t> tex_slot_;     // texture index -> slot (kNone if unused)
  uint32_t white_slot_ = 0;
  ComPtr<ID3D12Resource> white_;
  ComPtr<ID3D12PipelineState> pso_[2][2];  // [blend][double_sided]
  ComPtr<ID3D12PipelineState> skin_pso_[2][2], shadow_skin_pso_, prepass_skin_pso_;  // skinning vertex stage + second vertex stream
  ComPtr<ID3D12PipelineState> shadow_pso_, sky_pso_, prepass_pso_, taa_pso_, ssao_pso_, blur_pso_, bloom_pso_;
  // HDR environment map currently on the GPU (cached by EnvironmentMap::id)
  uint64_t env_id_ = 0;
  ComPtr<ID3D12Resource> env_tex_;
  uint32_t env_slot_ = ~0u;
  void release_env();
  // TAA history (RGBA16F, owned here, imported into the graph each frame)
  ComPtr<ID3D12Resource> hist_;
  uint32_t hist_w_ = 0, hist_h_ = 0;
  bool hist_valid_ = false;
  Mat4 prev_vp_{};
  MotionHistory motion_;
  uint32_t taa_frame_ = 0;
  void ensure_history(uint32_t w, uint32_t h);
  void release_history();
  struct BlockBuf {
    ComPtr<ID3D12Resource> resource;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  static constexpr int kBlockRing = 4;
  BlockBuf blocks_[kBlockRing];
  uint32_t block_next_ = 0;
  ComPtr<ID3DBlob> tone_vs_, tone_ps_;
  std::unordered_map<int, ComPtr<ID3D12PipelineState>> tone_pso_;  // by DXGI_FORMAT
};

}  // namespace ignis
