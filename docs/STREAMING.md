# Streaming

`engine/stream/` (library `ignis_stream`) keeps big resources partly resident and loads the rest as the scene needs it. It is built from small replaceable parts.

| Part | Role |
| --- | --- |
| `Source` | Where bytes come from: `load(id, level, &bytes)`, thread-safe. `MemorySource`, `PackSource` (single-file "IPAK" container read by offset, written by `write_pack`). Implement your own for a network cache, an archive, ... |
| `Policy` | Decides which levels should be resident under a byte budget. `BudgetPolicy` is the default: it grants what is demanded; over budget the least important resource (then the least recently demanded) gives up its finest level first; resources not demanded for `idle_frames` fall back to their baseline. |
| `Manager` | Residency bookkeeping and I/O: `add(desc)`, `demand(id, level, priority)`, `update(frame)`, `poll(&event)`. Runs loads on `workers` threads (0 = inline in `update()`, deterministic), throttled by `max_requests_per_update` / `max_bytes_per_update`. |
| `TextureStreamer` | Adapter that maps levels to texture mips and derives the demand from the draw list. |

A resource is a chain of levels, 0 = most detailed. The owner keeps the coarse levels (the *baseline*) so something is always drawable; the manager streams the finer ones. Events arrive per resource coarse to fine: `Loaded` carries the level's bytes, `Evicted` says the new finest resident level. Failed loads leave the resource as it was and are retried after a back-off (120 frames).

## Textures

```cpp
MemorySource/PackSource src;                 // write_texture_pack(path, assets, {indexes}) makes a pack
Manager mgr(&src, {.budget_bytes = 256 << 20});
TextureStreamer ts(&mgr);
ts.add(assets, tex_index, id, /*baseline_size=*/64);   // drops the mips finer than 64 px from `assets`
// each frame, after build_draw_list():
if (ts.update(assets, draw_list, proj_scale, frame)) renderer.sync();
```

`proj_scale` is the viewport height in pixels / (2 tan(fov/2)). The renderers need no changes: `update()` rewrites `TextureData` (width, height, mips) and bumps `revision`; `sync()` uploads the resident chain again (so GPU memory also follows the streaming).

The wanted mip of a texture is the finest over all draw items that use it: texels per metre (texture size x the mesh's uv density, an area-weighted estimate cached per mesh; detail textures use `detail_scale`) against pixels per metre at the item's distance. Priority is 1 / distance of the nearest user. `set_hint(index, {uv_per_metre, bias, pinned})` overrides the estimate, biases the mip, or keeps a texture fully resident.

## Meshes (`stream/mesh_stream.h`)

`MeshStreamer` streams level of detail of static meshes. `build_mesh_lods()` makes up to N LODs (level 0 = the mesh, each next ~1/4 of the triangles) as watertight cuts through the cluster hierarchy of every submesh, with compacted vertices. `add(assets, index, id, levels, &memory_source)` keeps the coarsest LOD in `assets` and registers the rest; `write_mesh_pack()` writes the same data for a `PackSource`. `update(assets, draw_list, proj_scale, frame)` asks for the LOD whose triangle count matches the mesh's size on screen (`set_pixels_per_triangle`, default 24 px per triangle), applies finished loads (the mesh's `revision` is bumped; the renderers re-create its buffers on `sync()`), and gives detail back after the idle time or under budget pressure. Skinned and morphing meshes are refused. CPU copies of the resident coarser LODs are kept so eviction can step down without I/O.

### Clustered meshes

Meshes made into clusters (`cluster::clusterize()`, docs/CLUSTERS.md) stream the hierarchy itself, which is what keeps far-away detail out of memory (`build_cluster_levels()`, `ClusterLevel`). The clusters are split by hierarchy level into up to N stream levels (0 = the original triangles, the last = the roots, always resident). A stream level carries its clusters plus only the vertices no coarser level uses, laid out coarse to fine in the vertex array, so loading a level appends to the vertex / index arrays and eviction truncates them: a far-away instance keeps just the coarse clusters and the few vertices they touch (a 80-segment sphere: 118 clusters / 3321 vertices fully resident, 30-odd clusters at its baseline). The GPU cull pass keeps working on the truncated hierarchy because the lowest resident cluster level is given error 0, so it is always acceptable and nothing is missing while finer levels are on their way; the submesh's plain index range (renderers without the GPU cull) is that level too. `MeshData::cluster_level` (filled by `clusterize()`) tells the levels apart.

Which stream level is wanted comes from the pixel error the cull tolerates: per level the largest parent error of its clusters is stored (`need`), and level `g` is requested once `cluster_pixels * distance / proj_scale` (object space, `set_cluster_pixels`, default 1) is below `need[g] * margin` (default 2, so loads start early). Fully resident, the mesh is the original hierarchy again (same clusters, same triangles; vertices no triangle uses are dropped) and renders byte-identically; `check_streamed_cluster_render` tests that on both backends at three distances.

