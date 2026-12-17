# Occlusion culling

Occlusion culling is a plug-in point, not a fixed algorithm. `SceneRenderOptions::occlusion` takes any `OcclusionCuller` (`render/occlusion.h`); both renderers call it right after the
opaque draw list has been frustum culled and sorted, and again hand its depth data (if it has any) to the GPU cluster culling. Nothing in the renderers depends on *how* a culler decides.

```cpp
SoftwareOcclusion occ;                      // or your own OcclusionCuller
SceneRenderOptions ro;  ro.occlusion = &occ;
renderer.render(be, world, camera, ro);     // SceneRenderStats::occluded = items removed
```

## The interface

```cpp
class OcclusionCuller {
  virtual void cull(DrawList*, const SceneAssets&, uint32_t w, uint32_t h) = 0;   // remove hidden items from list->opaque
  virtual OcclusionStats stats() const;                                            // optional
  virtual bool depth_pyramid(OcclusionDepth*) const;                               // optional: share a depth pyramid with the GPU cluster test
};
```

* `SoftwareOcclusion`: rasterises the nearest big opaque meshes (triangle budget, size filter, `is_occluder` callback, optional depth bias) into a 256x144 depth buffer on the CPU,
  builds a max-depth pyramid and tests the world bounds of every other draw item against it. Same frame, so there is no lag or popping. Conservative: pixel-centre sampling
  is covered by dilating the tested rectangle one pixel, and partially covered pixels store the farthest depth they can contain (slope bias).
