# Physics (`engine/physics`)

A small rigid-body engine in `ignis_core` (no render or asset dependency): boxes and spheres, a sequential-impulse solver with warm starting and Coulomb friction, raycasts. It is data-oriented like the rest of the engine: two plain components and one system.

## Components (also scene-JSON schemas)

* `Collider { shape (0 box, 1 sphere), size[3], offset[3] }` — sizes are in the entity's local units and are multiplied by its `Transform.scale`. Box: **half** extents (the unit cube primitive is `{0.5,0.5,0.5}`); sphere: radius in `size[0]` (times the largest scale component). `offset` is the local shape centre (before scale) and also the centre of mass. A collider without a `RigidBody` is static.
* `RigidBody { type (0 static, 1 dynamic, 2 kinematic), mass, restitution, friction, linear_damping, angular_damping, linear_velocity[3], angular_velocity[3] }`. Pair material: friction = sqrt(a·b), restitution = max(a, b) (a bare static collider counts as friction 0.5, restitution 0). Dynamic bodies get box/sphere inertia from their mass and size. Kinematic bodies follow their velocities (or whatever you do to their `Transform`) and push dynamic bodies without being pushed.

The `Transform` is the single source of truth: `PhysicsWorld::update` reads it each time (so teleporting a body just works) and writes it back, together with the velocities, for dynamic and kinematic bodies. Bodies are treated as world-space roots; do not parent them.

```json
{"components": {"Transform": {"position": [0, 3, 0]},
                "Collider": {"shape": 0, "size": [0.5, 0.5, 0.5]},
                "RigidBody": {"type": 1, "mass": 1, "friction": 0.5, "restitution": 0.1}}}
```
(`samples/assets/physics_scene.json`; `ignis_run --scene` steps it, no script needed.)

## Using it

```cpp
PhysicsWorld physics;                 // settings: gravity, fixed_dt (1/120), max_steps (8), iterations (12)
physics.update(world, dt);            // accumulates real time, runs fixed steps (or step(world, dt) for exactly one)
physics.contacts();                   // touching pairs of the last update: entities, point, normal (a -> b), depth, impulse
physics.raycast(world, origin, dir, max_distance, &hit);   // closest collider: entity, distance, point, normal
apply_impulse(world, entity, impulse);
```

`ignis_run` steps one `PhysicsWorld` every frame (after the script's `update` and the animation systems, before transform propagation). Scripts reach it through the host table: `physics_add_body(entity, desc)`, `physics_set_gravity`, `physics_impulse`, `physics_set_velocity`, `physics_velocity`, `physics_raycast` (Rust: `ctx.add_body(e, &BodyDesc::cube(0.5))`, `ctx.apply_impulse`, `ctx.raycast`, ...; see `bindings/rust/examples/toss`).

## How it works

Per fixed step: integrate gravity and damping, sort-and-sweep broadphase on x, narrowphase (sphere–sphere, box–sphere, box–box by SAT with face clipping and a closest-points edge case; up to 4 contacts per pair, reduced by area), then 12 solver iterations of friction + non-penetration impulses with accumulated clamping, warm-started from the previous step's impulses (matched by contact position), Baumgarte position correction with slop, speculative contacts inside a 1 cm margin, restitution above 1 m/s of closing speed. Positions integrate last (quaternion for rotation).

## Limits

No sleeping, joints, continuous collision detection (fast thin bodies can tunnel), capsules/meshes/convex hulls, rolling resistance, collision filtering or triggers; no per-body scale changes other than through the `Transform` (collider geometry is rebuilt each update). Contacts are O(n log n) sweep plus pairs on x overlap, adequate for hundreds of bodies (the test drops 150 mixed bodies in under a second).
