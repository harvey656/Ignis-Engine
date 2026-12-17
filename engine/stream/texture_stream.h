// Texture mip streaming on top of stream::Manager. A streamed texture keeps only its coarsest mips in SceneAssets (the baseline); finer mips are requested from a Source as the
// scene needs them, and given back when the budget runs out. The renderers need no changes: each change of the resident mips rewrites the TextureData (width / height / mips)
// and bumps `revision`, which they already follow by uploading the texture again (so the GPU holds only the resident chain).
//
//   MemorySource / PackSource src;  Manager mgr(&src, opt);  TextureStreamer ts(&mgr);
//   ts.add(assets, texture_index, id);                  // `id` names the mips in the Source (write_texture_pack() makes a pack of them)
//   each frame, after building the draw list:  if (ts.update(assets, draw_list, viewport_height, proj_scale, frame)) renderer.sync();
//
// How much detail a texture needs: for every draw item that uses it, texels per metre (from the texture size and the mesh's uv density) against pixels per metre at the item's
// distance gives the mip the GPU would sample; the finest wanted mip over all items is the demand, 1 / distance of the nearest user its priority. Override with set_hint().
#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "render/scene_view.h"
#include "stream/stream.h"

namespace ignis::stream {

// Writes the mip chains of `textures` (indexes into assets.textures, id = index + id_base) as a pack readable by PackSource. Mip i of a texture is level i.
bool write_texture_pack(const std::string& path, const SceneAssets& assets, const std::vector<uint32_t>& textures, ResourceId id_base = 0);

struct TextureHint {
  float uv_per_metre = 0;   // > 0: the texture repeats this often per metre of surface (overrides the estimate from the mesh)
  float bias = 0;           // added to the wanted mip (positive = coarser, saves memory)
  bool pinned = false;      // never streamed down: keep fully resident
};

class TextureStreamer {
 public:
  explicit TextureStreamer(Manager* manager) : mgr_(manager) {}
  // Takes texture `index` under management: finer mips than `baseline_size` (largest side kept resident, default 64) are dropped from `assets` (they must be available from the
  // manager's Source under `id`, level = mip). The texture must have a full mip chain.
  bool add(SceneAssets& assets, uint32_t index, ResourceId id, uint32_t baseline_size = 64);
  void set_hint(uint32_t index, const TextureHint& h) { hints_[index] = h; }
  // Stops managing a texture (it keeps the mips it has now). Done automatically when someone else rewrites a managed texture (its `revision` changed behind our back).
  void forget(uint32_t index);
  size_t managed() const { return tex_.size(); }
  void forget_from(uint32_t first);   // forget(i) for every managed i >= first (the asset list was truncated)
  // Registers the demand of the frame's draw list, runs the manager and applies finished loads / evictions to `assets`. `proj_scale` = viewport height / (2 tan(fov/2)) pixels
  // per metre at one metre. Returns true when any texture changed (call the renderer's sync()).
  bool update(SceneAssets& assets, const DrawList& list, float proj_scale, uint64_t frame);
  // The mip each streamed texture would ideally have this frame (for tools / tests).
  uint32_t wanted_level(uint32_t index) const;
  uint32_t resident_level(uint32_t index) const;
  uint32_t levels(uint32_t index) const;

 private:
  struct Tex {
    ResourceId id = 0;
    uint32_t width = 0, height = 0, levels = 0;   // the full texture
    uint32_t wanted = 0, rev = 0;   // rev: the TextureData::revision we last wrote
    bool half_float = false;
    TextureFormat format = TextureFormat::RGBA8;
  };
  float mesh_uv_density(const SceneAssets& assets, uint32_t mesh, uint32_t submesh);
  Manager* mgr_;
  std::unordered_map<uint32_t, Tex> tex_;               // by texture index
  std::unordered_map<uint32_t, TextureHint> hints_;
  std::unordered_map<uint64_t, float> density_;         // (mesh, submesh, revision) -> uv units per metre
};

}  // namespace ignis::stream
