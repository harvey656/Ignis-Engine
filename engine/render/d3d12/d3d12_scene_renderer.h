// D3D12 counterpart of VkSceneRenderer: same SceneAssets, same DrawList/DrawConstants, same lighting; HLSL (SM 5.1,
// compiled at startup) instead of GLSL. Meshes live in default-heap vertex/index buffers, textures (with their CPU mip
// chains) in default-heap textures registered in the backend's bindless table; the forward pass renders into an RGBA16F
// target with a D32 depth buffer, then a tonemap pass writes the backbuffer.
#pragma once
#include <unordered_map>
#include <vector>

#include "d3d12_backend.h"
#include "render/particle_view.h"
#include "render/scene_assets.h"
#include "render/scene_view.h"

namespace ignis {

class D3D12SceneRenderer {
public:
  // Pipelines only; no content until set_assets()+sync(). Needs bindless (resource binding tier 3): throws
  // std::runtime_error otherwise. The renderer must be destroyed before the backend.
  // Rebuilds every pipeline from the backend's shader library when its code changed (hot reload: docs/SHADERS.md). Waits for the GPU;
  // throws if a pipeline cannot be built (callers then ShaderLibrary::revert_last() and call this again).
  void reload_shaders();
  // Material graphs (SceneAssets::material_graphs, docs/MATERIALS.md): pipelines are built when a graph first appears or its code changes
  // (at the next add_passes). A graph that does not compile draws as its plain material; the errors are kept here.
  const std::string& material_graph_log() const { return graph_log_; }
  uint32_t material_graph_pipelines() const;
  uint32_t material_graph_builds() const { return graph_builds_; }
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
  // Morph targets are blended by a compute pass at the start of the frame (meshes with at most this many targets; 0 = CPU path). Pass it to update_morphs.
  uint32_t gpu_morph_targets() const { return morph_pso_ ? 24u : 0u; }

  // Adds "forward" (HDR colour + depth, transient, sized like the target) and "tonemap" (into `target`, a colour-target
  // image of width x height) passes to `g`. The graph must be executed before the World changes.
  SceneRenderStats add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle target, uint32_t width, uint32_t height,
                              const SceneRenderOptions& opt);

  // Whole frame into the backbuffer (acquire() must have succeeded). Propagate transforms before calling.
  SceneRenderStats render(D3D12Backend& be, World& world, Entity camera, const float clear_color[3] = nullptr);
  // Same with full options (environment, shadows); `opt.draw_scene` is set from the camera.
  SceneRenderStats render(D3D12Backend& be, World& world, Entity camera, const SceneRenderOptions& opt);

  // GPU particle simulation (render/particle_gpu.h): test hook. While on, every frame copies the state of each GPU emitter into host memory; after the frame
  // has been submitted, particle_state() (which waits for the device to go idle) returns the 18-word records of the emitter's slots (dead slots have age >= life).
  void set_particle_readback(bool on) { gpu_readback_ = on; }
  bool particle_state(uint64_t key, uint32_t emitter, std::vector<float>* words);
  size_t gpu_particle_sets() const { return gpu_sets_.size(); }
  bool gpu_particles_supported() const { return psim_pso_ != nullptr; }