* `OcclusionPipeline`: runs several cullers in order (e.g. a portal/PVS culler, then software occlusion).
* `brush::PvsCulling` (`brush/bsp.h`): the potentially visible set of a brush level's BSP tree; drops items no portal lets the camera see. See
  [docs/BRUSHES.md](BRUSHES.md#visibility-bsp-portals-pvs). `ignis_run` puts it first when a scene has brushes.
* `FunctionOcclusion`: a lambda `(DrawItem, SceneAssets) -> hidden`, for game-specific rules (rooms, distance classes, debug).
* Your own: derive from `OcclusionCuller`. A GPU Hi-Z culler, a baked PVS or a hardware-query culler fit the same interface; if it can provide a depth pyramid through
  `depth_pyramid()` the GPU cluster pass uses it too.

## GPU cluster test

Whole-item tests cannot hide parts of big meshes (terrain chunks, scatter cells). When the culler provides a depth pyramid, every main-view *cull job* of the cluster pass
(docs/CLUSTERS.md) also tests each cluster's bounding box against it in `cluster_cull.comp` (HLSL twin on D3D12) before appending its draw. The pyramid is uploaded with the job
data, so this costs one extra buffer region and no extra pass. Shadow views are not occlusion culled (hidden objects still cast into the visible area).

## GPU-built Hi-Z (`SceneRenderOptions::gpu_hiz`)

No CPU rasteriser needed: at the end of each frame a compute pass (`shaders/hiz_build.comp`, HLSL twin `kHizBuildHlsl`) reduces the frame's depth buffer to a max-depth pyramid
(power-of-two level 0 of at most 512x512, each level the max of 2x2; level 0 takes the max over its footprint in the depth image) in a persistent GPU buffer. The next frame's
cluster cull pass tests every cluster of every main-view job against it, using the view-projection the depth was rendered with (jittered with TAA), so all opaque geometry occludes,
not just the big meshes the CPU picks. Differences from `SoftwareOcclusion`:

* One frame late: something that was hidden last frame and is uncovered by this frame's motion is drawn from the next frame on. The test is slackened by 2e-4 of depth to absorb
  rounding; at a camera cut the first frame has no history and draws everything.
* Clusters only (clustered meshes); whole-item culling still comes from `occlusion` if you set one. When `gpu_hiz` is on and a pyramid exists it replaces the CPU pyramid for the cluster test.
* Needs `clusters` and the GPU cluster pass; on D3D12 the depth image is created typeless so it can be sampled.

`ignis_run --clusters --gpu-hiz` turns it on.

### Two-phase (`hiz_two_phase`, `ignis_run --hiz-two-phase`)

Removes the one-frame lag. The cull pass (phase 1) tests against the previous frame's pyramid as before, but a cluster that *only* that test hides goes into a per-job queue instead of
being dropped. After the depth pre-pass has drawn everything else, a second pyramid is built from that depth (`hiz_build_early`), and `cluster_cull_late` (mode 2 of the same shader)
tests the queued clusters again against it with this frame's view-projection; the survivors go into a second command region that the forward pass draws right after the first
(`counts` = [phase 1 | queued | phase 2], commands = [phase 1 | phase 2 | queue]). Something uncovered by a camera jump is therefore drawn in the same frame. Costs: the pre-pass (also what SSAO / TAA /
soft particles use, so it is shared when they are on), one more pyramid build and one small dispatch. The pre-pass lacks the rescued clusters, so SSAO / TAA see them as background for that frame.
`SceneRenderStats` / the test hooks `cluster_selected()` (both phases) and `cluster_late()` (phase 2 only) show the split.

### Whole items (plain meshes)

With `gpu_hiz` and a pyramid from a previous frame, every opaque main-view submesh that is *not* clustered (and is not skinned or morphed) also becomes a cull job — an *item job* (flag bit 2): one
synthetic cluster (the submesh's bounding sphere, error 0, no parent) stored in the jobs buffer behind the last job (job word 69 = its offset), one command carrying the submesh's index range and
base vertex. The same shader frustum- and Hi-Z-tests it (and queues it for phase 2 when `hiz_two_phase` is on); the draw is a one-command `DrawIndexedIndirectCount`/`ExecuteIndirect`, so a plain mesh
hidden behind another one costs no vertex work. Without history (first frame, resize) items are drawn directly as before. Items are only added for `gpu_hiz`, which needs `clusters` (the GPU culling path).
Test: a box behind the wall of the occlusion check is one of the item jobs and ends up with 0 draws, the wall draws, the picture equals the one without `gpu_hiz`.

### Blended items and shadow casters

*Blended* main-view submeshes are tested like opaque ones (a clustered one as clusters, a plain one as an item job); they write no depth, so they occlude nothing.

*Shadow casters* are tested per shadow tile. After the shadow pass a `hiz_build_shadow` pass builds one pyramid per tile from that tile's rectangle of the shadow atlas (which stores clip
depth, the same convention as the camera's), with the tile's view-projection kept next to it. Next frame the tile's caster jobs (clustered ones and plain item jobs; job flag bit 3 =
"no frustum test", the CPU already culled them against the tile) test their bounds against that pyramid with the stored matrix: a caster hidden from the light by other casters adds no
shadow. A tile's pyramid is used only while the light still looks the same way (same kind, view axis within ~5 degrees, same tile size); otherwise its casters draw as before for a frame.
Needs `gpu_hiz` and `shadows`. Tests (`tests/cluster_checks.h`): a blended box and a plain box behind the wall are dropped (main view: 2 of 4 jobs empty); with a sun along the view
direction the same box is dropped from the shadow cascades (4 of 9 jobs empty instead of 1 of 3) and the picture is unchanged.

## What can occlude

Default `is_occluder`: opaque, unskinned, not alpha-masked, not wind-swaying; at most `max_tris_per_occluder` triangles; at least `min_occluder_pixels` on screen; nearest first until
`max_occluder_tris`. Occluders must not be *bigger* than the real surface (a simplified proxy that bulges outwards can hide visible geometry): give proxies a `depth_bias`, or exclude
them with `is_occluder`. Terrain chunks are exact (full-resolution chunk meshes).

## What is not covered

* Skinned and morphed submeshes still draw without an item job: their bounds are the bind pose (skinned submeshes are never frustum-culled for that reason) or widen with the weights, so a
  tight sphere test would be wrong; they would need per-frame bounds from the skeleton / morph pass.
* Shadow casters are tested against last frame's tile pyramid only; there is no second look within the frame (two-phase) for them, so a caster uncovered by a sudden light or occluder
  movement can miss its shadow for one frame (the compatibility check on the light direction covers the common case: the sun turning slowly).
* `ignis_run --occlusion-stats` prints, for the last frame, how many jobs of each kind (main-view clustered draws / plain items, shadow-caster clustered draws / plain items) were
  culled completely (`GpuCullReport`, `cull_report()` on both renderers; it needs the cluster readback and waits for the GPU, so it is a diagnostic, not a profile).

## Tools

`ignis_run --occlusion` enables `SoftwareOcclusion`; the headless summary prints how many draws were hidden, plus occluder / triangle / tested counts.

## Tests

`test_occlusion`: wall hiding boxes, camera inside a box, 40 random scenes checked against a brute-force 1280x720 z-buffer (nothing culled may have visible samples), pipeline and function
cullers. `test_vulkan_clusters` / `test_d3d12_clusters` (also with `gpu_hiz` and `hiz_two_phase`: after a camera jump the second phase rescues clusters and the picture is exact; with `gpu_hiz`: no history = same count, then fewer clusters, picture identical, still identical after a camera move): with a wall over half of a clustered sphere the GPU drops the hidden clusters and the picture is byte-identical.
