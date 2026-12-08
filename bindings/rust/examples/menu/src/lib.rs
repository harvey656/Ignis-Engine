//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --scene samples/assets/ui_scene.json --script target/release/libmenu.so     (from the repository root: asset paths are relative)
//! Drives the UI of samples/assets/ui_scene.json from a script: counts clicks of the "play" button in the title, mirrors the "volume" slider into the world
//! panel's status label, hides / shows the player-name field with the "music" toggle, and prints the other events. Without input (headless) it moves the
//! slider and sets the title by itself so the result is visible.
use ignis_rs::{export_script, Context, Light, MaterialDesc, Primitive, Script, Transform, UiEventKind};

struct Menu {
    clicks: u32,
}

impl Script for Menu {
    fn start(ctx: &mut Context) -> Self {
        let cube = ctx.primitive(Primitive::Cube);
        let mat = ctx.create_material(&MaterialDesc { base_color: [0.8, 0.5, 0.2, 1.0], roughness: 0.6, ..Default::default() });
        ctx.spawn_mesh(Transform::from_position([0.0, 0.5, 0.0]), cube, mat).unwrap();
        let mut sun = Transform::IDENTITY;
        sun.rotation = [-0.5, 0.35, 0.2, 0.77];
        ctx.spawn_light(sun, Light { kind: Light::DIRECTIONAL, color: [1.0, 0.95, 0.9], intensity: 1.0, range: 0.0, inner_cone: 0.0, outer_cone: 0.0, cast_shadows: 0 }).unwrap();
        Menu { clicks: 0 }
    }

    fn update(&mut self, ctx: &mut Context) {
        // (`None` = the first canvas: the screen menu; the world panel's widgets live on another canvas entity, named through the events' `canvas`)
        for e in ctx.ui_events() {
            match (e.kind, e.node.as_str()) {
                (UiEventKind::Click, "play") => {
                    self.clicks += 1;
                    let _ = ctx.set_ui_text(Some(e.canvas), "title", &format!("Ignis x{}", self.clicks));
                }
                (UiEventKind::Click, "quit") => ctx.quit(),
                (UiEventKind::SliderChanged, "volume") => ctx.log(&format!("volume {:.2}", e.value)),
                (UiEventKind::Toggled, "music") => {
                    let _ = ctx.set_ui_visible(Some(e.canvas), "player", e.value == 0.0);
                }
                (UiEventKind::TextSubmitted, "player") => ctx.log(&format!("player: {}", e.text)),
                (UiEventKind::ListActivated, "levels") => ctx.log(&format!("start level {}", e.index)),
                _ => {}
            }
        }
        // scripted so a headless run shows it too
        if ctx.frame == 3 {
            let _ = ctx.set_ui_value(None, "volume", 0.9);
            let _ = ctx.set_ui_text(None, "title", "Scripted");
            let _ = ctx.set_ui_value(None, "levels", 2.0);
            if !ctx.ui_value(None, "volume").is_some_and(|v| (v - 0.9).abs() < 1e-4) || ctx.ui_text(None, "title").as_deref() != Some("Scripted") {
                ctx.log("ui: read-back mismatch");
            }
        }
    }
}

export_script!(Menu);
