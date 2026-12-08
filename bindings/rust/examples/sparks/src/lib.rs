//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --script target/release/libsparks.so      (run from the repository root: the effect path is relative)
//! A campfire (samples/assets/fx/campfire.vfx) circles the origin; every second it throws a burst of sparks, and after ten seconds it is stopped and
//! a new one starts. IGNIS_VFX=path/to/other.vfx plays a different effect.
use ignis_rs::{export_script, Context, Effect, Light, MaterialDesc, Primitive, Script, Transform};

struct Sparks {
    effect: Option<Effect>,
    path: String,
    age: f32,
    next_burst: f32,
}

fn translation(x: f32, y: f32, z: f32) -> [f32; 16] {
    [1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, x, y, z, 1.0]
}

impl Script for Sparks {
    fn start(ctx: &mut Context) -> Self {
        let plane = ctx.primitive(Primitive::Plane);
        let ground = ctx.create_material(&MaterialDesc { base_color: [0.35, 0.33, 0.3, 1.0], roughness: 0.95, ..Default::default() });
        let mut t = Transform::from_position([0.0, 0.0, 0.0]);
        t.scale = [12.0, 1.0, 12.0];
        ctx.spawn_mesh(t, plane, ground).unwrap();
        let mut sun = Transform::IDENTITY;
        sun.rotation = [-0.5, 0.35, 0.2, 0.77];
        ctx.spawn_light(sun, Light { kind: Light::DIRECTIONAL, color: [0.6, 0.65, 0.9], intensity: 0.8, range: 0.0, inner_cone: 0.0, outer_cone: 0.0, cast_shadows: 0 }).unwrap();
        ctx.render.bloom = 1;
        let path = std::env::var("IGNIS_VFX").unwrap_or_else(|_| "samples/assets/fx/campfire.vfx".to_string());
        let effect = ctx.spawn_effect(&path, Some(translation(0.0, 0.0, 0.0)), 7);
        if effect.is_none() {
            ctx.log(&format!("could not start {path}"));
        }
        Sparks { effect, path, age: 0.0, next_burst: 1.0 }
    }

    fn update(&mut self, ctx: &mut Context) {
        self.age += ctx.dt;
        let Some(e) = self.effect else { return };
        // the fire drifts around a small circle (its particles inherit the motion)
        let a = self.age * 0.6;
        let _ = ctx.move_effect(e, translation(a.cos() * 1.2, 0.0, a.sin() * 1.2));
        if self.age >= self.next_burst {
            self.next_burst += 1.0;
            let _ = ctx.burst_effect(e, Some("sparks"), 30);
        }
        if self.age >= 10.0 {
            let _ = ctx.stop_effect(e);
            if !ctx.effect_alive(e) {
                self.effect = ctx.spawn_effect(&self.path, None, 0);
                self.age = 0.0;
                self.next_burst = 1.0;
            }
        }
    }
}

export_script!(Sparks);
