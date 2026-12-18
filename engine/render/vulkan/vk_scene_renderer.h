// Forward PBR renderer (lights, procedural-sky ambient, one directional shadow map) for SceneAssets + a World on the Vulkan backend: uploads meshes (device-local vertex/index
// buffers) and textures (mip chains, bindless table), then draws the culled DrawList into an HDR target with a depth
// buffer and tone-maps into a target image, all through the render graph.
//
// Content is append-only between releases: set_assets() once, then call sync() whenever meshes/textures/materials were
// appended to the SceneAssets (existing entries must not change). release_content() frees every GPU object that
// sync() created (waits for the GPU).
#pragma once
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include "render/particle_view.h"
#include "render/scene_assets.h"
#include "render/scene_view.h"
#include "vk_backend.h"

namespace ignis {

class VkSceneRenderer {
public:
  // Pipelines only; no content until set_assets()+sync(). The backend must support bindless
  // (VulkanBackend::bindless_supported()); throws std::runtime_error otherwise.
  explicit VkSceneRenderer(VulkanBackend& be);
  // Convenience: renderer + set_assets(&assets) + sync(). `assets` must outlive the renderer.
  VkSceneRenderer(VulkanBackend& be, const SceneAssets& assets);
  ~VkSceneRenderer();
  VkSceneRenderer(const VkSceneRenderer&) = delete;
  VkSceneRenderer& operator=(const VkSceneRenderer&) = delete;

  // Switches to another asset set (frees the previous content). Call sync() afterwards.
  void set_assets(const SceneAssets* assets);
  // Uploads whatever was appended since the last sync (blocking), and the vertices of meshes whose MeshData::revision changed (morph targets).
  void sync();
  void release_content();
  // True when morph targets are blended by a compute pass in the frame (pass it to update_morphs); false: the CPU path uploads vertices.
  bool gpu_morph() const { return morph_pipeline_ != VK_NULL_HANDLE; }
  uint32_t gpu_morph_targets() const { return gpu_morph() ? kMaxMorphTargets : 0; }  // pass to update_morphs

  // Adds "forward" (HDR colour + depth, both transient, sized like the target) and "tonemap" (into `target`, which
  // must be a colour-target image of width x height) passes to `g`. Returns what will be drawn. The graph must be
  // executed before the draw list's World changes.
  SceneRenderStats add_passes(RenderGraph& g, World& world, const ViewSpec& view, ResourceHandle target, uint32_t width, uint32_t height,
                              const SceneRenderOptions& opt = {});

  // Whole frame into the backbuffer (acquire() must have succeeded). Propagate transforms first.
  // Rebuilds every pipeline from the backend's shader library when its code changed (be.shaders().refresh(): hot reload). Waits for
  // the GPU; throws if a pipeline cannot be built (callers then ShaderLibrary::revert_last() and call this again).
  void reload_shaders();
  // Material graphs (SceneAssets::material_graphs, docs/MATERIALS.md): pipelines are built when a graph first appears or its code changes
  // (at the next add_passes). A graph that does not compile draws as its plain material; the errors are kept here.
  const std::string& material_graph_log() const { return graph_log_; }
  uint32_t material_graph_pipelines() const;   // graphs that currently have pipelines
  uint32_t material_graph_builds() const { return graph_builds_; }   // graph pipeline sets built so far (tests: parameter changes do not rebuild)
  SceneRenderStats render(VulkanBackend& be, World& world, Entity camera, const float clear_color[3] = nullptr);
  // Same with full options (environment, shadows); `opt.draw_scene` is set from the camera.
  SceneRenderStats render(VulkanBackend& be, World& world, Entity camera, const SceneRenderOptions& opt);

  // GPU particle simulation (render/particle_gpu.h): test hook. While on, every frame copies the state of each GPU emitter into host memory; after the frame
  // has been submitted, particle_state() (which waits for the device to go idle) returns the 18-word records of the emitter's slots (dead slots have age >= life).
  void set_particle_readback(bool on) { gpu_readback_ = on; }
  bool particle_state(uint64_t key, uint32_t emitter, std::vector<float>* words);
  size_t gpu_particle_sets() const { return gpu_sets_.size(); }

