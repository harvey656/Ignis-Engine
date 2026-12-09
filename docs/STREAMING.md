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

## Other resources

Meshes, audio, anything with levels: `mgr.add()` a `ResourceDesc` (bytes per level and baseline), call `demand()` from your own heuristic, and apply `poll()` events.

## Limits

Textures swap in whole mip chains (no sparse / partially resident GPU images), so a changed texture is uploaded again; this is cheap at the level of a few textures per frame, and the per-update throttles bound it. Streaming is by the texture only, not by mesh. There is no `ignis_run` flag yet; the integration tests (`vulkan_stream`, `d3d12_stream`) check that a streamed texture renders identically to one holding the same mips.