## Generated world content (terrain, voxel, scatter)

These systems make their meshes from data they keep (heights, voxel cells, placed instances), so they need no `Source`: their streaming is *residency*, giving meshes back and baking them again when the camera returns. All three are off by default and emptied slots are reused, so asset lists do not grow; a given-back mesh has its CPU data emptied and its `revision` / `layout_revision` bumped, which makes the renderers free the buffers on `sync()` (the update functions return true).

* `TerrainSystem::set_mesh_residency(budget_bytes, idle_updates)`: chunk meshes are built per level of detail and used to be kept for good. With a budget, meshes no chunk shows now go oldest-first while the resident chunk mesh data exceeds it; `idle_updates` also drops any not shown for that many `update()` calls. `stats().mesh_bytes` / `meshes_evicted` report it.
* `VoxelSystem::set_residency(radius)` + `set_camera(pos)`: only chunks within `radius` metres of the camera are meshed; beyond `radius * 1.25` the mesh is given back. Colliders are built from the volume, not from the render mesh, so far chunks stay solid. (Remeshing an edited chunk now rewrites its slot in place instead of appending a new asset and leaking the old upload.)
* `ScatterSystem::set_residency(radius)` + `set_camera(pos)`: instances are placed once and kept as 24 bytes each; a cell's mesh is baked while the camera is within `radius` of the cell and given back beyond `radius * 1.25`.

`ignis_run --stream` turns all three on: terrain chunk meshes get a quarter of the stream budget, voxel chunks and scatter cells use `--stream-radius=M` (default 400 m). Pick a radius beyond the distance at which those objects should still be visible, since a given-back cell is simply not drawn. The voxel cells, the dense splat map and the water surface stay in memory (the water is a single mesh); the heightfield can be paged from disk, see below.

**View direction.** `VoxelSystem::set_view_direction` / `ScatterSystem::set_view_direction` (`ignis_run --stream` calls them every frame): chunks / cells entirely behind the camera plane use `behind_scale` (default 0.5) of the radius, so a camera looking one way keeps fewer meshes alive; turning round re-meshes what comes back (like walking into it), so very fast turns can show pop-in at the edge of the smaller radius.

## Paged heightfields (`terrain/height_tiles.h`)

A terrain whose heights do not fit in memory is cut into tiles with `ignis_height_tiles` (`--noise N` generates one, `--r16 file W H` converts a 16-bit raw heightmap; `--tile CELLS`, `--coarse STEP`) or `write_height_tiles()`, and the `Terrain` component's `height_tiles` field points at the resulting `.iht` file instead of `heightmap` / noise parameters (`cell`, `samples_x/z` and the height range come from the file).

* **File (IHTL v1):** a header, a coarse whole-terrain grid of f32 heights (every `coarse_step`-th sample, always in memory), a tile table (offset, size, lowest and highest height per tile) and the tiles: square blocks of `tile_cells` cells as 16-bit samples over the terrain's height range (error at most range / 131070 m). Neighbouring tiles share their edge samples, so seams are exact. The reader checks the header, the counts, every table entry against the file size and the coarse grid; a damaged file is refused (`tests/test_height_tiles.cpp` flips header bytes), a damaged tile payload leaves its tile on the coarse fallback.
* **`HeightPager`:** a worker thread decodes requested tiles; `poll()` (once per frame, main thread) installs them and evicts the least recently used beyond the budget. A sample inside a resident tile is exact; anywhere else it is bilinearly interpolated from the coarse grid, so `height_at`, `normal_at`, raycasts and ranges work everywhere at all times, only blurrier where tiles are not loaded.
* **`TerrainSystem::set_tile_residency(radius, max_tiles)`:** every update, tiles within `radius` world units of the camera are requested (and touched, so they stay), arrivals mark their sample rectangle dirty, and the ordinary dirty path regenerates the chunk meshes already built there in place (renderers re-upload by `revision`) and re-bakes the albedo over it. Evicted tiles are *not* re-meshed: chunk meshes already built keep their detail until they are rebuilt (a rebuilt far chunk uses the coarse grid, which is also what a far chunk shows anyway). `ignis_run --stream` calls it with `--stream-radius` and 64 tiles; `stream: ... tiles R of T resident` reports it.
* **What is different about a paged terrain:** it is read-only (brushes do nothing, there is no save), has no collider (heights come and go), and has no dense splat map: the splat weights are the rules (slope, height) evaluated on the surface, so the albedo is baked from them and the detail-weight texture (512 x 512) from the coarse grid only. All chunk entities exist from the start; chunk bounds and LOD errors are analysed once from the coarse grid, so the first build costs time proportional to the sample count.

## Replacing GPU buffers while rendering