  // GPU-driven cluster draws (cluster/cluster.h): true when the cull shader and the indirect-draw signature were created; otherwise clustered submeshes draw
  // their full-detail level like ordinary ones.
  bool gpu_clusters() const { return cull_pso_ != nullptr && cl_sig_ != nullptr; }
  // Test hook. While on, each frame copies the cluster-selection counters to host memory; cluster_selected() (waits for the device) returns, per cull job of the last
  // frame in the order jobs were made (draw-list opaque, blend, then shadow tiles), how many clusters were chosen.
  void set_cluster_readback(bool on) { cl_readback_on_ = on; }
  std::vector<uint32_t> cluster_selected();   // per job: clusters drawn (both phases)
  GpuCullReport cull_report();                // the last frame's jobs by kind, and how many were culled completely (needs set_cluster_readback(true))
  std::vector<uint32_t> cluster_late();       // per job: of them, the ones the second phase rescued

private:
  struct GpuMesh {
    ComPtr<ID3D12Resource> vertices, indices, skin;  // skin: SkinVertex stream (only for meshes with skinned submeshes)
    D3D12_VERTEX_BUFFER_VIEW vbv{}, skin_vbv{};
    D3D12_INDEX_BUFFER_VIEW ibv{};
    uint32_t revision = 0;  // MeshData::revision the vertex buffer reflects (morphing meshes are uploaded again when it changes)
    size_t vertex_count = 0;
    // GPU morphing (MeshData::morph_gpu): base vertices + [target][vertex] deltas as raw UAV buffers; the vertex buffer itself is a UAV target too
    ComPtr<ID3D12Resource> base, deltas;
    uint32_t slot_dst = ~0u, slot_base = ~0u, slot_delta = ~0u, targets = 0, morph_flags = 0;
    float pending_w[24] = {};
    ComPtr<ID3D12Resource> clusters;  // ClusterInfo records (MeshData::clusters) for the culling shader, a raw UAV buffer
    uint32_t slot_clusters = ~0u;
    uint32_t layout_rev = 0;        // MeshData::layout_revision of the upload
    size_t icount = 0, ccount = 0;  // sizes of the uploaded MeshData (a different size on a revision change means the mesh was rebuilt)
  };
  void create_mesh_buffers(const MeshData& m, GpuMesh* out);
  ComPtr<ID3D12Resource> upload_texture(D3D12Backend& be, const TextureData& t);
  // `uav`: the buffer may be written by compute; `final_state`: what it is left in (vertex/index data: VB | IB, storage: UAV)
  ComPtr<ID3D12Resource> upload_buffer(D3D12Backend& be, const void* data, size_t size, bool uav = false,
                                       D3D12_RESOURCE_STATES final_state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER);
  uint32_t texture_slot(int texture) const;
  // Copies the packed scene block into the next ring buffer (growing it if needed); returns its GPU address.
  D3D12_GPU_VIRTUAL_ADDRESS upload_block(const std::vector<float>& data);
  ID3D12PipelineState* tonemap_pso(DXGI_FORMAT target_format);
  void make_pipelines();
  uint64_t shader_gen_ = ~0ull;
  // material graphs: one set of PSOs per SceneAssets::material_graphs entry
  struct GraphPsos {
    uint64_t hash = 0;   // Compiled::hash they were built for (0: none)
    bool ok = false;
    ComPtr<ID3D12PipelineState> main[2][2], skin[2][2], shadow, shadow_skin, prepass, prepass_skin;   // depth passes: graphs that write Opacity
  };
  std::vector<GraphPsos> graph_psos_;
  uint64_t graph_shader_gen_ = ~0ull;
  uint32_t graph_builds_ = 0;
  std::string graph_log_;
  ComPtr<ID3DBlob> mesh_vs_, mesh_skin_vs_, shadow_vs_, shadow_skin_vs_, prepass_vs_, prepass_skin_vs_;
  void update_graphs();

