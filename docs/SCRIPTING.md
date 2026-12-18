# Scripting

A script is a **shared library** (`.dll` / `.so` / `.dylib`) loaded by the `ignis_run` runtime (or any host built on
`engine/script`). It can be written in anything that exports C functions; Rust has first-class support.

```
ignis_run --script PLUGIN [--scene FILE.json] [--gltf FILE] [--hdr FILE.hdr] [--fly] [--api vulkan|d3d12]
          [--headless OUT.png --frames N] [--validation] [--no-hot-reload]
```

Windowed, the plugin file is polled; rebuild it while the window is open and the runtime calls `ignis_script_stop`, loads
the new library (from a temp copy, so the linker can overwrite the original on Windows) and calls `ignis_script_start`
again. The **world survives** a reload (entities and components stay); plugin-global state does not, so a script that
spawns in `start` should clean up in `stop` or tolerate duplicates. `--headless` runs a fixed 1/60 s step for N frames and
writes the last frame as a PNG (used by CI).

## Render settings in scene files

A scene file may carry the render settings (`ctx.render` / `IgnisRenderSettings`) in an optional top-level `"render"` block, so a scene looks the same wherever it is loaded:

```json
{ "format": "ignis-scene", "version": 1, "entities": [ ... ],
  "render": { "shadows": true, "shadow_softness": 1.5, "ssao": true, "ssao_radius": 0.6, "ssao_strength": 1,
              "bloom": true, "bloom_threshold": 1, "bloom_intensity": 0.35, "taa": false, "taa_blend": 0.1,
              "sky_top": [0.1, 0.15, 0.4], "sky_horizon": [0.75, 0.8, 0.9], "ground": [0.25, 0.25, 0.27],
              "env_intensity": 1, "implicit_sun": true, "draw_background": false,
              "exposure": 1, "contrast": 1, "saturation": 1, "vignette": 0,
              "dof": false, "dof_focus": 10, "dof_range": 2, "dof_blur": 8 } }
```

The last row is post-processing (`IgnisPostSettings`, `ctx->post`, Rust `ctx.post`; appended to the context, so check `size` covers it; saved only when
not at the defaults): `exposure` scales the light before tone mapping, `saturation`, `contrast` (about mid grey) and `vignette` (0..1) grade the result, and
`dof` turns on depth of field: pixels within `dof_range` metres of `dof_focus` stay sharp, the blur grows with distance from that band up to `dof_blur`
pixels (the sky counts as infinitely far; opaque geometry only). The defaults leave the image bit-identical. The editor's View > Rendering menu has the same
controls. (The C scene-file functions `ignis_scene_*_file_ex` carry only `IgnisRenderSettings`; the post keys are applied by `ignis_run` and the editor.)

Every key is optional (a missing key keeps the current value); unknown keys, wrong types and out-of-range values are errors and nothing is loaded. `ignis_run --scene` applies the block before the script starts (the script may still change `ctx.render`). From C: `ignis_scene_save_file_ex(world, path, &settings)` writes the block and `ignis_scene_load_file_ex(world, path, &count, &settings, &found)` applies it on top of `settings`; from Rust: `ctx.save_scene(path)` / `ctx.load_scene(path)` (or `World::save_file_with_render` / `load_file_with_render`). The plain `scene_*` functions neither write nor read the block.

## The ABI (`include/ignis/script.h`)

A plugin exports four functions:

| function | when |
|---|---|
| `uint32_t ignis_script_abi(void)` | returns `IGNIS_SCRIPT_ABI_VERSION` (1); a mismatch refuses the load |
| `int ignis_script_start(IgnisScriptContext*)` | after load / reload; nonzero aborts the host |
| `void ignis_script_update(IgnisScriptContext*)` | once per frame, main thread |
| `void ignis_script_stop(IgnisScriptContext*)` | before unload and at exit |

`IgnisScriptContext` carries the world, `IgnisCore` (ids of the engine's own components: Transform, Parent, WorldMatrix,
Camera, MeshRenderer, Name, Light), the camera entity, `time`/`dt`/`frame`, `IgnisInput` (key down/pressed, mouse delta
while the right button is held), `IgnisRenderSettings` (shadows, soft shadows, SSAO, bloom, TAA, sky, ... read by the host
every frame, so scripts may change them), an `IgnisHost` (built-in primitives, materials, glTF loading, quit, log) and an
`IgnisApi`: a table of the Core ABI functions, so **a plugin has no link-time dependency on the engine**.

