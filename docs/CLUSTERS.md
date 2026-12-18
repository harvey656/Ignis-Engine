# GPU-driven cluster geometry

A mesh can be turned into a hierarchy of clusters (`cluster/cluster.h`, library `ignis_cluster`), and the renderers then pick the level of detail of every cluster on the
GPU each frame, in a compute pass, and draw the result with one indirect draw per mesh. Dense meshes cost roughly what is visible on screen instead of what they contain.
This is the "virtualized geometry" idea (Nanite) at engine scale: the data structure, the selection rule and the draw path are all here; streaming is not.

## How it works

* **Clusters.** The triangles of each submesh are split in space (Morton order) into clusters of at most 124 triangles.
* **Hierarchy.** Groups of ~4 neighbouring clusters are merged, simplified to about half the triangles by quadric edge collapse with the group's *border locked*, and split
  into new clusters. Repeated until one group is left. A cluster stores its own error (object-space distance to the original surface, accumulated up the hierarchy) and
  bounding sphere, and its parent group's.
* **Selection (per cluster, no traversal).** A cluster is drawn when its screen-space error is within the threshold and its parent's is not.
  `projected_error = error / max(distance - radius, 1e-4) * (viewport height / (2 tan(fov/2)))` pixels. All clusters of a group share the group's sphere and error, so
  neighbours always agree and the chosen clusters form a crack-free cut of the hierarchy (the locked borders are identical on both sides).
* **GPU.** `shaders/cluster_cull.comp.hlsl` (the same file on both backends) runs one thread per cluster of every *cull job* (one job per clustered draw and view). It applies the
  selection rule, tests the bounding sphere against the view's frustum, and appends a draw-indexed-indirect command; the per-job counter is the count for
  `vkCmdDrawIndexedIndirectCount` / `ExecuteIndirect`. Everything is one dispatch per frame. Main-view jobs are shared by the depth pre-pass and the forward pass; shadow tiles
  get their own jobs (the main camera's level of detail, no frustum test) so shadow silhouettes match the lit mesh.
* **Fallback.** `SubMesh::first_index / index_count` of a clustered submesh cover only the original (finest) triangles, so a device without `drawIndirectCount`
  (`VkSceneRenderer::gpu_clusters() == false`), skinned/morphing meshes, and `SceneRenderOptions::clusters = false` simply draw the full-detail mesh.

## Using it

```cpp
cluster::clusterize(&assets.meshes[i]);            // one mesh (before the renderer syncs it), or
cluster::clusterize_assets(&assets, 2048);          // every static mesh with at least 2048 triangles
SceneRenderOptions ro;  ro.clusters = true;  ro.cluster_pixels = 1.f;   // error budget in pixels (default 1)
```

`ignis_run --clusters[=PX]` does this for everything loaded by `--gltf` / `--scene`. `SceneRenderStats::cluster_jobs` reports how many draws were culled on the GPU.
`build_cluster_mesh` / `select_clusters` are the CPU reference of the same algorithm (used by the tests, and handy for tools).

## Terrain and scatter

* `Terrain::clustered = 1`: chunks become full-resolution cluster meshes (the GPU picks detail per cluster, `Terrain::cluster_pixels` documents the budget; set
  `SceneRenderOptions::cluster_pixels` from it). Chunk-level LODs keep covering chunks whose hierarchy is not built yet (two hierarchies are built per `update()`).
  Chunk borders are never simplified, so neighbouring chunks stay watertight. Sculpting moves the vertices immediately; the hierarchy is rebuilt 0.4 s after the edit
  pauses (the renderers re-create a mesh's buffers when its sizes change).
* `Scatter::clustered = 1`: each cell mesh gets a hierarchy when it is placed (frustum culling per cluster; low-poly models with split vertices reduce less).
* Samples: `samples/assets/terrain_cluster_scene.json`.

## Limits (current)

* Clustered meshes are static, unskinned and not morphed; materials are per submesh (a cluster never spans two).
* No streaming and no occlusion culling (the hierarchy lives entirely in GPU memory; the frustum test is per cluster, occluded clusters are drawn unless occlusion culling is on: see docs/OCCLUSION.md).
* Seam vertices (the same position under several indices, e.g. sphere poles, uv seams) are never moved, which limits how far dense, heavily split meshes reduce.

## Tests

`test_cluster` (CPU: invariants, monotone errors, crack-free cuts), `test_vulkan_clusters` / `test_d3d12_clusters` (`tests/cluster_checks.h`: the GPU's chosen cluster count
equals the CPU reference at several distances and thresholds, near-field pixels equal the plain path exactly, partial frustum culling, far spheres draw ~10% of the triangles).
