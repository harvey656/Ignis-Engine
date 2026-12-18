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

| Stage | What | State |
|---|---|---|
| 1 | Core: CPU ray tracer (BVH), probe volume, octahedral maps, visibility, multiple bounces, tests | done |
| 2 | Renderers: the `GiVolume` component, scene gather, probe atlases sampled by mesh and particle shaders on Vulkan and Direct3D 12 | planned |
| 3 | Open worlds: cascades that follow the camera, terrain, update scheduling, probe relocation | planned |
| 4 | Rough reflections from the probes, quality settings | planned |
| 5 | Editor panel and probe view, script ABI, sample project | planned |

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