Conventions are the engine's: right-handed, +Y up, cameras and lights look down -Z, quaternions are (x, y, z, w), matrices
are column-major, angles in radians. The host calls `ignis_propagate_transforms` after each `update`, so scripts only
write `Transform`. A mesh entity needs `Transform`, `WorldMatrix` (derived, add it zeroed) and `MeshRenderer`.

## Animation

`load_gltf` registers one animation entry per clip of the file (indices are global, in load order). A script lists and drives
them through the host table (`animation_count`, `animation_name`, `animation_duration`, `animation_play(index, loop, speed)`,
`animation_stop`); the host advances every playing clip each frame and writes the pose into the entities' `Transform`s, after the
script's `update` and before transform propagation. From Rust: `ctx.animation_count()`, `ctx.play_animation(i, true, 1.0)`, ... Without a
script, `ignis_run --gltf model.gltf --play` loops all clips. Skinned meshes (glTF skins) follow their joint entities automatically.
`samples/assets/wave_column.gltf` is a small skinned, animated model (`tools/make_sample_skinned.py` regenerates it).

### Animation graphs (blending and state machines)

A model can be driven by a state machine instead of raw clips. `graph_load(model, json_path)` attaches a graph to the `model`-th animated
glTF loaded (`model_count`); `graph_set_float(model, name, v)` (bools: 0/1), `graph_trigger`, `graph_crossfade(model, state, seconds)` and
`graph_state(model)` drive and inspect it (Rust: `ctx.graph_load(0, path)`, `graph_set_bool`, ...). Each frame the host advances the
graph, blends the states (and, during a crossfade, both of them) per node and per channel (only channels a clip animates are written,
others keep their rest or other-state value) and writes the result into the `Transform`s. `ignis_run --gltf M --graph G.json --param name=value`
does the same without a script. Format:

```json
{"parameters": {"excited": 0},
 "states": [{"name": "idle", "clip": "idle", "loop": true, "speed": 1}, {"name": "wave", "clip": "wave"}],
 "default": "idle",
 "transitions": [{"from": "idle", "to": "wave", "duration": 0.4, "exit_time": 0.9,
                  "conditions": [{"param": "excited", "greater": 0.5}]}]}
```

`clip` is a clip name or index; `from` may be `"*"` (any state). Conditions (all must hold): `greater`, `greater_equal`, `less`,
`less_equal`, `equal`, `not_equal` (a number), `is` (bool) or `trigger: true`; `exit_time` (fraction of the clip) delays a transition until
the source clip has played that far. A bad file is rejected with an error message. `samples/assets/wave_column.graph.json` is an example.

**Blend trees.** A state may name several clips instead of one and mix them by one or two parameters (walk <-> run by speed, a strafe
disc by direction). Replace `"clip"` with `"blend"`:

```json
{"name": "locomotion", "loop": true,
 "blend": {"param": "speed", "points": [{"clip": "idle", "at": 0}, {"clip": "walk", "at": 1.5}, {"clip": "run", "at": 4}]}}
{"name": "strafe",
 "blend": {"params": ["x", "y"], "points": [{"clip": "fwd", "at": [0, 1]}, {"clip": "back", "at": [0, -1]}, {"clip": "left", "at": [-1, 0]}, {"clip": "right", "at": [1, 0]}]}}
```

One parameter: linear between the two neighbouring points (clamped beyond the ends, points may be in any order). Two parameters:
inverse-distance weights (exactly the clip on a point). The clips play phase-locked (one normalised time, so footfalls stay in step) and the
state's duration is the weighted average of the clips', so `exit_time` and looping work as for single clips. Blend states mix with
other states and crossfades like any other.

### Inverse kinematics