  D3D12Backend* be_;
  const SceneAssets* assets_ = nullptr;
  std::vector<GpuMesh> meshes_;
  ComPtr<ID3D12PipelineState> morph_pso_;  // null: the HLSL did not compile, the CPU path is used
  std::vector<uint32_t> morph_pending_;    // meshes whose weights changed since the last frame
  std::vector<ComPtr<ID3D12Resource>> textures_;
  std::vector<uint32_t> slots_;        // bindless slots of asset textures (released with the content)
  std::vector<uint32_t> tex_rev_;      // TextureData::revision of each upload
  std::vector<uint32_t> tex_slot_;     // texture index -> slot (kNone if unused)
  uint32_t white_slot_ = 0;
  ComPtr<ID3D12Resource> white_;
  ComPtr<ID3D12PipelineState> pso_[2][2];  // [blend][double_sided]
  ComPtr<ID3D12PipelineState> skin_pso_[2][2], shadow_skin_pso_, prepass_skin_pso_;  // skinning vertex stage + second vertex stream
  ComPtr<ID3D12PipelineState> shadow_pso_, sky_pso_, prepass_pso_, taa_pso_, ssao_pso_, blur_pso_, bloom_pso_, dof_pso_;
  // HDR environment map currently on the GPU (cached by EnvironmentMap::id)
  uint64_t env_id_ = 0;
  ComPtr<ID3D12Resource> env_tex_;
  uint32_t env_slot_ = ~0u;
  void release_env();
  uint64_t sky_id_ = 0;                       // the physical sky's tables (SkyFrame), uploaded when lut_id changes
  ComPtr<ID3D12Resource> sky_view_tex_, sky_aer_tex_;
  uint32_t sky_view_slot_ = ~0u, sky_aer_slot_ = ~0u;
  void release_sky();
  uint64_t gi_id_ = 0;                        // Lumina GI probe atlases (GiFrame), uploaded when its id changes
  ComPtr<ID3D12Resource> gi_irr_tex_, gi_dist_tex_;
  uint32_t gi_irr_slot_ = ~0u, gi_dist_slot_ = ~0u;
  void release_gi();
  uint64_t cloud_id_ = 0;                     // the cloud noise (SkyFrame::cloud_noise), uploaded once per id
  ComPtr<ID3D12Resource> cloud_tex_, cloud_detail_tex_;
  uint32_t cloud_slot_ = ~0u, cloud_detail_slot_ = ~0u;
  void release_clouds();
  // TAA history (RGBA16F, owned here, imported into the graph each frame)
  ComPtr<ID3D12Resource> hist_;
  uint32_t hist_w_ = 0, hist_h_ = 0;
  bool hist_valid_ = false;
  Mat4 prev_vp_{};
  MotionHistory motion_;
  uint32_t taa_frame_ = 0;
  void ensure_history(uint32_t w, uint32_t h);
  void release_history();
  // the clouds' own pass (SkyFrame::cloud_resolution / cloud_temporal): its history (RGBA16F at the pass's size), last frame's
  // view-projection and a frame count for the moving ray offsets
  ComPtr<ID3D12PipelineState> cloud_pso_;
  ComPtr<ID3D12PipelineState> shafts_pso_;  // light shafts (ShaftsPS): the rays, and their composite
  ComPtr<ID3D12Resource> cloud_hist_;
  uint32_t cloud_hist_w_ = 0, cloud_hist_h_ = 0;
  bool cloud_hist_valid_ = false;
  Mat4 cloud_prev_vp_{};
  uint32_t cloud_frame_ = 0;
  void ensure_cloud_history(uint32_t w, uint32_t h);
  void release_cloud_history();
  // auto exposure: last frame's exposure (log2, R32F 1 x 1), the metering and adaptation pipelines
  ComPtr<ID3D12Resource> ae_hist_;
  bool ae_valid_ = false;
  ComPtr<ID3D12PipelineState> ae_lum_pso_, ae_adapt_pso_;
  void ensure_ae();
  void release_ae();
  struct BlockBuf {
    ComPtr<ID3D12Resource> resource;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  static constexpr int kBlockRing = 4;
  BlockBuf blocks_[kBlockRing];
  uint32_t block_next_ = 0;
  // particles: one PSO per blend mode; instance data goes through a ring of upload buffers used as vertex buffers
  ComPtr<ID3D12PipelineState> particle_pso_[3];
  struct ParticleBuf {
    ComPtr<ID3D12Resource> resource;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  ParticleBuf particle_bufs_[4];
  uint32_t particle_next_ = 0;
  D3D12_VERTEX_BUFFER_VIEW upload_particles(const std::vector<ParticleInstance>& instances);
  // GPU particle simulation: per effect (key) and emitter a state buffer and the instance buffer the draw reads (both UAV buffers in the bindless table); steps
  // and parameters travel through one device buffer that is filled from a ring of upload buffers every frame.
  struct GpuEmitter {
    D3D12BufferRef state, inst;
    uint32_t slot_state = ~0u, slot_inst = ~0u, capacity = 0;
    bool inst_vb = false;  // the instance buffer is in the vertex-buffer state (drawn last frame), not UAV
    D3D12HostBuffer readback{};
  };
  struct GpuSet {
    std::vector<GpuEmitter> em;
    uint64_t last_frame = 0;
  };
  std::unordered_map<uint64_t, GpuSet> gpu_sets_;
  uint64_t gpu_frame_ = 0;
  ParticleBuf gpu_upload_[4];
  uint32_t gpu_upload_next_ = 0;
  D3D12BufferRef gpu_data_;
  uint32_t gpu_data_slot_ = ~0u;
  ComPtr<ID3D12PipelineState> psim_pso_;  // null: the HLSL did not compile, GPU effects are not simulated
  bool gpu_readback_ = false;
  // Cluster culling (HLSL twin of shaders/cluster_cull.comp): per frame a list of jobs (one per clustered draw and view) goes through a ring of upload buffers into
  // `cl_jobs_`; the compute pass fills `cl_cmds_` (D3D12_DRAW_INDEXED_ARGUMENTS slices) and `cl_counts_` (one counter per job), which ExecuteIndirect reads.
  ComPtr<ID3D12PipelineState> cull_pso_;
  ComPtr<ID3D12CommandSignature> cl_sig_;
  ParticleBuf cl_upload_[4];
  uint32_t cl_upload_next_ = 0;
  D3D12BufferRef cl_jobs_, cl_cmds_, cl_counts_;
  uint32_t cl_slot_jobs_ = ~0u, cl_slot_cmds_ = ~0u, cl_slot_counts_ = ~0u;
  bool cl_indirect_ = false;  // cl_cmds_ / cl_counts_ are in the indirect-argument state (drawn last frame), not UAV
  // GPU Hi-Z (kHizBuildHlsl): the pyramid of the previous frame's depth, in a bindless buffer the cull pass reads
  ComPtr<ID3D12PipelineState> hiz_pso_;
  D3D12BufferRef hiz_buf_, hiz2_buf_;   // end of last frame (phase 1 of this one) / after this frame's pre-pass (phase 2)
  uint32_t hiz2_slot_ = ~0u;
  uint32_t hiz_slot_ = ~0u, hiz_w_ = 0, hiz_h_ = 0, hiz_levels_ = 0;
  Mat4 hiz_vp_{};          // view-projection the pyramid's depth was rendered with
  bool hiz_ready_ = false; // a pyramid of hiz_w_ x hiz_h_ was recorded by an earlier frame
  // one pyramid per shadow tile (built from the shadow atlas, tested by the casters of the same tile in the next frame)
  struct ShadowHiz {
    D3D12BufferRef buf;
    uint32_t slot = ~0u, w = 0, h = 0, levels = 0;
    Mat4 vp{};
    bool perspective = false, ready = false;
  };
  std::vector<ShadowHiz> hiz_sh_;
  bool cl_readback_on_ = false;
  D3D12HostBuffer cl_readback_{};
  uint32_t cl_job_count_ = 0;
  std::vector<uint8_t> last_job_kind_;   // GpuCullReport kind per job of the last frame
  uint32_t up_meshes_ = 0;      // mesh uploads since the last frame's stats
  uint64_t up_bytes_ = 0;
  double sync_ms_ = 0.0;        // time spent in sync() since the last frame's stats
  void release_clusters();
  void release_gpu_set(GpuSet& s);
  D3D12BufferRef make_uav_buffer(uint64_t bytes);  // device buffer left in the UNORDERED_ACCESS state
  ComPtr<ID3DBlob> tone_vs_, tone_ps_;
  std::unordered_map<int, ComPtr<ID3D12PipelineState>> tone_pso_;  // by DXGI_FORMAT
};

}  // namespace ignis