When a streamed mesh changes size (a finer level arrives, a level is evicted) both scene renderers build the new vertex/index/cluster buffers first and then **retire** the old ones
(`VulkanBackend::retire_device_buffer`, `D3D12Backend::retire_resource`): they are freed after the frames in flight have finished with them, the same rule the bindless slots follow. The
rebuild no longer drains the whole GPU (`wait_idle` / `vkDeviceWaitIdle`). A texture rewritten in place (streamed mips, painted terrain) gets a new image and the old one is retired the same way (`VulkanBackend::retire_later`, `D3D12Backend::retire_resource`). Uploads are asynchronous: mesh buffers and textures are copied by a one-time command buffer submitted on the graphics queue *without waiting* (`VulkanBackend::submit_async`,
`D3D12Backend::submit_async`). Frames submitted afterwards are ordered after the copy by the queue, so the copy only ends with the barrier / state transition the resource needs; the
staging buffers are released once the copy's fence has passed (checked at the start of each frame, in `wait_idle()` and at shutdown). Valid because the scene renderers use only the
graphics queue; a pass on the async compute queue reading freshly uploaded data would need a semaphore. On Vulkan the buffers of one mesh go in a single submission. What still waits:
the CPU-morph in-place vertex rewrite (it overwrites data frames may be reading) and growth of the culling / particle buffers (`wait_idle`).

## Profile

`SceneRenderStats::sync_ms` is the CPU time spent in `renderer.sync()` since the previous frame (buffer / texture creation and upload submission), `StreamStats::load_ms` / `max_load_ms` the
time the source spent in `load()` (worker threads) in total and for the slowest single load. `ignis_run --stream` prints both at the end ("sync() ... worst frame", "source load() ...").
On lavapipe the first sync (creating everything) dominates; later frames are well below a millisecond unless a mesh is rebuilt.

## Audio (`stream/audio_stream.h`, library `ignis_stream_audio`)

`AudioStreamer` decides which sounds are held decoded in memory. Level 0 is the decoded PCM (decoded on a worker thread by `AudioFileSource`), the baseline is the engine's disk-streamed clip, so every registered sound is always playable. Call `demand(id, priority)` (or `demand_in_range(id, distance, max_distance)`) for sounds that may play soon, `update(frame)` once per frame, and play `clip(id)`: the decoded clip when resident, else the streaming one. Voices keep the clip they started with, so eviction never cuts a sound.

`bind(&bank, &audio_system)` wires it into the audio scene: the `SoundBank` takes its clips from the streamer (`SoundBank::clip_provider`; sounds marked `"stream": "always"` stay on disk), and the `AudioSystem` reports the clips of every `AudioSource` (`AudioSystem::clip_demand`, about four times a second per source, with the distance to the listener and the hearing range), so sounds within range are decoded before they first play. `ignis_run --stream` does this.

## Other resources

Anything else with levels: `mgr.add()` a `ResourceDesc` (bytes per level and baseline), call `demand()` from your own heuristic, and apply `poll()` events.

## AssetStreamer (`stream/asset_stream.h`)

Puts a whole `SceneAssets` under streaming, including assets added later. `adopt(assets)` (cheap when nothing was appended) takes new textures larger than `min_texture_size` with a full mip chain (spilled to a pack file per batch, baseline kept resident) and new static meshes of `min_mesh_triangles`+ (LODs in memory); `update(assets, draw_list, proj_scale, frame)` drives both. Assets that somebody else rewrites later (a painted terrain, morphing: their `revision` changes behind the streamer's back) are let go automatically, lists that shrink drop their entries, and the host's `exclude` callback keeps generated content (terrain, voxel, scatter, water) out from the start.

## ignis_run

`--stream[=MB]` runs an `AssetStreamer` over the scene: textures over 256 px (64 px baseline, packed into temporary pack files) and meshes of 4096+ triangles (from memory), including assets added while running; the generated terrain / voxel / scatter / water meshes are excluded from LOD streaming and handled by their own residency limits (Generated world content, above). A closing line reports what is resident. Headless runs load inside `update()` so they are repeatable. `samples/assets/stream_sample.gltf` (made by `tools/make_stream_sample.py`) has a 1024 px texture and dense spheres for it. With `--clusters` the cluster hierarchy of big meshes streams too (see above), and the scene's sounds are streamed through `AudioStreamer` (a closing `stream: audio` line reports it).

## Limits

Textures swap in whole mip chains (no sparse / partially resident GPU images), so a changed texture is uploaded again; this is cheap at the level of a few textures per frame, and the per-update throttles bound it. Mesh LODs and cluster levels replace the whole vertex/index/cluster buffers of a mesh (a level changing means one re-upload of that mesh, not an in-place append), and a streamed mesh no longer holds its original vertex data in `SceneAssets` (code that reads `MeshData::vertices` on the CPU, such as mesh colliders, sees the resident level). The integration tests (`vulkan_stream`, `d3d12_stream`) check that streamed textures and meshes render identically to resident ones.
