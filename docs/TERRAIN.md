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

## Texture layers (`TerrainLayers`)

Add a `TerrainLayers` component next to `Terrain` and the ground is no longer the one baked image: up to **8 layers**, each a tiling albedo and
normal map, are blended per pixel by the splat weights on both backends. `splat_texture` holds layers 0..3 (RGBA), a second map (`splat2`, made on
demand) holds layers 4..7; the eight weights always sum to 255. Each layer is sampled triplanar by world position, so steep faces do not stretch.

| Field | Meaning |
|---|---|
| `count` | layers used, 0..8 (default 4; 0 turns layers off) |
| `albedo0`..`albedo7` | sRGB colour image per layer; empty: a generated texture in the layer's `color` |
| `normal0`..`normal7` | tangent-space normal map per layer; empty: generated from the same pattern |
| `tile` | metres per repeat, per layer (default 4, 6, 3, 8, 4, 5, 3, 4) |
| `normal_strength` | per layer, 0 = flat |
| `color` | 8 sRGB colours for the generated textures (ground, rock, sand, snow, dirt, forest floor, gravel, mud) |

```json
"TerrainLayers": { "count": 6, "albedo0": "textures/grass.png", "normal0": "textures/grass_n.png", "tile": [4, 6, 3, 8, 4, 5, 3, 4] }
```

The rule-based splat (`generate_splat`) still decides layers 0..3 (ground, rock, sand, snow); layers 4..7 start empty and are painted. The
**Paint** brush takes any layer 0..7. A splat map saved from a terrain with layers 4..7 painted gets a second file next to it,
`<splatmap>.layers2` (RGBA8 raw, same size), which is read back with it. Images load through `TerrainSystem::set_image_loader` (the editor and
`ignis_run` set it to `load_image_rgba`); without a loader, or when a file fails to load, the generated texture is used. Changing the component
rebuilds the terrain but keeps unsaved sculpting and paint. Paged (`height_tiles`) terrains ignore the component.

In the editor's terrain panel, **Use texture layers** adds the component; the paint picker then shows one swatch per layer.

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

## Sculpting and painting (`engine/terrain/brush.h`)

`apply_brush(data, brush, x, z, dt, &history)` edits a `TerrainData` in place in terrain-local metres. Modes: **Raise / Lower** (`strength` metres per second),
**Smooth** (towards the neighbourhood average), **Flatten** (towards `flatten_height`), **Paint** (grows one splat layer, weights stay summing to 255; dithered so
slow strokes still accumulate). Weights fall off with a smoothstep from `hardness * radius` to `radius`. The rates are per second, so a held brush behaves the
same at any frame rate. `TerrainHistory` records a stroke as one rectangular patch (heights + splat before / after), so undo memory grows with the area edited.

`TerrainSystem::mark_dirty(entity, result)` makes the edit visible: only the chunks already built that touch the changed samples (+1 sample for the border
normals) have their meshes regenerated in place (vertex counts are constant per chunk and level, so renderers just re-upload by `MeshData::revision`), the albedo
texels are re-baked and the texture's `TextureData::revision` is bumped (renderers re-upload the image), and the collider is refreshed. Heights moving also moves the
rule-based splat weights unless the splat map was painted or loaded from a file. `save_terrain_files` writes the heights as 16-bit raw and the splat map as RGBA8 raw
(through a temporary file); the component's `heightmap` / `splatmap` paths (relative ones resolve against `TerrainSystem::set_base_dir`) read them back, with
`height_base` / `height_scale` set from the range written. `TerrainSystem::detach` takes the chunk entities and the assets the system appended away (keeping the data), for
code that must append to the asset lists itself.

