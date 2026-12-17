# Character controller

A `CharacterController` makes an entity walk: a capsule that moves over terrain, meshes, brushes and any other collider, climbs slopes up to a
limit and steps up ledges, falls under gravity and jumps. It is moved by its own sweep-and-slide (`engine/physics/character.{h,cpp}`), not by the
rigid-body solver, so it never tips over, bounces or slides on its own.

## The component

The entity's `Transform` position is the character's **feet** (the bottom of the capsule); the capsule stands upright. Settings (scene JSON names):

| field | default | meaning |
|---|---|---|
| `radius`, `height` | 0.35, 1.8 | capsule radius and total height (m) |
| `step_height` | 0.35 | ledges up to this high are stepped onto; the character also follows ground this far down instead of launching off it |
| `max_slope` | 50 | steepest walkable slope (degrees); steeper ground is a wall it slides down |
| `gravity`, `jump_speed` | 20, 6.5 | m/s², take-off speed (a jump rises about `jump_speed² / 2·gravity`, 1.05 m) |
| `walk_speed`, `run_speed` | 4.5, 8 | m/s |
| `acceleration`, `air_control` | 40, 0.3 | m/s² toward the wanted speed on the ground; the share of it available in the air |
| `mask` | all | collider layers that block it |
| `move`, `run`, `jump` | | **input**, written each frame: the world-space direction to walk in (y ignored, length ≤ 1 is the share of full speed), run, jump (cleared once used) |
| `velocity`, `grounded`, `ground_normal` | | **state**, written by the update |
| `player` | 0 | 1: the keyboard and mouse of `ignis_run` and the editor's Play drive it |
| `camera` | 2 | the player's view: 0 none (leave the camera alone), 1 first person, 2 third person |
| `camera_distance`, `eye_height` | 4, 1.6 | third-person distance behind the eye; eye height above the feet |
| `yaw`, `pitch` | | view angles in radians, as `FlyCamera` (yaw 0 looks down −Z) |

The controller needs no collider of its own. Give it a capsule (`character_collider(c)` makes the matching one, scripts' `character_add` adds it)
if rays, overlaps, triggers' other side and dynamic bodies should see the character; its own collider never blocks its moves. The character
turns (yaw only) to face the way it walks.

## How it moves

`CharacterSystem::update(world, physics, dt)` runs after `PhysicsWorld::update`, so characters see bodies where the step left them. For each
character it accelerates toward the wanted velocity, applies gravity or the jump, gathers the colliders within reach once (`PhysicsWorld::overlap`),
then moves in pieces of at most half the radius (fast moves do not tunnel through thin walls). After each piece it pushes the capsule out of what it
overlaps using `PhysicsWorld::probe_contacts` (contact normal and depth per touching part, per triangle on meshes and heightfields):

* **walkable** ground (normal within `max_slope` of up) lifts it straight up, so it stands still on slopes instead of sliding;
* **steeper** surfaces push it sideways only, so walking into them cannot climb them; ceilings stop upward speed;
* blocked by a wall while on the ground, a ray down just ahead of the capsule looks for walkable ground no higher than `step_height`: if there is
  room it **steps up** onto it (stairs, kerbs, brush steps);
* after the move it **snaps down** up to `step_height` if it was on the ground and is not jumping, so walking down stairs and ramps keeps it grounded.

`character_camera(world, physics, e, mode, &transform)` gives the camera pose: first person at the eye, or third person behind it along the view
direction, pulled in front of anything a ray hits so walls do not hide the character. `apply_character_input(c, CharacterInput)` turns
keyboard-and-mouse style input (forward / right, mouse motion, run, jump) into `move`, `yaw` and `pitch`.

## In ignis_run and the editor

* **ignis_run**: if the scene has a controller with `player` set, WASD walks relative to the view, Shift runs, Space jumps and the mouse looks
  (captured at start and on a left click; Esc quits). Its `camera` mode drives the scene camera unless `--fly` is given. Every controller is
  updated each frame, players or not, so scripts and AI can drive others.
* **Editor**: add the component from the inspector. In Play, a `player` character takes WASD / Shift / Space while the viewport has focus and turns
  with the right-mouse look, and the viewport views through its camera; Stop restores the scene as usual.

## Scripts

`character_add`, `character_move` and `character_info` (C `IgnisHost`, Rust `Context::character_add / character_move / character_info`) add a
controller (with a capsule collider) to an entity, set what it does, and read its position, velocity and ground contact. See
[SCRIPTING.md](SCRIPTING.md#characters).

## Limits

The character does not push dynamic bodies (they block it like static ones) and is not pushed by them or carried by moving platforms. Scattered
foliage has no colliders, so the character walks through trees. There is no crouching, swimming or change of speed on slopes. See [LIMITATIONS.md](LIMITATIONS.md).
