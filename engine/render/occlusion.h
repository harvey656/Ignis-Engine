// Occlusion culling, as a plug-in point of the renderers. SceneRenderOptions::occlusion takes any OcclusionCuller: after the draw list is built (frustum culled, sorted) both
// backends hand it to cull(), which may remove opaque items that are completely hidden behind other geometry. Nothing else in the renderers knows how the decision is made,
// so strategies can be swapped, stacked (OcclusionPipeline) or replaced by your own (FunctionOcclusion, or derive from OcclusionCuller).
//
// Provided here:
//   SoftwareOcclusion   rasterises the nearest big opaque meshes into a small depth buffer on the CPU, builds a max-depth pyramid and tests the bounds of every other item
//                       against it. Same-frame and exact for what it rasterises (no one-frame lag, no flicker); conservative: it never hides something that is visible by more
//                       than the half-pixel the dilated test absorbs.
//   OcclusionPipeline   runs several cullers in turn.
//   FunctionOcclusion   wraps a lambda.
// Shadow casters are not affected (a hidden object still casts into the visible area).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "render/scene_assets.h"
#include "render/scene_view.h"

namespace ignis {

struct OcclusionStats {
  uint32_t occluders = 0;       // meshes rasterised as occluders
  uint32_t occluder_tris = 0;
  uint32_t tested = 0;          // draw items tested
  uint32_t culled = 0;          // draw items removed
};

// A depth pyramid a culler can share with the GPU: the renderers use it to test the clusters of clustered meshes (docs/CLUSTERS.md) in their cull shader as well, so
// occlusion also works inside big meshes (terrain chunks, scatter cells) that no whole-item test can hide.
struct OcclusionDepth {
  Mat4 view_proj;                 // the matrix the pyramid was rasterised with (world -> clip)
  uint32_t width = 0, height = 0; // level 0
  uint32_t levels = 0;
  std::vector<float> data;        // levels one after the other, each row-major, clip-space depth (1 = empty); level l is max(width >> l, 1) x max(height >> l, 1) and each
                                  // texel is the max of 2x2 texels of the level before, the last one of a row / column also of the odd leftover texel(s)
};

class OcclusionCuller {
 public:
  virtual ~OcclusionCuller() = default;
  // Removes the hidden items of list->opaque (the order of the others is kept). `width` x `height` is the render target size in pixels.
  virtual void cull(DrawList* list, const SceneAssets& assets, uint32_t width, uint32_t height) = 0;
  // What the last cull() did.
  virtual OcclusionStats stats() const { return {}; }
  // Optional: the depth pyramid of the last cull() for the GPU cluster test. Return false when there is none this frame.
  virtual bool depth_pyramid(OcclusionDepth*) const { return false; }
};

struct SoftwareOcclusionOptions {
  uint32_t width = 256, height = 144;     // resolution of the depth buffer
  uint32_t max_occluder_tris = 40000;     // triangle budget per frame (nearest / biggest occluders first)
  float min_occluder_pixels = 400.f;      // an occluder candidate must cover at least this many pixels of the depth buffer's bounding rectangle
  uint32_t max_tris_per_occluder = 12000; // meshes with more triangles are skipped (use a proxy mesh instead)
  float depth_bias = 0.f;                 // added to occluder depth (clip space [0,1], larger = farther) to absorb simplified occluder meshes
  // Which items may occlude (default: opaque, not skinned, no alpha mask). Called per draw item.
  std::function<bool(const DrawItem&, const MeshData&, const MaterialData&)> is_occluder;
};

class SoftwareOcclusion : public OcclusionCuller {
 public:
  explicit SoftwareOcclusion(const SoftwareOcclusionOptions& opt = {}) : opt_(opt) {}
  void cull(DrawList* list, const SceneAssets& assets, uint32_t width, uint32_t height) override;
  OcclusionStats stats() const override { return stats_; }
  bool depth_pyramid(OcclusionDepth* out) const override;
  SoftwareOcclusionOptions& options() { return opt_; }

  // The depth pyramid of the last cull(): level 0 is options.width x options.height, each next level halves (max of 2x2); values are clip-space depth, 1 = empty.
  uint32_t levels() const { return uint32_t(pyramid_.size()); }
  uint32_t level_width(uint32_t l) const { return std::max(opt_.width >> l, 1u); }
  uint32_t level_height(uint32_t l) const { return std::max(opt_.height >> l, 1u); }
  const std::vector<float>& level(uint32_t l) const { return pyramid_[l]; }
  // True when a world-space box lies entirely behind what was rasterised (uses the view-projection of the last cull()).
  bool box_hidden(const float bmin[3], const float bmax[3]) const;

 private:
  void raster_triangle(const float a[3], const float b[3], const float c[3]);
  SoftwareOcclusionOptions opt_;
  OcclusionStats stats_;
  Mat4 vp_;
  std::vector<std::vector<float>> pyramid_;
};

// Runs the cullers in order (each sees what the previous left).
class OcclusionPipeline : public OcclusionCuller {
 public:
  void add(std::shared_ptr<OcclusionCuller> c) { stages_.push_back(std::move(c)); }
  void cull(DrawList* list, const SceneAssets& assets, uint32_t width, uint32_t height) override;
  OcclusionStats stats() const override;
  bool depth_pyramid(OcclusionDepth* out) const override;

 private:
  std::vector<std::shared_ptr<OcclusionCuller>> stages_;
};

class FunctionOcclusion : public OcclusionCuller {
 public:
  using Fn = std::function<bool(const DrawItem&, const SceneAssets&)>;  // true = hidden
  explicit FunctionOcclusion(Fn fn) : fn_(std::move(fn)) {}
  void cull(DrawList* list, const SceneAssets& assets, uint32_t width, uint32_t height) override;
  OcclusionStats stats() const override { return stats_; }

 private:
  Fn fn_;
  OcclusionStats stats_;
};

}  // namespace ignis
