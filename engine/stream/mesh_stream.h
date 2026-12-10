// Mesh level-of-detail streaming on top of stream::Manager. A streamed mesh keeps only its coarsest LOD in SceneAssets (the baseline); finer LODs (compact vertex + index
// data, each about 4x the triangles of the next coarser one) come from a Source as the camera gets close, and are given back under memory pressure. The renderers follow
// MeshData::revision (counts change -> buffers are re-created), so after update() returns true call renderer.sync().
//
// LODs are watertight cuts through the cluster hierarchy (cluster/cluster.h) of every submesh, so neighbouring pieces of a submesh never crack. Static meshes only: skinned
// and morphing meshes are refused by add().
//
// Clustered meshes (cluster::clusterize(), the GPU-driven path) stream differently: the hierarchy itself is cut into stream levels by cluster level (level 0 = the finest
// clusters, the original triangles; the last one holds the roots and is the resident baseline). Each stream level carries its clusters plus the vertices no coarser level
// uses, so a far-away instance only keeps the coarse clusters and the few vertices they touch. The cull pass keeps working on the truncated hierarchy: the lowest resident
// cluster level is treated as exact (error 0), so there are no holes while finer levels are on their way. Which stream level is wanted follows from the pixel error the
// cull pass would tolerate (set_cluster_pixels) against the errors stored per level.
//
//   MeshStreamer ms(&mgr);   ms.add(assets, mesh_index, id, 4, &memory_source);   // or write_mesh_pack() once, PackSource at runtime
//   each frame:  if (ms.update(assets, draw_list, proj_scale, frame)) renderer.sync();
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/scene_view.h"
#include "stream/stream.h"

namespace ignis::stream {

// One level of detail of a mesh: compacted vertices, indices, and the index range of every submesh.
struct MeshLod {
  std::vector<Vertex> vertices;
  std::vector<uint32_t> indices;
  std::vector<uint32_t> ranges;  // per submesh: first_index, index_count
  std::vector<uint8_t> serialize() const;
  bool deserialize(const std::vector<uint8_t>& bytes);
  uint64_t triangles() const { return indices.size() / 3; }
};

// Level 0 = the mesh itself, level l keeps about 1/4^l of its triangles (never below ~16 per submesh). Fewer levels come back when the mesh is too small to simplify.
// One stream level of a clustered mesh. Vertex blocks are laid out coarse to fine in the resident vertex array (`vertex_base` = where this block starts), so a level's
// indices are absolute and stay valid whichever finer levels are resident; index blocks are laid out the same way.
struct ClusterLevel {
  struct Rec {
    ClusterInfo info;          // first_index is relative to this level's `indices`
    uint32_t submesh = 0, level = 0;  // owning submesh, hierarchy level
  };
  uint32_t vertex_base = 0;
  std::vector<Vertex> vertices;   // the vertices no coarser stream level has
  std::vector<uint32_t> indices;  // triangles of this level's clusters (absolute vertex ids), ordered by (submesh, cluster level)
  std::vector<Rec> clusters;
  std::vector<uint8_t> serialize() const;
  bool deserialize(const std::vector<uint8_t>& bytes);
};
// Splits a clusterized mesh into up to `levels` stream levels (out[0] = finest). `need` (optional) gets, per level, the largest finite parent error of its clusters: the level
// is only useful while the object-space error the cull tolerates is below it. False when the mesh is not clustered (or has no cluster_level), skinned, morphing, or too flat.
bool build_cluster_levels(const MeshData& mesh, uint32_t levels, std::vector<ClusterLevel>* out, std::vector<float>* need = nullptr);

bool build_mesh_lods(const MeshData& mesh, uint32_t levels, std::vector<MeshLod>* out);
// Writes the LODs of `meshes` (indexes into assets.meshes, id = index + id_base) as a pack readable by PackSource (level = LOD).
bool write_mesh_pack(const std::string& path, const SceneAssets& assets, const std::vector<uint32_t>& meshes, uint32_t levels, ResourceId id_base = 0);

class MeshStreamer {
 public:
  explicit MeshStreamer(Manager* manager) : mgr_(manager) {}
  // Takes mesh `index` under management with up to `levels` LODs: builds them, keeps the coarsest in `assets` and registers the resource under `id`. The Source must serve
  // build_mesh_lods() output under (id, lod); with `memory` the serialized LODs are stored there for you. False when the mesh cannot be streamed (see above) or is too small.
  bool add(SceneAssets& assets, uint32_t index, ResourceId id, uint32_t levels = 4, MemorySource* memory = nullptr);
  // Triangles on screen the mesh should have per pixel of area: lower = finer LODs wanted earlier. Default 1 triangle per 24 pixels.
  void set_pixels_per_triangle(float px) { px_per_tri_ = px; }
  // Clustered meshes: the pixel error the renderer's cull pass tolerates (SceneRenderOptions::cluster_pixels, default 1); finer stream levels are requested once the error
  // they remove would exceed it. `margin` > 1 asks that much earlier (loads take time).
  void set_cluster_pixels(float px, float margin = 2.f) { cluster_px_ = px; cluster_margin_ = margin; }
  // Stops managing a mesh (it keeps the LOD it has now). Done automatically when someone else changes a managed mesh (its `revision` moved behind our back).
  void forget(uint32_t index);
  size_t managed() const { return mesh_.size(); }
  void forget_from(uint32_t first);   // forget(i) for every managed i >= first (the asset list was truncated)
  bool update(SceneAssets& assets, const DrawList& list, float proj_scale, uint64_t frame);
  uint32_t wanted_level(uint32_t index) const;
  uint32_t resident_level(uint32_t index) const;
  uint32_t levels(uint32_t index) const;

 private:
  struct Mesh {
    ResourceId id = 0;
    uint32_t levels = 0, wanted = 0, rev = 0;   // rev: the MeshData::revision we last wrote
    uint64_t full_tris = 0;
    std::map<uint32_t, MeshLod> coarser;  // resident LODs coarser than the one in `assets` (needed again when finer ones are evicted)
    // clustered meshes (levels = stream levels, 0 finest; the arrays below have one entry per level)
    bool clustered = false;
    std::vector<float> need;               // see build_cluster_levels()
    std::vector<uint32_t> idx_count, vtx_count;  // sizes of each level's blocks (known once it has been resident)
    std::vector<std::vector<ClusterLevel::Rec>> recs;  // clusters of the resident levels
    uint32_t finest = 0;                   // finest resident stream level
  };
  void rebuild_clusters(MeshData& m, Mesh& info);
  Manager* mgr_;
  float px_per_tri_ = 24.f;
  float cluster_px_ = 1.f, cluster_margin_ = 2.f;
  std::unordered_map<uint32_t, Mesh> mesh_;  // by mesh index
};

}  // namespace ignis::stream