  // GPU-driven cluster draws (cluster/cluster.h): true when the device can run them (vkCmdDrawIndexedIndirectCount); otherwise clustered submeshes draw their
  // full-detail level like ordinary ones.
  bool gpu_clusters() const { return cull_pipeline_ != VK_NULL_HANDLE; }
  // Test hook. While on, each frame copies the cluster-selection counters to host memory; cluster_selected() (waits for the device) returns, per cull job of the last
  // frame in the order jobs were made (draw-list opaque, blend, then shadow tiles), how many clusters were chosen.
  void set_cluster_readback(bool on) { cl_readback_on_ = on; }
  std::vector<uint32_t> cluster_selected();   // per job: clusters drawn (both phases)
  GpuCullReport cull_report();                // the last frame's jobs by kind, and how many were culled completely (needs set_cluster_readback(true))
  std::vector<uint32_t> cluster_late();       // per job: of them, the ones the second phase rescued

private:
  struct GpuMesh {
    BufferRef vertices, indices, skin;  // skin: SkinVertex stream (only for meshes with skinned submeshes)
    uint32_t revision = 0;              // MeshData::revision the vertex buffer reflects (morphing meshes are uploaded again when it changes)
    // GPU morphing (MeshData::morph_gpu): base vertices + [target][vertex] deltas + the weights, all storage buffers in the bindless table
    BufferRef base, deltas, weights;
    uint32_t slot_dst = ~0u, slot_base = ~0u, slot_delta = ~0u, slot_w = ~0u, targets = 0, morph_flags = 0;
    std::vector<float> pending_w;       // weights the next frame's morph pass writes (empty: nothing to do)
    BufferRef clusters;                 // ClusterInfo records (MeshData::clusters) for the culling shader
    uint32_t slot_clusters = ~0u;
    uint32_t layout_rev = 0;            // MeshData::layout_revision of the upload
    size_t vcount = 0, icount = 0, ccount = 0;  // sizes of the uploaded MeshData (a different size on a revision change means the mesh was rebuilt)
  };
  void create_mesh_buffers(const MeshData& m, GpuMesh* out);
  struct GpuTexture {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    uint32_t revision = 0;  // TextureData::revision this upload reflects
  };
  GpuTexture upload_texture(const TextureData& t);
  void retire_texture(GpuTexture* t);   // frees the image after the frames in flight (no GPU wait)
  void make_pipelines();
  uint64_t shader_gen_ = ~0ull;   // ShaderLibrary::generation() the pipelines were built from
  // material graphs: one set of pipelines per SceneAssets::material_graphs entry
  struct GraphPipes {
    uint64_t hash = 0;     // Compiled::hash they were built for (0: none)
    bool ok = false;
    VkPipeline main[2][2] = {}, skin[2][2] = {};   // [blend][double sided]
    VkPipeline shadow = VK_NULL_HANDLE, shadow_skin = VK_NULL_HANDLE, prepass = VK_NULL_HANDLE, prepass_skin = VK_NULL_HANDLE;   // graphs that write Opacity
  };
  std::vector<GraphPipes> graph_pipes_;
  uint64_t graph_shader_gen_ = ~0ull;
  uint32_t graph_builds_ = 0;
  std::string graph_log_;
  VkShaderModule mesh_vs_ = VK_NULL_HANDLE, mesh_skin_vs_ = VK_NULL_HANDLE, shadow_vs_ = VK_NULL_HANDLE, shadow_skin_vs_ = VK_NULL_HANDLE,
                 prepass_vs_ = VK_NULL_HANDLE, prepass_skin_vs_ = VK_NULL_HANDLE;
  void update_graphs();
  bool morph_layout_owned_ = false, psim_layout_owned_ = false, cull_layout_owned_ = false, hiz_layout_owned_ = false;
  VkPipeline tonemap_pipeline(VkFormat target_format);
  uint32_t texture_slot(const MaterialData& m, int texture) const;
  struct BlockBuf {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    void* ptr = nullptr;
    size_t capacity = 0;
    VkDescriptorSet set = VK_NULL_HANDLE;
  };
  // Copies the packed scene block into the next ring buffer (growing it if needed); returns its descriptor set.
  VkDescriptorSet upload_block(const std::vector<float>& data);

