//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --gltf samples/assets/valley.gltf --collide --script target/release/librain.so
//! `--collide` gives the glTF level a static triangle-mesh collider (or call `ctx.collide_gltf(true)` before `load_gltf`). Every few frames a
//! box, ball, capsule or hexagonal prism (a convex hull: a dynamic body of any convex shape) drops into the valley; Space throws a ball from the
//! camera, and F fires a fast "bullet" (a ball with continuous collision detection, which cannot tunnel through thin geometry) at 120 m/s.
//! A concave cup (a mesh split into convex hulls: a compound body) is dropped first, so later balls can land inside it, and an invisible trigger
//! volume above the valley floor logs every body that enters it.
use ignis_rs::{export_script, BodyDesc, BodyType, Context, Entity, Key, Light, MaterialDesc, Primitive, Script, Transform};

struct Rain {
    meshes: [u32; 4],
    mats: [u32; 4],
    prism_hull: u32,
    spawned: u32,
    seed: u32,
    bodies: Vec<Entity>,
    entered: u32,
}

/// Adds an axis-aligned box (centre, half extents) to a triangle soup.
fn add_box(v: &mut Vec<[f32; 3]>, idx: &mut Vec<u32>, c: [f32; 3], h: [f32; 3]) {
    let base = v.len() as u32;
    for i in 0..8u32 {
        v.push([c[0] + if i & 1 != 0 { h[0] } else { -h[0] }, c[1] + if i & 2 != 0 { h[1] } else { -h[1] }, c[2] + if i & 4 != 0 { h[2] } else { -h[2] }]);
    }
    for q in [[1u32, 3, 7, 5], [0, 4, 6, 2], [2, 6, 7, 3], [0, 1, 5, 4], [4, 5, 7, 6], [0, 2, 3, 1]] {
        for k in [0usize, 1, 2, 0, 2, 3] { idx.push(base + q[k]); }
    }
}

impl Rain {
    fn rnd(&mut self) -> f32 {
        self.seed = self.seed.wrapping_mul(1664525).wrapping_add(1013904223);
        (self.seed >> 8) as f32 / (1u32 << 24) as f32
    }
    fn drop_one(&mut self, ctx: &mut Context) {
        let kind = (self.spawned % 4) as usize;
        let (x, z) = ((self.rnd() - 0.5) * 8.0, (self.rnd() - 0.5) * 8.0);
        let mut t = Transform::from_position([x, 9.0 + self.rnd() * 2.0, z]);
        let a = self.rnd() * 6.28;
        t.rotation = [0.5 * a.sin(), 0.3, 0.5 * a.cos(), 0.8];
        let scale = [0.8, 0.9, 0.6, 0.8][kind];
        t.scale = [scale; 3];
        let e = ctx.spawn_mesh(t, self.meshes[kind], self.mats[kind]).unwrap();
        match kind {
            0 => ctx.add_body(e, &BodyDesc::cube(0.5).material(0.1, 0.6)).unwrap(),
            1 => ctx.add_body(e, &BodyDesc::sphere(0.5).material(0.4, 0.4)).unwrap(),
            2 => ctx.add_body(e, &BodyDesc::capsule(0.5, 0.5).material(0.2, 0.5)).unwrap(),
            _ => ctx.add_hull_body(e, self.prism_hull, BodyType::DYNAMIC, 1.0, 0.5, 0.15).unwrap(),
        }
        self.bodies.push(e);
        self.spawned += 1;
        if self.bodies.len() > 90 {
            let old = self.bodies.remove(0);
            let _ = ctx.world.despawn(old);
        }
    }
}