Constraints are solved after animation each frame (so they win over the animated pose) in the order they were added; `ik_add_two_bone` (arm /
leg: `root`, `mid`, `end` entities, world `target`, optional `pole` point the elbow/knee bends toward, `weight` 0..1) and `ik_add_look_at`
(turn a joint so its local `forward_axis`, default -Z, points at a target, with an optional `max_angle`) return a handle; `ik_set_target(handle,
target, pole, weight)` (call it every frame, a negative weight keeps the old one) and `ik_remove`. Members exist only if `size` covers
`offsetof(IgnisHost, ik_remove)`. Constraints on destroyed entities drop out. Bone lengths come from the joints' local positions, and a
target out of reach straightens the chain toward it. Rust: `ctx.ik_two_bone(root, mid, end, target, pole, weight)`, `ik_look_at`,
`ik_set_target`, `ik_remove`. The solvers are also usable directly from C++ (`engine/scene/ik.h`: `solve_two_bone_ik`, `solve_look_at_ik`, `IkSystem`).

### Navigation

`nav_find_path`, `nav_nearest_point`, `nav_raycast`, `nav_random_point`, `nav_move_to`, `nav_stop`, `nav_agent_info`, `nav_add_obstacle` and `nav_remove_obstacle` query the navigation mesh and drive `NavAgent`s; members exist only if `size` covers `offsetof(IgnisHost, nav_remove_obstacle)`. See [NAVIGATION.md](NAVIGATION.md); the Pathfinding Demo sample is a Rust script using all of them.

### Brushes and visibility

`brush_spawn`, `brush_info`, `brush_set_material`, `bsp_info`, `bsp_locate`, `bsp_can_see` and `bsp_box_visible` make brushes (box, wedge, cylinder, cone, stairs) and ask the BSP tree of the world's brushes what can be seen from where: the potentially visible sets the renderer culls with (members exist only if `size` covers `offsetof(IgnisHost, bsp_box_visible)`). See [BRUSHES.md](BRUSHES.md#scripts); the Brush Keep sample is a Rust script using all of them.

### Characters

`character_add`, `character_move` and `character_info` give an entity a [character controller](CHARACTER.md) (a capsule that walks over terrain, meshes and brushes, steps up ledges and jumps; with a matching capsule collider), tell it where to walk, whether to run and to jump, and read back its position, velocity and whether it stands on the ground (members exist only if `size` covers `offsetof(IgnisHost, character_info)`). `player` 1 hands it to the keyboard, mouse and camera of `ignis_run` and the editor's Play.

### Game AI

`ai_bb_get`, `ai_bb_set`, `ai_bb_erase`, `ai_emit_sound`, `ai_agent_info` and `ai_set_tree` work on entities with an `AIAgent` (members exist only if `size` covers `offsetof(IgnisHost, ai_set_tree)`), and the plugin may export `ignis_script_ai_action` to implement `action` nodes of behaviour trees (Rust: override `Script::ai_action`). See [AI.md](AI.md).

