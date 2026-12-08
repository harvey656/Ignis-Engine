# Terrain

Heightfield terrain: a regular grid of heights drawn as chunked meshes with distance-based level of detail, a baked splat-blended albedo, and a
heightfield collider with ground queries. (Editor sculpting / painting and script access follow.)

Terrain is ordinary scene content. The `TerrainSystem` turns a `Terrain` component into **chunk entities** (a `Transform`, a `MeshRenderer` and a `Parent`
each) whose meshes and material live in `SceneAssets`, so the Vulkan and D3D12 renderers, the draw list, frustum culling, cascaded shadows and TAA draw
it with no terrain-specific shader.

## The `Terrain` component

```json
{"components": {"Transform": {"position": [0, 0, 0]},
  "Terrain": {"samples_x": 257, "samples_z": 257, "cell": 1.5, "seed": 11, "frequency": 0.006, "octaves": 6,
              "amplitude": 75, "offset": 32, "chunk_cells": 32, "max_lod": 4, "texture_size": 2048}}}
```

| field | meaning |
| --- | --- |
| `heightmap` | path of a raw little-endian 16-bit height file (`samples_x * samples_z` values, row 0 = z 0); empty = procedural noise |
| `samples_x`, `samples_z`, `cell` | grid size and metres between samples. Use 2^n + 1 samples so chunks divide evenly |
| `height_scale`, `height_base` | file heights: 0..65535 maps to `[height_base, height_base + height_scale]` metres |
| `seed`, `frequency`, `octaves`, `lacunarity`, `gain`, `amplitude`, `offset`, `ridged` | procedural fbm gradient noise: `offset + amplitude * fbm(x, z)` |
| `chunk_cells` | cells per chunk side (power of two, 4..256) |
| `max_lod` | coarsest level; each level halves the resolution (limited by what a chunk's size allows) |
| `lod_error_px` | a chunk uses the coarsest level whose geometric error stays under this many pixels |
| `texture_size` | resolution of the baked albedo over the whole terrain |
| `layer_color[12]`, `layer_detail[4]`, `layer_scale[4]`, `roughness` | the four layers' sRGB colours, colour variation strength and feature size, and the material roughness |
| `rock_start`, `rock_full` | slope in degrees where rock starts / fully covers the ground |
| `sand_height`, `sand_blend`, `snow_height`, `snow_blend` | sand below / snow above these heights (metres), blended over the `*_blend` range |
| `collide` | 1 (default): give the entity a heightfield `Collider` when the system has a `PhysicsWorld` |
| `rebuild` | set to 1 to rebuild; cleared by the system |

Layers are 0 ground, 1 rock (steep slopes), 2 sand (low), 3 snow (high). Changing any field rebuilds the terrain (chunks are replaced, old chunk
meshes are emptied).

The terrain's local origin is its minimum corner: sample `(i, j)` is at `x = i * cell`, `z = j * cell`; place and scale it with the entity's `Transform`.

## Heightfield (`engine/terrain/heightfield.h`)

`Heightfield` holds the grid and answers every query the renderer, physics and tools share: `height_at`, `normal_at` (flat triangle normal),
`vertex_normal` (smooth), `range`, and `raycast` (exact, grid-DDA). Every cell is split along the diagonal `(i,j) -> (i+1,j+1)`; `height_at`
interpolates on exactly those triangles, so it equals the rendered surface. Generation: `make_noise_heightfield`, `from_u16` / `from_u8` /
`from_r16_bytes` import and `to_u16` / `to_r16_bytes` export.

## Level of detail

* The grid is cut into chunks of `chunk_cells` cells; each chunk has meshes at LOD 0 (every sample) .. `max_lod` (every 2^lod-th sample), made on
  first use and kept. They use the heightfield's triangulation, so a coarse chunk is the coarse version of the fine surface.
* `analyze_chunk` measures each level's *geometric error*: the largest height difference to LOD 0. A chunk's level comes from that error divided by the
  distance and the projection scale (`select_lod`), with hysteresis so it does not flip at a boundary. Flat areas therefore go coarse early, rough
  ones late.
* Vertical **skirts** hang below every chunk edge (error-proportional depth) and hide the cracks between neighbours at different levels. Vertex normals
  always come from the full-resolution grid, so lighting is continuous across levels.
* Limits: no geomorphing (a level change pops by at most `lod_error_px` pixels), no per-chunk depth sorting needed (opaque). Chunk meshes are
  append-only on the GPU: rebuilding a terrain after a parameter change leaves the old uploads allocated until the renderer is recreated.

## Albedo

`bake_albedo` blends the four layer colours by the **splat map** (RGBA8 weights, one texel per height sample, generated from slope / height rules by
`generate_splat`, editable by tools) and adds per-layer procedural variation, into one `texture_size` image mapped over the whole terrain (mipmapped,
sRGB). One bake texture keeps the renderers unchanged; the cost is that ground detail is limited by `texture_size / terrain size` (2048 over 384 m is
about 5 texels per metre).

## Collision and queries

* `PhysicsWorld::add_heightfield(hf)` registers a copy of a heightfield and returns an id for `Collider::mesh` with `shape = Mesh`; `update_heightfield(id, hf)`
  swaps in new heights (sculpting) and wakes sleeping bodies. It behaves like a triangle-mesh collider (immovable, two-sided sheets, placed / rotated /
  scaled by the entity's `Transform`, rays and spheres / capsules / boxes / hulls collide) but needs no BVH: contacts and rays walk the grid cells, so
  it costs memory for the heights only and updates instantly. Because the triangles are the very ones that are rendered, a ball rests exactly on the
  visible surface. Like every mesh collider it is a thin sheet, not a solid: ground raised more than half a body's size above it counts as a tunnel (docs/PHYSICS.md).
* `TerrainSystem::update(world, assets, view, &physics)` does the registration: a terrain with `collide = 1` gets a `Collider` (an existing one keeps
  its layer / mask / trigger) and the id is kept current through parameter rebuilds and edits (`mark_modified`).
* `TerrainSystem::height_at(world, x, z, &y, normal)` and `raycast(world, origin, dir, max, &hit)` answer ground queries in world space without a
  `PhysicsWorld` (they honour the entity's `Transform`, including rotation and scale; run `propagate_transforms` first).

## Running it

```bash
ignis_run --scene samples/assets/terrain_scene.json --cam 190,100,430 --look 190,35,150   # WASD / mouse to fly around
```

`--cam` / `--look` also work with `--headless`. `tests/test_terrain.cpp` (heightfield) and `tests/test_terrain_scene.cpp` (chunks, LOD, splat, bake, ECS
system, draw list), the `run_terrain_vulkan` ctest and the `ignis_hwcheck` golden `tests/golden/terrain.png` (Vulkan and D3D12) cover it.
