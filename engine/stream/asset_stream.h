// AssetStreamer: textures and meshes of a SceneAssets under streaming, including the ones added later (glTF loaded by a script, assets a system appends while the game runs).
// adopt() looks at what was appended since the last call and takes the big textures (spilled to pack files, baseline kept resident) and the dense static meshes (LODs from memory)
// under a TextureStreamer / MeshStreamer; update() drives both from the frame's draw list. Assets someone else rewrites later (a painted terrain, morphing) are let go
// automatically, and `exclude` lets the host keep known generated assets (terrain chunks, voxel meshes, water) out from the start.
//
//   AssetStreamer as(opt);   as.exclude = ...;
//   each frame:  as.adopt(assets);  if (as.update(assets, draw_list, proj_scale, frame)) renderer.sync();
#pragma once
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "stream/mesh_stream.h"
#include "stream/texture_stream.h"

namespace ignis::stream {

struct AssetStreamOptions {
  uint64_t texture_budget = 256ull << 20;   // streamed (non-baseline) texture bytes resident
  uint64_t mesh_budget = 128ull << 20;
  uint32_t workers = 2;                     // 0 = load inside update() (deterministic)
  uint32_t min_texture_size = 256;          // textures with a larger side are streamed
  uint32_t texture_baseline = 64;           // largest side kept resident
  uint32_t min_mesh_triangles = 4096;
  uint32_t mesh_levels = 4;
  std::string spill_dir;                    // where texture packs go (default: the system temp directory)
};

class AssetStreamer {
 public:
  explicit AssetStreamer(const AssetStreamOptions& opt = {});
  ~AssetStreamer();
  AssetStreamer(const AssetStreamer&) = delete;
  AssetStreamer& operator=(const AssetStreamer&) = delete;

  // Called when there are new assets, before they are looked at: set (*skip_mesh)[i] / (*skip_texture)[i] = 1 for assets that must never be streamed. Vectors are sized to the asset counts.
  std::function<void(const SceneAssets&, std::vector<char>* skip_mesh, std::vector<char>* skip_texture)> exclude;

  // Takes new assets under streaming (cheap when nothing was appended). Call after anything that adds assets and before the renderer uploads them for the first time.
  void adopt(SceneAssets& assets);
  bool update(SceneAssets& assets, const DrawList& list, float proj_scale, uint64_t frame);

  struct Stats { size_t textures = 0, meshes = 0; StreamStats texture_io, mesh_io; };
  Stats stats() const;
  TextureStreamer& textures() { return *tex_stream_; }
  MeshStreamer& meshes() { return *mesh_stream_; }

 private:
  class PackSet;
  AssetStreamOptions opt_;
  std::unique_ptr<PackSet> packs_;
  std::unique_ptr<MemorySource> mesh_src_;
  std::unique_ptr<Manager> tex_mgr_, mesh_mgr_;
  std::unique_ptr<TextureStreamer> tex_stream_;
  std::unique_ptr<MeshStreamer> mesh_stream_;
  size_t seen_textures_ = 0, seen_meshes_ = 0;
  uint32_t batch_ = 0;
};

}  // namespace ignis::stream