  VulkanBackend* be_;
  const SceneAssets* assets_ = nullptr;
  std::vector<GpuMesh> meshes_;
  VkPipeline morph_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout morph_layout_ = VK_NULL_HANDLE;
  std::vector<uint32_t> morph_pending_;  // meshes whose weights changed since the last frame
  std::vector<GpuTexture> textures_;
  std::vector<uint32_t> slots_[3];  // [wrap mode][texture index] -> bindless slot (kNone if unused)
  std::vector<uint32_t> owned_slots_;
  GpuTexture white_{};
  uint32_t white_slot_[3] = {0, 0, 0};
  VkSampler samplers_[3] = {};
  VkPipelineLayout layout_ = VK_NULL_HANDLE;
  VkPipeline pipelines_[2][2] = {};  // [blend][double_sided]
  VkPipeline skin_pipelines_[2][2] = {};  // same, with the skinning vertex stage (second vertex stream)
  VkPipeline shadow_pipeline_ = VK_NULL_HANDLE, shadow_skin_pipeline_ = VK_NULL_HANDLE, prepass_skin_pipeline_ = VK_NULL_HANDLE;
  VkPipeline sky_pipeline_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout block_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool block_pool_ = VK_NULL_HANDLE;
  static constexpr int kBlockRing = 4;
  BlockBuf blocks_[kBlockRing];
  uint32_t block_next_ = 0;
  VkSampler nearest_ = VK_NULL_HANDLE;
  // particles: one pipeline per blend mode; instance data goes through a ring of host-visible vertex buffers
  VkPipeline particle_pipelines_[3] = {};
  struct ParticleBuf {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  ParticleBuf particle_bufs_[4];
  uint32_t particle_next_ = 0;
  VkBuffer upload_particles(const std::vector<ParticleInstance>& instances);
  // GPU particle simulation: per effect (key) and emitter a state buffer and the instance buffer the draw reads; steps and parameters travel through one
  // device buffer that is filled from a ring of host-visible buffers every frame.
  struct GpuEmitter {
    BufferRef state, inst;
    uint32_t slot_state = ~0u, slot_inst = ~0u, capacity = 0;
    HostBuffer readback{};
  };
  struct GpuSet {
    std::vector<GpuEmitter> em;
    uint64_t last_frame = 0;
  };
  struct GpuUpload {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    void* ptr = nullptr;
    size_t capacity = 0;
  };
  std::unordered_map<uint64_t, GpuSet> gpu_sets_;
  uint64_t gpu_frame_ = 0;
  GpuUpload gpu_upload_[4];
  uint32_t gpu_upload_next_ = 0;
  BufferRef gpu_data_;
  uint32_t gpu_data_slot_ = ~0u;
  VkPipeline psim_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout psim_layout_ = VK_NULL_HANDLE;
  bool gpu_readback_ = false;
  // Cluster culling (shaders/cluster_cull.comp): per frame a list of jobs (one per clustered draw and view) goes through a ring of host buffers into `cl_jobs_`; the
  // compute pass fills `cl_cmds_` (VkDrawIndexedIndirectCommand slices) and `cl_counts_` (one counter per job), which the draws read.
  VkPipeline cull_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout cull_layout_ = VK_NULL_HANDLE;
  GpuUpload cl_upload_[4];
  uint32_t cl_upload_next_ = 0;
  BufferRef cl_jobs_, cl_cmds_, cl_counts_;
  uint32_t cl_slot_jobs_ = ~0u, cl_slot_cmds_ = ~0u, cl_slot_counts_ = ~0u;
  // GPU Hi-Z (shaders/hiz_build.comp): the pyramid of the previous frame's depth, in a bindless buffer the cull pass reads
  VkPipeline hiz_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout hiz_layout_ = VK_NULL_HANDLE;
  BufferRef hiz_buf_, hiz2_buf_;   // end of last frame (phase 1 of this one) / after this frame's pre-pass (phase 2)
  uint32_t hiz2_slot_ = ~0u;
  uint32_t hiz_slot_ = ~0u, hiz_w_ = 0, hiz_h_ = 0, hiz_levels_ = 0;
  Mat4 hiz_vp_{};          // view-projection the pyramid's depth was rendered with
  bool hiz_ready_ = false; // a pyramid of hiz_w_ x hiz_h_ was recorded by an earlier frame
  // one pyramid per shadow tile (built from the shadow atlas, tested by the casters of the same tile in the next frame)
  struct ShadowHiz {
    BufferRef buf;
    uint32_t slot = ~0u, w = 0, h = 0, levels = 0;
    Mat4 vp{};
    bool perspective = false, ready = false;
  };
  std::vector<ShadowHiz> hiz_sh_;
  bool cl_readback_on_ = false;
  HostBuffer cl_readback_{};
  uint32_t cl_job_count_ = 0;
  std::vector<uint8_t> last_job_kind_;   // GpuCullReport kind per job of the last frame
  uint32_t up_meshes_ = 0;      // mesh uploads since the last frame's stats
  uint64_t up_bytes_ = 0;
  double sync_ms_ = 0.0;        // time spent in sync() since the last frame's stats
  void release_clusters();
  void release_gpu_set(GpuSet& s);
  // HDR environment map currently on the GPU (cached by EnvironmentMap::id)
  uint64_t env_id_ = 0;
  GpuTexture env_tex_{};
  uint32_t env_slot_ = ~0u;
  void release_env();
  uint64_t sky_id_ = 0;                       // the physical sky's tables (SkyFrame), uploaded when lut_id changes
  GpuTexture sky_view_tex_{}, sky_aer_tex_{};
  uint32_t sky_view_slot_ = ~0u, sky_aer_slot_ = ~0u;
  void release_sky();
  uint64_t cloud_id_ = 0;                     // the cloud noise (SkyFrame::cloud_noise), uploaded once per id
  GpuTexture cloud_tex_{}, cloud_detail_tex_{};
  uint32_t cloud_slot_ = ~0u, cloud_detail_slot_ = ~0u;
  void release_clouds();
  uint64_t gi_id_ = 0;                        // Lumina GI probe atlases (GiFrame), uploaded when its id changes
  GpuTexture gi_irr_tex_{}, gi_dist_tex_{};
  uint32_t gi_irr_slot_ = ~0u, gi_dist_slot_ = ~0u;
  void release_gi();
  // TAA history (RGBA16F, owned here, imported into the graph each frame)
  GpuTexture hist_{};
  uint32_t hist_w_ = 0, hist_h_ = 0;
  bool hist_valid_ = false;
  Mat4 prev_vp_{};
  MotionHistory motion_;
  uint32_t taa_frame_ = 0;
  void ensure_history(uint32_t w, uint32_t h);
  void release_history();
  // the clouds' own pass (SkyFrame::cloud_resolution / cloud_temporal): its pipeline, its history (RGBA16F at the pass's size, owned here
  // and imported into the graph), last frame's view-projection and a frame count for the moving ray offsets
  VkPipeline cloud_pipeline_ = VK_NULL_HANDLE;
  VkPipeline shafts_pipeline_ = VK_NULL_HANDLE;   // light shafts (shaders/shafts.frag): the rays, and their composite
  GpuTexture cloud_hist_{};
  uint32_t cloud_hist_w_ = 0, cloud_hist_h_ = 0;
  bool cloud_hist_valid_ = false;
  Mat4 cloud_prev_vp_{};
  uint32_t cloud_frame_ = 0;
  void ensure_cloud_history(uint32_t w, uint32_t h);
  // auto exposure: last frame's exposure (log2, R32F 1 x 1), the metering and adaptation pipelines
  GpuTexture ae_hist_{};
  bool ae_valid_ = false;
  VkPipeline ae_lum_pipeline_ = VK_NULL_HANDLE, ae_adapt_pipeline_ = VK_NULL_HANDLE;
  void ensure_ae();
  void release_ae();
  // post-processing (fullscreen passes use layout_: bindless textures + scene block + 96 bytes of PostConstants)
  VkPipeline taa_pipeline_ = VK_NULL_HANDLE;
  VkPipeline prepass_pipeline_ = VK_NULL_HANDLE, ssao_pipeline_ = VK_NULL_HANDLE, blur_pipeline_ = VK_NULL_HANDLE, bloom_pipeline_ = VK_NULL_HANDLE, dof_pipeline_ = VK_NULL_HANDLE;
  VkShaderModule tone_vs_ = VK_NULL_HANDLE, tone_fs_ = VK_NULL_HANDLE;
  std::map<VkFormat, VkPipeline> tone_pipes_;
  VkFormat hdr_format_ = VK_FORMAT_R16G16B16A16_SFLOAT;
  VkFormat depth_format_ = VK_FORMAT_D32_SFLOAT;
};

}  // namespace ignis
