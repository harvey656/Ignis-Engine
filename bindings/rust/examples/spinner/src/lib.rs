//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --script target/release/libspinner.so      (spinner.dll / libspinner.dylib elsewhere)
//! Set IGNIS_GLTF=path/to/model.gltf to also load a model and play its animations (e.g. samples/assets/wave_column.gltf).
//! Also set IGNIS_GRAPH=path/to/graph.json (e.g. samples/assets/wave_column.graph.json) to drive the model with an animation state
//! machine instead: Space toggles its `excited` parameter and the graph crossfades between idle and wave.
//! Edit this file while it runs, rebuild, and the running window reloads the plugin.
use ignis_rs::{export_script, Context, Entity, Key, Light, MaterialDesc, Primitive, Script, Transform};

const CUBES: usize = 8;

struct Spinner {
    cubes: Vec<Entity>,
    sphere: Entity,
    orbit: f32,
    graph: bool,
    excited: bool,
}

impl Script for Spinner {
    fn start(ctx: &mut Context) -> Self {
        let (cube, sphere_mesh, plane) = (ctx.primitive(Primitive::Cube), ctx.primitive(Primitive::Sphere), ctx.primitive(Primitive::Plane));
        let floor = ctx.create_material(&MaterialDesc { base_color: [0.6, 0.6, 0.62, 1.0], roughness: 0.9, ..Default::default() });
        let gold = ctx.create_material(&MaterialDesc { base_color: [1.0, 0.77, 0.34, 1.0], metallic: 1.0, roughness: 0.25, ..Default::default() });
        let paint = ctx.create_material(&MaterialDesc { base_color: [0.8, 0.12, 0.1, 1.0], roughness: 0.4, ..Default::default() });

        let mut t = Transform::from_position([0.0, -0.5, 0.0]);
        t.scale = [12.0, 1.0, 12.0];
        ctx.spawn_mesh(t, plane, floor).unwrap();
        let mut t = Transform::from_position([0.0, 0.8, 0.0]);
        t.scale = [1.2; 3];
        let sphere = ctx.spawn_mesh(t, sphere_mesh, gold).unwrap();
        let cubes = (0..CUBES)
            .map(|_| {
                let mut t = Transform::IDENTITY;
                t.scale = [0.5; 3];
                ctx.spawn_mesh(t, cube, paint).unwrap()
            })
            .collect();

        let mut sun = Transform::IDENTITY;
        sun.rotation = [-0.5, 0.35, 0.2, 0.77]; // roughly: down and a little sideways
        ctx.spawn_light(
            sun,
            Light { kind: Light::DIRECTIONAL, color: [1.0, 0.96, 0.9], intensity: 3.0, range: 0.0, inner_cone: 0.0, outer_cone: 0.0, cast_shadows: 1 },
        )
        .unwrap();
        ctx.render.shadows = 1;
        ctx.render.ssao = 1;
        ctx.render.bloom = 1;
        let mut graph = false;
        // optional: IGNIS_GLTF=model.gltf loads a model and loops all of its animation clips
        if let Ok(path) = std::env::var("IGNIS_GLTF") {
            match ctx.load_gltf(&path) {
                Ok(()) if std::env::var("IGNIS_GRAPH").is_ok() => {
                    let g = std::env::var("IGNIS_GRAPH").unwrap();
                    match ctx.graph_load(0, &g) {
                        Ok(()) => { graph = true; ctx.log(&format!("graph loaded, state '{}'", ctx.graph_state(0).unwrap_or_default())); }
                        Err(e) => ctx.log(&format!("cannot load graph {g}: {e:?}")),
                    }
                }
                Ok(()) => {
                    for i in 0..ctx.animation_count() {
                        ctx.log(&format!("playing '{}' ({:.1} s)", ctx.animation_name(i).unwrap_or_default(), ctx.animation_duration(i)));
                        let _ = ctx.play_animation(i, true, 1.0);
                    }
                }
                Err(e) => ctx.log(&format!("cannot load {path}: {e}")),
            }
        }
        ctx.log("spinner started: Up/Down change the orbit speed, R resets");
        Spinner { cubes, sphere, orbit: 1.0, graph, excited: false }
    }

    fn update(&mut self, ctx: &mut Context) {
        if ctx.input.down(Key::Up) { self.orbit += ctx.dt; }
        if ctx.input.down(Key::Down) { self.orbit -= ctx.dt; }
        if ctx.input.pressed(Key::R) { self.orbit = 1.0; }
        if self.graph && ctx.input.pressed(Key::Space) {
            self.excited = !self.excited;
            let _ = ctx.graph_set_bool(0, "excited", self.excited);
            ctx.log(&format!("excited = {} (state '{}')", self.excited, ctx.graph_state(0).unwrap_or_default()));
        }
        let t = ctx.time as f32;
        for (i, &c) in self.cubes.iter().enumerate() {
            let a = t * self.orbit + i as f32 * std::f32::consts::TAU / CUBES as f32;
            let tr = ctx.world.get_mut::<Transform>(c, ctx.core.transform).unwrap();
            tr.position = [a.cos() * 2.5, 0.0 + 0.3 * (t * 2.0 + i as f32).sin(), a.sin() * 2.5];
            tr.rotation = Transform::rotation_y(-a * 2.0);
        }
        ctx.world.get_mut::<Transform>(self.sphere, ctx.core.transform).unwrap().rotation = Transform::rotation_y(t * 0.5);
    }
}

export_script!(Spinner);
