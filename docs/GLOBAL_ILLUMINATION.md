# Lumina GI (global illumination)

Lumina GI lights surfaces with light that has bounced off other surfaces: a red wall tints the floor next to it, a sunlit courtyard
brightens the rooms that open onto it, and a closed room with a lamp lights up its corners, but light does not leak through walls.
It is dynamic: lights, the sun and the scene can change, and the lighting follows within a few frames.

It works like DDGI (dynamic diffuse global illumination): a grid of **irradiance probes** covers the area. Each probe traces rays into
the scene; what a ray hits is shaded with the direct lights (with shadows), its emissive light and the probes' previous values (one
more bounce with every update), and rays that leave the scene see the sky. A probe keeps, for every direction (an octahedral map, 6 x 6
texels), the light arriving from around it, and the mean distance to geometry (14 x 14 texels). A surface blends the eight probes
around it, weighting out probes it cannot see (a Chebyshev test on the distances), so light stays on its side of a wall. Probes
inside geometry (most of their rays hit back faces) are switched off. Updates are spread over frames and blended over time.

![The Cornell box sample without (left) and with Lumina GI (right)](images/gi-cornell.png)

| Stage | What | State |
|---|---|---|
| 1 | Core: CPU ray tracer (BVH), probe volume, octahedral maps, visibility, multiple bounces, tests | done |
| 2 | Renderers: the `GiVolume` component, scene gather, probe atlases sampled by mesh and particle shaders on Vulkan and Direct3D 12 | done |
| 3 | Open worlds: cascades that follow the camera, terrain, update scheduling, probe relocation | planned |
| 4 | Rough reflections from the probes, quality settings | planned |
| 5 | Editor panel and probe view, script ABI, sample project | planned |

## Using it

Add a **`GiVolume`** component to an entity: the volume is a box of `size` metres centred on the entity, filled with probes
`spacing` apart (one per cell, at most 64 per axis and 32768 in all). The first enabled volume in the scene is used.

| Field | Default | Meaning |
|---|---|---|
| `size` | 16 8 16 | The box, in metres. |
| `spacing` | 2 | Distance between probes. |
| `rays` | 128 | Rays per probe update. |
| `probes_per_frame` | 256 | Probes updated each frame (0: all of them every frame). |
| `intensity` | 1 | Multiplies the bounced light. |
| `hysteresis` | 0.95 | How much of the old value an update keeps. |
| `enabled` | 1 | 0 turns the volume off. |

`GiSystem` (`engine/gi/gi_system.h`) does the rest each frame, in `ignis_run` and the editor viewport: it gathers the scene's static
and moving meshes (rebuilding the BVH only when meshes, transforms or materials change), their materials (base colour times the
texture's average colour; unlit materials glow; blended materials are skipped), the lights and the sky (the environment map or the
gradient), updates the probes on the job system and hands the atlases to the renderer as a `GiFrame` in `SceneRenderOptions::gi`.
A new volume gets two full updates first so it does not fade in. The renderers upload the atlases when they change, and the mesh and
particle shaders (`shaders/gi.hlsli`) replace the diffuse ambient light with the probes' irradiance inside the volume, fading back
to the environment light at its edges.

`ignis_run --no-gi` turns it off, to compare; on exit `ignis_run` prints the probe count and the time of the last update.

```bash
ignis_run --gltf samples/assets/gi/cornell.gltf --scene samples/assets/gi/cornell_scene.json --cam 0,2,7.5 --look 0,1.9,0
```

Tests: `run_gi_vulkan` / `run_gi_d3d12` render the Cornell box; `test_vulkan_scene` and `test_d3d12_scene` check on the GPU that a
red carpet tints the wall behind it and that a wall in shadow gets bounced light.

## The core

`engine/gi/gi.h` (namespace `ignis::gi`), tests in `tests/test_gi.cpp`.

```cpp
gi::TraceScene scene;                       // what the probes see
uint32_t white = scene.add_material({{0.8f, 0.8f, 0.8f}, {}});
scene.add_mesh(positions, vertex_count, 3, indices, index_count, world_matrix, white);
scene.build();

gi::Lights lights;
lights.directional.push_back({sun_direction, sun_color * intensity});
lights.sky = [&](gi::V3 d) { return sky_radiance(d); };

gi::VolumeDesc desc;                         // 8 x 4 x 8 probes, 2 m apart
desc.origin = {-7, 0.5f, -7};
gi::ProbeVolume volume(desc);
volume.update(scene, lights, 64, &jobs);     // 64 probes this frame (0: all), on the job system
gi::V3 e = volume.irradiance(P, N, view);    // irradiance / pi at P, as envDiffuse in mesh.frag
```

The atlases (`irradiance_atlas`, `distance_atlas`) are what the renderers upload: probe (x, y, z) is the tile in column
x + y * counts.x, row z, each tile with a one-texel border for bilinear filtering of the octahedral map.

| Setting | Meaning |
|---|---|
| `spacing`, `counts` | The grid. Probes 1 to 4 m apart suit rooms; wider spacing suits open ground. |
| `rays` | Rays per probe update (16 to 1024; 128 by default). More: less noise, more time. |
| `hysteresis` | How much of the old value an update keeps (0.95): higher is smoother but slower to react. |
| `max_distance` | Rays longer than this see the sky (0: 1.5 x spacing x the largest count). |
| `normal_bias`, `view_bias` | How far sampling moves off the surface, in units of the spacing; against leaks and dark seams. |
| `backface_limit` | The share of back-face hits above which a probe counts as inside geometry. |
