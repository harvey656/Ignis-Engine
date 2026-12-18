//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --script target/release/libglow.so      (glow.dll / libglow.dylib elsewhere), from the repository root
//! Set IGNIS_MATERIAL=path/to/graph.igmat to use another graph (it should have the parameters Tint, Glow and Rough).
//!
//! One material graph (samples/assets/materials/glow.igmat: noise-tinted base colour, a fresnel rim that glows) and five materials that are
//! instances of it, each with its own Tint and Rough. Every frame the script pulses each sphere's Glow parameter: no shader is rebuilt.
//! Left / Right pick a sphere; Up / Down change its roughness.
use ignis_rs::{export_script, Context, Key, Light, MaterialDesc, Primitive, Script, Transform};

const TINTS: [[f32; 4]; 5] = [[1.0, 0.35, 0.1, 1.0], [0.2, 0.6, 1.0, 1.0], [0.4, 1.0, 0.3, 1.0], [1.0, 0.2, 0.7, 1.0], [0.9, 0.85, 0.3, 1.0]];

struct Glow {
    materials: Vec<u32>,
    time: f32,
    picked: usize,
}

impl Script for Glow {
    fn start(ctx: &mut Context) -> Self {
        let (sphere, plane) = (ctx.primitive(Primitive::Sphere), ctx.primitive(Primitive::Plane));
        let floor = ctx.create_material(&MaterialDesc { base_color: [0.3, 0.3, 0.32, 1.0], roughness: 0.9, ..Default::default() });
        let mut t = Transform::from_position([0.0, -0.5, 0.0]);
        t.scale = [14.0, 1.0, 14.0];
        ctx.spawn_mesh(t, plane, floor).unwrap();

        let path = std::env::var("IGNIS_MATERIAL").unwrap_or_else(|_| "samples/assets/materials/glow.igmat".into());
        let graph = ctx.material_graph_load(&path);
        if graph.is_none() {
            ctx.log(&format!("cannot load {path}: the spheres use plain materials"));
        }
        let mut materials = Vec::new();
        for (i, tint) in TINTS.iter().enumerate() {
            let m = ctx.create_material(&MaterialDesc { base_color: *tint, roughness: 0.5, ..Default::default() });
            if let Some(g) = graph {
                ctx.material_set_graph(m, Some(g)).unwrap();
                ctx.material_set_param(m, "Tint", *tint).unwrap();
                ctx.material_set_param(m, "Rough", [0.15 + 0.18 * i as f32, 0.0, 0.0, 0.0]).unwrap();
            }
            let mut t = Transform::from_position([(i as f32 - 2.0) * 2.2, 0.6, 0.0]);
            t.scale = [1.6; 3];
            ctx.spawn_mesh(t, sphere, m).unwrap();
            materials.push(m);
        }

        let mut sun = Transform::IDENTITY;
        sun.rotation = [-0.42, 0.3, 0.15, 0.84];
        ctx.spawn_light(
            sun,
            Light { kind: Light::DIRECTIONAL, color: [1.0, 0.95, 0.9], intensity: 2.0, range: 0.0, inner_cone: 0.0, outer_cone: 0.0, cast_shadows: 1 },
        )
        .unwrap();
        ctx.render.shadows = 1;
        ctx.render.bloom = 1;
        if let Some(m) = materials.first() {
            ctx.log(&format!("glow started: 5 instances of {path}; Tint of the first: {:?}", ctx.material_param(*m, "Tint")));
        }
        Glow { materials, time: 0.0, picked: 0 }
    }

    fn update(&mut self, ctx: &mut Context) {
        self.time += ctx.dt;
        let n = self.materials.len();
        if ctx.input.pressed(Key::Right) { self.picked = (self.picked + 1) % n; }
        if ctx.input.pressed(Key::Left) { self.picked = (self.picked + n - 1) % n; }
        let m = self.materials[self.picked];
        if let Some(r) = ctx.material_param(m, "Rough") {
            let step = if ctx.input.down(Key::Up) { ctx.dt } else if ctx.input.down(Key::Down) { -ctx.dt } else { 0.0 };
            if step != 0.0 {
                let _ = ctx.material_set_param(m, "Rough", [(r[0] + step).clamp(0.02, 1.0), 0.0, 0.0, 0.0]);
            }
        }
        for (i, &m) in self.materials.iter().enumerate() {
            let pulse = 1.0 + 2.5 * (0.5 + 0.5 * (self.time * 2.0 + i as f32 * 1.3).sin());
            let _ = ctx.material_set_param(m, "Glow", [pulse, 0.0, 0.0, 0.0]);
        }
    }
}

export_script!(Glow);
