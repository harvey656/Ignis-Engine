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
| 3 | Open worlds: cascades that follow the camera, terrain, update scheduling, probe relocation | done |
| 4 | Rough reflections from the probes, quality settings | done |
| 5 | Editor panel and probe view, script ABI, sample project | done |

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
| `cascades` | 1 | Levels of probes (1 to 4): level c has the counts of level 0 and 2^c times its spacing, so each covers twice the extent of the one inside it. |
| `follow_camera` | 0 | 1: the levels centre on the camera and scroll with it (the entity's position is unused). For open worlds. |
| `relocate` | 1 | Moves probes out of walls and away from surfaces, within 0.45 of their cell. |
| `reflections` | 1 | Rough surfaces reflect the probes' light, and sky reflections dim where the probes see less light (see below). |
| `budget_ms` | 0 | > 0: the probes traced each frame adapt to keep the update near this many milliseconds (`probes_per_frame` stays the cap). |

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

Tests: `run_gi_vulkan` / `run_gi_d3d12` render the Cornell box; `run_gi_cascades_vulkan` runs the open-world sample with three
levels following the camera over the terrain; `test_vulkan_scene` and `test_d3d12_scene` check on the GPU that a
red carpet tints the wall behind it, that a wall in shadow gets bounced light, and that a rough metal block reflects the lit room
through the probes (and does not at Low quality).

## Editor

*Create > GI volume* adds a `GiVolume` that covers the scene's meshes, with a spacing of about a sixth of the largest side. The
**Lumina GI** panel (in the Lighting workspace) shows the volume's state: probes and levels, how many are in use, triangles traced,
probe updates, relocated and scrolled-in probes and the last update's time. *Select volume* selects its entity for the inspector,
*Rebuild probes* starts the probes again from scratch (after big changes), and the project's *Lumina GI* switch and *Quality* are the
`rendering.gi` and `rendering.gi_quality` project settings.

*Show probes* draws every probe of one level in the viewport as a dot coloured with the light it holds (the mean of six directions,
tone mapped). A grey ring marks a probe not traced yet, a red ring one switched off inside geometry. *Level* picks the cascade level,
*Dot size* the size of the dots.

![The Lumina GI panel and the probe view](images/gi-editor.png)

`ignis_editor --headless-ui OUT.png --gi-demo FILE.gltf` imports a model, adds a lamp and a volume and shows the probes; the test
`editor_gi_vulkan` / `editor_gi_d3d12` runs it on the Cornell box.

## Scripts

Scripts (C plugins and Rust, see [SCRIPTING.md](SCRIPTING.md)) reach Lumina GI through `IgnisHost`:

| C | Rust | What |
|---|---|---|
| `gi_info(user, &IgnisGiInfo)` | `gi_info() -> Option<GiInfo>` | Probes, probes in use, levels, quality (0 low .. 3 epic), reflections, triangles, probe updates, last update in ms. Fails while no volume is in use. |
| `gi_sample(user, p, n, out)` | `gi_sample(p, n) -> Option<([f32; 3], f32)>` | The bounced light arriving at point `p` on a surface facing `n` (RGB, times the volume's intensity) and the volume's cover there (0 outside, 1 well inside). For gameplay: is this spot dark? Tint a sprite or a sound by the light. |
| `gi_set_quality(user, q)` | `gi_set_quality(GiQuality)` | Switches the quality (as the project setting does) for this run. |
| `gi_reset(user)` | `gi_reset()` | Starts the probes again from scratch. |

The functions are at the end of `IgnisHost` (C: check `host->size` covers `offsetof(IgnisHost, gi_reset)`); in Rust they return `None`
or do nothing on an engine without them. `test_gi_host` checks them on a small scene.

## Sample project

`samples/projects/lumina-room` is a room made only of visual scripts: each wall's graph gives it a box shape and a colour on Start,
and the lamp's graph swings the lamp left and right (`X = 1.3 sin(Time)`), so the red and green bleed on the floor and ceiling follows
it. The volume updates 72 of its 125 probes each frame.

```bash
ignis_run --project samples/projects/lumina-room/.ignisproject --cam 0,2,7.5 --look 0,1.9,0
```

![The Lumina Room sample](images/gi-room.png)

## Reflections

Inside a volume the probes also feed the specular part of the ambient light (`giSpecular` in `shaders/gi.hlsli`):

- **Specular occlusion.** Indoors the sky is not what a surface reflects, yet the environment map still shows it. Where the probes see
  less light than the environment would give (the ratio of their diffuse light to the environment's), the environment's reflections
  are dimmed by that ratio. They are never brightened.
- **Rough reflections.** A probe's map holds, for each direction, a cosine-weighted average of the light arriving from it: just what a
  wide specular lobe sees. Surfaces with roughness above about 0.15 read the probes along the reflection vector, taking over fully from
  0.6 up, so a rough metal block in a lit room reflects the room and not the sky outside. Smooth surfaces keep the environment's
  sharper reflections (dimmed as above): the probes are far too coarse for mirrors.

`GiVolume::reflections` 0 turns both off. The CPU twin is `ProbeVolume::sample` / `ProbeCascades::sample` (a lookup direction other
than the normal).

## Quality

`GiQuality` scales what the volumes ask for, without touching the scenes: the project setting **Effects > GI quality**
(`rendering.gi_quality` in `config/settings.json`), `ignis_run --gi-quality=low|medium|high|epic`, or `GiSystem::set_quality`.

| Quality | Rays | Probes per frame (and `budget_ms`) | Levels | Rough reflections |
|---|---|---|---|---|
| Low | x 0.5 | x 0.5 | at most 2 | off (specular occlusion stays) |
| Medium | x 0.75 | x 0.75 | as authored | on |
| High (default) | as authored | as authored | as authored | on |
| Epic | x 1.5 | x 2 | as authored | on |

**Effects > Lumina GI** (`rendering.gi`) turns GI off for the whole project, like `--no-gi`. The editor viewport follows both settings.

## Open worlds

A few hundred metres of terrain cannot be covered with probes 2 m apart, and need not be: detail matters near the camera. Give the
volume `follow_camera` 1 and `cascades` 2 to 4, and keep `size` / `spacing` to what the camera's surroundings need:

```json
"GiVolume": {"size": [48, 24, 48], "spacing": 4, "rays": 96, "probes_per_frame": 384, "cascades": 3, "follow_camera": 1, "budget_ms": 6}
```

This is the open-world sample's volume: 12 x 6 x 12 probes a level, levels 4, 8 and 16 m apart covering 48, 96 and 192 m around the
camera (2592 probes).

- **Cascades.** A surface uses the finest level that covers it. Inside a level's last cell it blends into the next level, and past the
  outermost level into the environment light, so there are no seams.
- **Scrolling.** Each level's probes sit on a world-aligned grid (cell centres). When the camera crosses a cell, the level moves by
  whole cells: probes still in range keep their light, and only the slab that came into range is new.
- **Scheduling.** Probes never traced (new, scrolled in or moved by relocation) go first, finest level first. The rest of the frame's
  budget is shared 4 : 2 : 1 between the levels from the finest out, round robin within a level. With `budget_ms` the count adapts to
  the measured cost of a probe. New probes are not used until traced, so the lighting never shows black probes.
- **Scene region.** Only meshes within the outermost level and half its extent around it are traced. The region moves in steps of a
  quarter of that extent, so the trace scene (a BVH) is rebuilt only every so often as the camera travels, and when something in the
  region changes.
- **Terrain.** `ignis_run` and the editor give GiSystem the terrain as a ground function (`GiSystem::set_ground`,
  `TerrainSystem::surface_at`): the region's ground is sampled as a grid of up to 160 x 160 cells (at most half the spacing apart) with
  the splat layers' colours, in place of the terrain's chunk meshes. Scatter (grass, trees) is left out: too many triangles for what it adds.
- **Relocation.** A probe whose rays mostly hit back faces is inside geometry: it moves out through the nearest back face, up to 0.45 of
  its cell, and is traced again. One closer than 0.2 cells to a surface moves away from it. The offsets reach the shaders through the
  atlases, so lighting is sampled from where the probe really is.

Costs (lavapipe CI machine, 8 threads): the open-world volume above settles at about 60 to 80 probes a frame in its 6 ms budget, plus
under a millisecond to convert the changed tiles; a frame where a level scrolls converts and uploads its whole atlas again (a few ms).
The atlases are uploaded whole whenever they change.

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
