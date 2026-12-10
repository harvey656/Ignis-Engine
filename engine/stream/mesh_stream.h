// Mesh level-of-detail streaming on top of stream::Manager. A streamed mesh keeps only its coarsest LOD in SceneAssets (the baseline); finer LODs (compact vertex + index
// data, each about 4x the triangles of the next coarser one) come from a Source as the camera gets close, and are given back under memory pressure. The renderers follow
// MeshData::revision (counts change -> buffers are re-created), so after update() returns true call renderer.sync().
//
// LODs are watertight cuts through the cluster hierarchy (cluster/cluster.h) of every submesh, so neighbouring pieces of a submesh never crack. Static meshes only: skinned
// and morphing meshes, and meshes that are already clustered, are refused by add().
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
  };
  Manager* mgr_;
  float px_per_tri_ = 24.f;
  std::unordered_map<uint32_t, Mesh> mesh_;  // by mesh index
};

}  // namespace ignis::stream
