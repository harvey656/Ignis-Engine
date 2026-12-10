//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --script target/release/libpicker.so
//! A row of named crates (`crate_0` ...) on the floor. Click one with the left mouse button (a crate is hit by the ray under the pointer) to kick it up and spin
//! it; the mouse wheel moves the camera in and out, and R puts them back. Headless runs have no pointer, so frames 30 and 60 click the centre of the view.
use ignis_rs::{export_script, BodyDesc, Button, Context, Entity, Key, MaterialDesc, Name, Primitive, Script, Transform};

struct Picker { crates: Vec<Entity>, picked: u32 }

impl Picker {
    fn build(&mut self, ctx: &mut Context) {
        for e in self.crates.drain(..) { let _ = ctx.world.despawn(e); }
        let cube = ctx.primitive(Primitive::Cube);
        let mat = ctx.create_material(&MaterialDesc { base_color: [0.8, 0.45, 0.2, 1.0], ..Default::default() });
        for i in 0..5 {
            let e = ctx.spawn_mesh(Transform::from_position([i as f32 * 1.6 - 3.2, 0.5, 0.0]), cube, mat).unwrap();
            let _ = ctx.world.add(e, ctx.core.name, Name::new(&format!("crate_{i}")));
            ctx.add_body(e, &BodyDesc::cube(0.5).material(0.1, 0.6)).unwrap();
            self.crates.push(e);
        }
    }
    fn kick(&mut self, ctx: &mut Context, origin: [f32; 3], dir: [f32; 3]) {
        let Some(hit) = ctx.raycast(origin, dir, 100.0) else { return };
        let Some(name) = ctx.entity_name(hit.entity) else { return };
        if !name.starts_with("crate_") { return; }
        let _ = ctx.apply_impulse(hit.entity, [0.0, 6.0, 0.0]);
        let _ = ctx.set_angular_velocity(hit.entity, [3.0, 5.0, 1.0]);
        // a shockwave: everything with a collider within 2.5 m of the hit point is pushed away from it
        for other in ctx.overlap_sphere(hit.point, 2.5, u32::MAX, 32) {
            if other == hit.entity { continue; }
            if let Some(t) = ctx.world.get::<Transform>(other, ctx.core.transform) {
                let mut d = [t.position[0] - hit.point[0], 0.5, t.position[2] - hit.point[2]];
                let l = (d[0] * d[0] + d[2] * d[2]).sqrt().max(0.1);
                d[0] /= l; d[2] /= l;
                let _ = ctx.apply_impulse(other, [d[0] * 2.0, 1.0, d[2] * 2.0]);
            }
        }
        self.picked += 1;
        ctx.log(&format!("kicked {name} ({} of {} crates found by name)", self.picked, ctx.find_entities("crate_", 16).len()));
    }
}

impl Script for Picker {
    fn start(ctx: &mut Context) -> Self {
        let mut p = Picker { crates: Vec::new(), picked: 0 };
        let floor = ctx.primitive(Primitive::Cube);
        let mat = ctx.create_material(&MaterialDesc { base_color: [0.35, 0.4, 0.45, 1.0], ..Default::default() });
        let mut t = Transform::from_position([0.0, -0.5, 0.0]);
        t.scale = [30.0, 1.0, 30.0];
        let f = ctx.spawn_mesh(t, floor, mat).unwrap();
        ctx.add_body(f, &BodyDesc::cube(0.5).fixed()).unwrap();
        p.build(ctx);
        p
    }
    fn update(&mut self, ctx: &mut Context) {
        if ctx.input.pressed(Key::R) { self.build(ctx); }
        let p = ctx.pointer;
        if p.pressed(Button::Left) {
            if let Some((o, d)) = ctx.pointer_ray() { self.kick(ctx, o, d); }
        }
        if p.wheel != 0.0 {
            if let Some(mut t) = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform) {
                t.position[2] -= p.wheel * 0.5;
                let _ = ctx.world.add(ctx.camera, ctx.core.transform, t);
            }
        }
        if (ctx.frame == 30 || ctx.frame == 60) && p.viewport_w > 0 {   // headless: click the middle of the view
            if let Some((o, d)) = ctx.screen_ray(ctx.camera, p.viewport_w as f32 * 0.5, p.viewport_h as f32 * 0.5, (p.viewport_w, p.viewport_h)) { self.kick(ctx, o, d); }
        }
    }
}

export_script!(Picker);