impl Script for Rain {
    fn start(ctx: &mut Context) -> Self {
        let meshes = [ctx.primitive(Primitive::Cube), ctx.primitive(Primitive::Sphere), ctx.primitive(Primitive::Capsule), ctx.primitive(Primitive::Prism)];
        // the unit prism primitive: six corners at circumradius 0.5, height 1 -> the hull of its twelve corner points
        let mut prism = Vec::new();
        for i in 0..6 {
            let a = std::f32::consts::TAU * i as f32 / 6.0;
            for y in [-0.5f32, 0.5] { prism.push([0.5 * a.cos(), y, -0.5 * a.sin()]); }
        }
        let prism_hull = ctx.add_hull(&prism).unwrap();
        let mats = [
            ctx.create_material(&MaterialDesc { base_color: [0.8, 0.55, 0.25, 1.0], roughness: 0.6, ..Default::default() }),
            ctx.create_material(&MaterialDesc { base_color: [0.85, 0.15, 0.12, 1.0], roughness: 0.3, ..Default::default() }),
            ctx.create_material(&MaterialDesc { base_color: [0.2, 0.45, 0.85, 1.0], roughness: 0.4, ..Default::default() }),
            ctx.create_material(&MaterialDesc { base_color: [0.3, 0.75, 0.4, 1.0], roughness: 0.35, ..Default::default() }),
        ];
        let mut sun = Transform::IDENTITY;
        sun.rotation = [-0.5, 0.35, 0.2, 0.77];
        ctx.spawn_light(sun, Light { kind: Light::DIRECTIONAL, color: [1.0, 0.96, 0.9], intensity: 3.0, range: 0.0, inner_cone: 0.0, outer_cone: 0.0, cast_shadows: 1 }).unwrap();
        ctx.render.shadows = 1;
        ctx.render.ssao = 1;
        ctx.render.bloom = 1;
        let mut cam = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform).unwrap();
        cam.position = [0.0, 12.0, 15.0];
        cam.rotation = [-0.3, 0.0, 0.0, 0.954];  // pitched down about 35 degrees
        let _ = ctx.world.add(ctx.camera, ctx.core.transform, cam);
        // a cup: floor and four walls, split into convex parts so that it can be a dynamic body
        let (mut cv, mut ci) = (Vec::new(), Vec::new());
        add_box(&mut cv, &mut ci, [0.0, 0.1, 0.0], [0.8, 0.1, 0.8]);
        add_box(&mut cv, &mut ci, [0.7, 0.6, 0.0], [0.1, 0.5, 0.8]);
        add_box(&mut cv, &mut ci, [-0.7, 0.6, 0.0], [0.1, 0.5, 0.8]);
        add_box(&mut cv, &mut ci, [0.0, 0.6, 0.7], [0.8, 0.5, 0.1]);
        add_box(&mut cv, &mut ci, [0.0, 0.6, -0.7], [0.8, 0.5, 0.1]);
        if let (Ok((compound, parts)), Some(mesh)) = (ctx.add_decomposition(&cv, &ci, 30, 10), ctx.create_mesh(&cv, &ci)) {
            let mut t = Transform::from_position([0.0, 6.0, 0.0]);
            t.scale = [1.4; 3];
            let e = ctx.spawn_mesh(t, mesh, mats[3]).unwrap();
            ctx.add_compound_body(e, compound, BodyType::DYNAMIC, 8.0, 0.6, 0.1).unwrap();
            ctx.log(&format!("cup: {} convex parts", parts));
        }
        // an invisible trigger volume above the valley floor
        if let Ok(zone) = ctx.world.spawn() {
            let mut zt = Transform::from_position([0.0, 3.0, 0.0]);
            zt.scale = [6.0, 4.0, 6.0];
            let _ = ctx.world.add(zone, ctx.core.transform, zt);
            let _ = ctx.add_body(zone, &BodyDesc::cube(0.5).fixed());
            let _ = ctx.set_trigger(zone, true);
        }
        ctx.log("rain started: Space throws a ball, F fires a bullet");
        Rain { meshes, mats, prism_hull, spawned: 0, seed: 4242, bodies: vec![], entered: 0 }
    }

    fn update(&mut self, ctx: &mut Context) {
        for ev in ctx.trigger_events() {
            if ev.enter {
                self.entered += 1;
                if self.entered % 10 == 1 { ctx.log(&format!("{} bodies have entered the zone", self.entered)); }
            }
        }
        if ctx.frame % 6 == 0 && self.spawned < 150 { self.drop_one(ctx); }
        if ctx.input.pressed(Key::Space) {
            let cam: Transform = ctx.world.get(ctx.camera, ctx.core.transform).unwrap();
            let [x, y, z, w] = cam.rotation;
            let fwd = [-2.0 * (x * z + w * y), -2.0 * (y * z - w * x), -(1.0 - 2.0 * (x * x + y * y))];
            let mut t = Transform::from_position([cam.position[0] + fwd[0], cam.position[1] + fwd[1], cam.position[2] + fwd[2]]);
            t.scale = [0.9; 3];
            let b = ctx.spawn_mesh(t, self.meshes[1], self.mats[1]).unwrap();
            ctx.add_body(b, &BodyDesc::sphere(0.5).mass(6.0)).unwrap();
            let _ = ctx.set_velocity(b, [fwd[0] * 14.0, fwd[1] * 14.0 + 2.0, fwd[2] * 14.0]);
            self.bodies.push(b);
        }
        if ctx.input.pressed(Key::F) {
            let cam: Transform = ctx.world.get(ctx.camera, ctx.core.transform).unwrap();
            let [x, y, z, w] = cam.rotation;
            let fwd = [-2.0 * (x * z + w * y), -2.0 * (y * z - w * x), -(1.0 - 2.0 * (x * x + y * y))];
            let mut t = Transform::from_position([cam.position[0] + fwd[0], cam.position[1] + fwd[1], cam.position[2] + fwd[2]]);
            t.scale = [0.3; 3];
            let b = ctx.spawn_mesh(t, self.meshes[1], self.mats[1]).unwrap();
            ctx.add_body(b, &BodyDesc::sphere(0.5).mass(2.0)).unwrap();
            let _ = ctx.set_ccd(b, true);
            let _ = ctx.set_velocity(b, [fwd[0] * 120.0, fwd[1] * 120.0, fwd[2] * 120.0]);
            self.bodies.push(b);
        }
    }
}

export_script!(Rain);