**Paged terrain.** `height_tiles` (an `.iht` file made by `ignis_height_tiles`) streams the heightfield from disk in tiles instead of holding it dense: read-only, no collider, splat weights from the rules. See [Paged heightfields](STREAMING.md#paged-heightfields-terrainheight_tilesh).

In the editor: [docs/EDITOR.md](EDITOR.md#terrain).

## Script access

`IgnisHost::terrain_height` and `terrain_raycast` (docs/SCRIPTING.md; Rust `Context::terrain_height`, `terrain_raycast`) expose `TerrainSystem::height_at` / `raycast` to scripts, so
a script can place objects on the ground or cast aim rays without a physics body. `ignis_run` and the editor's Simulate provide them (`HostState::terrain`); the
`terrain_host` ctest covers the ABI.

## Voxel option (`engine/terrain/voxel.h`)

A block volume instead of a heightfield, for caves, overhangs and digging. `VoxelVolume` is one material id per cell (`kVoxelGrass`, `Dirt`, `Stone`, `Sand`, `Snow`, `Wood`,
`Leaf`; 0 = empty) with `set`, `fill_sphere` (dig or place a ball), `height_at` and an exact 3D grid-walk `raycast` that reports the hit cell, the empty cell in front of it
(where a block would go) and the face normal. `make_voxel_mesh` emits only the faces between a solid and an empty cell (CCW from outside, uv into a 64 x 8 palette
texture, one block of 8 x 8 texels per material) so the output is ordinary `SceneAssets` content and no renderer changes are needed.

In the ECS, the `VoxelTerrain` component (`size_x/y/z` cells, `voxel` metres, `chunk` cells, noise `seed / frequency / octaves / amplitude / offset`, `sand_height`, `snow_height`,
`rebuild`) is filled from the same noise as the heightfield (grass on top, sand low, snow high, dirt, stone), and `VoxelSystem::update(world, assets)` creates chunk entities
(Transform + Parent + MeshRenderer, never saved) and one palette material. `edit_sphere(world, entity, center, radius, material)` and `set_cell` change the volume and only the
chunks that touch the change (plus the neighbours across a chunk border) are meshed again: the new mesh is appended and the old one emptied, so the asset list grows a little with
every edit. `raycast` and `height_at` work in world space like the terrain's.

**Collision.** Given a `PhysicsWorld` (`update(world, assets, &physics)`; `ignis_run` does), every chunk with faces gets a triangle-mesh `Collider` that is registered again when
the chunk is re-meshed (the physics world keeps the replaced meshes, so very heavy editing grows it a little). `collide = 0` removes them.

**Files.** `save_voxel_file` / `load_voxel_file` write a run-length coded `.vox` (`IVOX`, version, dimensions, voxel size, then `(material, run)` pairs). The `file` field of
`VoxelTerrain` names one (relative to the project, like terrain heightmaps); when it loads it replaces the generated volume. The editor writes `voxels_<uid>.vox` next to the
project on Save and points `file` at it.

Limits: no level of detail, and the mesh is blocks only (no smoothing).
`ignis_run --scene samples/assets/voxel_scene.json --cam 130,60,130 --look 48,12,48` shows one; `tests/test_voxel.cpp` and the `run_voxel_vulkan` ctest cover it.

## Detail, water and scatter

* **Detail layer.** A tiling pattern per layer (ground blotches, rock cracks, sand ripples, soft snow), generated procedurally, is sampled triplanar in the mesh shader and
  multiplied into the albedo, weighted by the splat map (`detail_strength`, `detail_scale`), so close-ups keep texture the baked albedo cannot hold.
* **Water** (`water.h`). A `Water` entity makes a wave-animated surface (`size_x/z`, `wave_amp / length / speed / dir`, `deep_color`, `shallow_color`, `clarity`, `opacity`). Its
  shoreline fade and foam are baked from the depth of the terrain below (`bake_shoreline`) and re-baked when the terrain is sculpted. The surface is blended, double sided.
* **Scatter** (`scatter.h`). A `Scatter` entity places `count` candidates of a kind (conifer, broadleaf, rock, bush) on a terrain, keeping those that satisfy the paint `layer`
  weight, `min/max_slope` (degrees) and `min/max_height`; instances of one `cell` are merged into one mesh, so thousands cost a few draws. After sculpting they are placed again
  once the terrain has been quiet for a moment. The generated cell entities are never saved.
  **Density mask** (`use_mask`, `mask` file): a hand-painted map over the terrain (`ScatterMask`, 0 = nothing grows, 1 = the rules decide; candidates are kept with that
  probability). `ScatterSystem::create_mask / paint_mask / remove_mask / save_mask` edit it from code; the editor's scatter brush paints it (see EDITOR.md). Files are "ISMK"
  (version, size, terrain extent, one byte per cell); a relative `mask` path resolves against `ScatterSystem::set_base_dir`.

## Wind (`engine/terrain/wind.h`)

A `Wind` entity (one per world) is the global wind: `direction` (degrees, 0 = +X, 90 = +Z), `speed`, travelling gusts (`gust_strength / speed / scale`) and a non-travelling
turbulence swirl (`turbulence`, `turbulence_scale`). `WindSystem::update(world, &terrain_system, dt)` advances the time and returns the `WindFrame` for
`SceneRenderOptions::wind`; the renderers put it in the scene block (`sceneblock::kWind`).

* **Foliage sway.** Materials with `wind_strength > 0` (scatter makes them for conifers, trees and bushes; rocks are rigid) move their vertices in the vertex stage (main,
  depth pre-pass and shadow shaders; D3D12 has the same function in HLSL): metres of displacement per m/s of wind, weighted by the vertex's stiffness (height fraction squared). The
  vertex uv carries the data (v = stiffness, u inside its palette block = a per-instance phase) so merged scatter cells need no extra vertex stream. `Scatter::sway` overrides the strength.
* **Shelter.** With `shelter = 1` the system solves a coarse 3D flow around the terrain (pressure projection, `grid_cell` metres, potential flow: valleys and lee slopes lose wind,
  the flow bends around hills; no wakes) whenever the terrain is edited or the direction changes (after a quiet moment), and hands the shader a 2D map of the horizontal wind at
  `shelter_height` above the ground, per unit free stream. `WindSystem::sample(x, y, z, out, phase)` evaluates the same field on the CPU.
* **Particles.** Emitters with `"wind": 1` and a `drag` follow the wind (see docs/VFX.md); `ignis_run` wires `VfxSystem::wind` to `WindSystem::sample`.
* **In the editor.** Create > Wind adds the scene's `Wind` entity (one per scene). The editor's wind system drives the viewport sway, the Particles preview and Simulate (`VfxPreview::set_wind`,
  `Simulation::set_wind`), so emitters with `wind` drift downwind in all three. `samples/assets/fx/leaves.vfx` is a ready-made wind-carried effect.
* **Bodies.** A `WindDrag { drag }` component on a dynamic body relaxes its velocity towards the wind at `drag / mass` per second.

`samples/assets/terrain_scene.json` uses all of them; the `water` and `scatter` ctests cover the systems.

## Running it

```bash
ignis_run --scene samples/assets/terrain_scene.json --cam 190,100,430 --look 190,35,150   # WASD / mouse to fly around
```

`--cam` / `--look` also work with `--headless`. `tests/test_terrain.cpp` (heightfield) and `tests/test_terrain_scene.cpp` (chunks, LOD, splat, bake, ECS
system, draw list), the `run_terrain_vulkan` ctest and the `ignis_hwcheck` golden `tests/golden/terrain.png` (Vulkan and D3D12) cover it.