`net_mode`, `net_stats`, `net_client_id`, `net_replicate`, `net_id_of`, `net_entity`, `net_owner`, `net_rpc_on`, `net_rpc`, `net_clients`, `net_enable_prediction`, `net_input` and `net_kick` work when the process runs a multiplayer session (`ignis_run --serve` / `--connect`, the editor's multiplayer test; members exist only if `size` covers `offsetof(IgnisHost, net_kick)`); the plugin may export `ignis_script_net_rpc`, `ignis_script_net_event` and `ignis_script_net_step` (Rust: `Script::net_rpc`, `net_event`, `net_step`). See [NETWORKING.md](NETWORKING.md); the Multiplayer Demo sample is a Rust script using all of them.

`p2p_stats`, `p2p_input`, `p2p_peer`, `p2p_world_checksum`, `p2p_leave` and `p2p_start` work when the process runs a peer-to-peer lockstep match (`ignis_run --p2p-host` / `--p2p-join`, the editor's lockstep test; members exist only if `size` covers `offsetof(IgnisHost, p2p_start)`); the plugin may export `ignis_script_p2p_step`, `ignis_script_p2p_checksum`, `ignis_script_p2p_save`, `ignis_script_p2p_load` and `ignis_script_p2p_event` (Rust: `Script::p2p_step`, `p2p_checksum`, `p2p_save`, `p2p_load`, `p2p_event`, and `DetRng`). See [NETWORKING.md](NETWORKING.md#lockstep-and-peer-to-peer); the Lockstep Demo sample is a Rust script using all of them.

## Material graphs

`material_graph_load(path)` compiles a [material graph](MATERIALS.md#scripts) (`.igmat`) once and returns its index; `material_set_graph(material, graph)` makes a material from `create_material` an instance of it; `material_set_param(material, name, value)` / `material_get_param` set and read one parameter of that material alone (no shader is rebuilt), and `material_set_texture(material, name, path)` points a texture parameter at an image (members exist only if `size` covers `offsetof(IgnisHost, material_set_texture)`). Rust: `ctx.material_graph_load`, `ctx.material_set_graph`, `ctx.material_set_param`, `ctx.material_param`, `ctx.material_set_texture`; example: `bindings/rust/examples/glow`.

`gi_info`, `gi_sample(p, n, out)`, `gi_set_quality` and `gi_reset` read and steer [Lumina GI](GLOBAL_ILLUMINATION.md#scripts) (members exist only if `size` covers `offsetof(IgnisHost, gi_reset)`). Rust: `ctx.gi_info()`, `ctx.gi_sample(p, n)`, `ctx.gi_set_quality(..)`, `ctx.gi_reset()` (on an older engine they return `None` / do nothing).

## Audio

Members `audio_play`, `audio_stop`, `audio_is_playing`, `audio_set_voice` and `audio_set_bus` (present when `host->size` covers `audio_set_bus`) play `.sound` assets or clip files,
optionally placed at a world position, and control buses; see [AUDIO.md](AUDIO.md#from-scripts-c-abi-includeignisscripth). Rust: `ctx.play_sound(path, Some(pos), volume, pitch)`,
`stop_sound`, `sound_playing`, `set_voice`, `set_bus`. `AudioSource` components in the scene need no calls.

## UI

Members `ui_events`, `ui_set_text`, `ui_get_text`, `ui_set_value`, `ui_get_value`, `ui_set_visible`, `ui_set_enabled` and `ui_pointer_over` (present when `host->size` covers
`ui_pointer_over`) read the events of the runtime UI (clicks, toggles, slider / text / list changes, focus, hover: the frame before the script's update) and set texts, values and
visibility of nodes by the `"name"` they have in their `.ui` asset; see [UI.md](UI.md#from-scripts-c-abi). Rust: `ctx.ui_events()`, `set_ui_text`, `ui_text`, `set_ui_value`,
`ui_value`, `set_ui_visible`, `set_ui_enabled`, `ui_pointer_over` (example: `bindings/rust/examples/menu`). `UiCanvas` components in the scene need no calls.

Members `terrain_height` and `terrain_raycast` (present when `host->size` covers `terrain_raycast`) answer ground queries against the scene's `Terrain` components in world space
(the entity's Transform, rotation and scale included; the matrices of the latest propagation): `terrain_height(x, z, &y, normal | NULL)` returns 1 and the surface height / unit
normal when a terrain covers (x, z); `terrain_raycast(origin, dir, max_distance, &hit)` fills an `IgnisRayHit` (entity = the terrain entity). They return 0 on hosts without a
terrain system. Rust: `Context::terrain_height(x, z) -> Option<(f32, [f32; 3])>` and `terrain_raycast(origin, dir, max) -> Option<RayHit>`. See [docs/TERRAIN.md](TERRAIN.md).

Members `sky_info`, `sky_set_time`, `sky_set_time_speed` and `weather_set` (present when `host->size` covers `weather_set`) read and steer the scene's `Sky`:
`sky_info(&info)` fills an `IgnisSkyInfo` (date and clock, sun and moon directions and heights, the moon's phase, the light at the ground, night, star visibility,
cloud coverage and the light through the clouds, the weather preset and its blend, the weather's wind) and returns 1 when there is a sky; `sky_set_time(hours)` moves
the clock within the day it shows; `sky_set_time_speed(speed)` sets `Sky.time_speed`; `weather_set("storm", seconds)` changes the weather (`seconds` < 0: the
component's transition, 0: at once), adding a `Weather` component if needed. Rust: `ctx.sky() -> Option<SkyInfo>`, `set_time_of_day`, `set_time_speed`,
`set_weather(preset, Option<f32>)` and `WEATHER_PRESETS` (example: `bindings/rust/examples/weather`). See [docs/LIGHTING.md](LIGHTING.md#weather).

Members `clouds_get` and `clouds_set` (present when `host->size` covers `clouds_set`) read and change the clouds: an `IgnisCloudSettings` holds the sky's `Clouds`
mode (off / layer / volumetric), quality, resolution (full / half / quarter), temporal, coverage, density and type, and `Sky.light_shafts`. `clouds_get(&s)` returns 1
when the sky has a `Clouds` component; `clouds_set(&s)` writes all of them back (NaN or infinite values are refused; out-of-range ones are clamped when the sky next
updates). While a `Weather` component is on the sky the weather sets coverage, density and type, so read the clouds' current coverage from `sky_info`. Rust:
`ctx.clouds() -> Option<CloudSettings>` and `ctx.set_clouds(&CloudSettings)` (read, change, write; the Day and Night sample's C / M / L keys use them).

## Input actions

`IgnisHost::input_action(user, "jump", &flags)` gives the state of a named action from the project's settings (`IGNIS_INPUT_HELD`,
`IGNIS_INPUT_PRESSED`, `IGNIS_INPUT_RELEASED`; returns 0 when the project has no such action) and `input_key(user, "Space", &flags)` the same for
one key by name. In Rust: `ctx.action("jump")` (an `Option<ButtonState>`), `ctx.action_held`, `ctx.action_pressed` and `ctx.key("F5")`. The
actions, their keys and the key names are in [PROJECTS.md](PROJECTS.md#input-actions); edit them in the editor's Project Settings > Input. Both
`ignis_run` and the editor's Simulate (while the viewport has focus) feed them. `IgnisInput.key_down` (a fixed set of 19 keys) stays as it was.

## Pointer, picking and entity lookup

`IgnisScriptContext::pointer` (an `IgnisPointer`, present when `ctx->size` covers it) carries the mouse: `x`, `y` in viewport pixels (top-left origin), `wheel`, the `buttons` held (`IGNIS_BUTTON_LEFT/RIGHT/MIDDLE`), `pressed` / `released` since the previous update, the `viewport_w` / `viewport_h` the host renders at and `inside` (the pointer is over the viewport and not over a runtime UI widget). `ignis_run` fills it from the window; the editor's Simulate fills it while the viewport is hovered and the camera is not being flown; headless runs have the viewport size but no pointer.

Host functions (appended to `IgnisHost`; check `host->size >= offsetof(IgnisHost, physics_set_angular_velocity) + sizeof(void*)`):

* `find_entity(name)`: the first entity whose `Name` is exactly `name`; `find_entities(prefix, out, max)`: the entities whose name starts with `prefix` (creation order); `entity_name(e, out, capacity)`.
* `screen_ray(camera, x, y, vw, vh, origin, dir)`: the world ray through a viewport pixel of a camera entity (perspective or orthographic, from its Transform / WorldMatrix). With the pointer's `x`, `y`, `viewport_w`, `viewport_h` it is mouse picking: feed the ray to `physics_raycast` / `terrain_raycast`.
* `physics_angular_velocity` / `physics_set_angular_velocity` (radians per second, world axes).

* `physics_overlap_sphere(center, radius, layer_mask, out, max)` / `physics_overlap_box(center, half, rotation, layer_mask, out, max)` (member check `offsetof(IgnisHost, physics_overlap_box)`): the entities whose colliders touch the probe (spheres, boxes, capsules, hulls, compounds and triangle meshes are all tested exactly; triggers are not reported; the layer mask filters by collider layer). Rust: `ctx.overlap_sphere(..)`, `ctx.overlap_box(..)`.
* `spawn_prefab(path, root, out, max)` (member check `offsetof(IgnisHost, spawn_prefab)`): spawns an editor prefab (`*.prefab`) into the world: all its entities with their components and hierarchy, the root placed at `root` (the file stores it at the identity), returns how many were created (root first), 0 on failure with the reason in the host log; a damaged file creates nothing. The editor's cube / sphere / plane meshes map to the host's primitives; a MeshRenderer that names an imported glTF mesh is cleared (kNoAsset) -- load the glTF yourself and assign the mesh -- and material indices past the host's tables are cleared. Components the world does not know are skipped, and the editor's instance bookkeeping is never copied, so the result is plain entities (physics, lights, names ... work as in the scene). Rust: `ctx.spawn_prefab(path, Some(transform), max)`.

In Rust: `ctx.pointer` (`down` / `pressed` / `released` / `inside`, `wheel`, `x`, `y`), `ctx.pointer_ray()`, `ctx.screen_ray(..)`, `ctx.find_entity(..)`, `ctx.find_entities(..)`, `ctx.entity_name(..)`, `ctx.angular_velocity(..)`, `ctx.set_angular_velocity(..)`. `bindings/rust/examples/picker` clicks crates with the mouse (and, headless, at frames 30 and 60 in the middle of the view); `tests/test_script_queries.cpp` covers the host side.

### Sample game: Beacon Hunt

`bindings/rust/examples/beacons` + `samples/assets/game_scene.json` + `samples/assets/ui/game_hud.ui` is a small playable level that uses most of the engine at once:
procedural terrain with water, wind and scatter (conifers, trees, rocks); the player walks on `terrain_height` and cannot wade into the water; beacons are
glowing meshes with campfire effects (`spawn_effect`) that you collect for a sound (`play_sound`) and a burst of leaves (`burst_effect`); a UI canvas is the HUD
(`set_ui_text` / `set_ui_value`); crates are dynamic bodies and **E** sends a pulse that shoves everything inside a sphere (`overlap_sphere`); a scarecrow's head follows
you through a look-at constraint (`ik_look_at` / `ik_set_target`); and the post-processing settings pulse the exposure on a pickup and close the vignette while draining
the colour as the 90 second clock runs out (`ctx.post`). Build and run from the repository root:

```bash
cargo build --release --manifest-path bindings/rust/examples/beacons/Cargo.toml
build/ignis_run --scene samples/assets/game_scene.json --script bindings/rust/examples/beacons/target/release/libbeacons.so
```

WASD walks (Shift runs), arrow keys or the mouse with the right button held look around, R restarts. With no key pressed for a few frames an autopilot plays, so
`--headless out.png --frames 360` finishes the level and logs `all beacons collected` (CI checks for that line).

## Rust

`bindings/rust/ignis-rs` with the `plugin` feature links nothing from the engine and routes every call through the
`IgnisApi` table instead:

```toml
[lib]
crate-type = ["cdylib"]
[dependencies]
ignis-rs = { path = "...", features = ["plugin"] }
```

```rust
use ignis_rs::{export_script, Context, Script};
struct MyScript;
impl Script for MyScript {
    fn start(ctx: &mut Context) -> Self { /* spawn entities */ MyScript }
    fn update(&mut self, ctx: &mut Context) { /* per frame */ }
}
export_script!(MyScript);
```

Panics are caught at the boundary (the frame's update is skipped) rather than unwinding into C++. A complete example is
[`bindings/rust/examples/spinner`](../bindings/rust/examples/spinner). Without the feature, `ignis-rs` links the engine
as a library and also offers `World::register_core`, `propagate_transforms`, and the core component types for host-side tools.

## C / C++

Include `ignis/script.h`, export the four functions (`IGNIS_SCRIPT_EXPORT`), and use `ctx->api->...` for world access.
`tests/script_plugin.cpp` is a minimal plugin.

## Limits (current)

Scripts run on the main thread and are trusted native code (no sandbox). Asset handles are plain indices into the host's
tables. Physics: see [PHYSICS.md](PHYSICS.md) (`--collide` gives a loaded glTF a static mesh collider; the built-in primitives include a capsule and a hexagonal prism; `physics_add_hull` / `physics_add_hull_body` make convex-hull bodies `physics_set_ccd` turns on continuous collision detection, `physics_add_decomposition` / `physics_add_compound_body` make dynamic concave bodies, `physics_set_rolling_resistance` (and slider / cone joints through `physics_add_joint`), `physics_set_filter` / `physics_set_trigger` / `physics_trigger_events` do collision filtering and sensors, and `mesh_create` makes a render mesh from triangles, `set_morph_weights` sets the blend-shape weights of a glTF node that has morph targets). Verified on Linux with software Vulkan; the D3D12 runner path is built and tested in
CI only.
