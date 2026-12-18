//! Open World starter: the game's script. Start here.
//!
//! What it does now:
//! * gives the `player` character (a CharacterController in scenes/main.json) a visible body: a capsule that follows it every frame;
//! * the project's input actions (config/settings.json, Edit > Project Settings > Input): weather.clear / fair / cloudy / overcast (1-4) change the
//!   weather over a few seconds, clock.back / clock.forward (Q / E) move the time of day by an hour.
//!
//! Walking, running, jumping and the camera are the engine's (WASD, Shift, Space, mouse); `ctx.character_move` drives a character from code
//! instead, `ctx.character_info` reads where it is. See docs/CHARACTER.md and docs/SCRIPTING.md.
use ignis_rs::{export_script, Context, Entity, Key, MaterialDesc, Primitive, Script, Transform, WEATHER_PRESETS};

/// An input action of the project went down this frame; a host without input actions falls back to a fixed key.
fn pressed(ctx: &Context, action: &str, fallback: Key) -> bool {
    match ctx.action(action) {
        Some(s) => s.pressed,
        None => ctx.input.pressed(fallback),
    }
}

struct OpenWorld {
    player: Option<Entity>,
    body: Option<Entity>,
}

impl OpenWorld {
    /// Puts the body capsule on the character: the primitive capsule is 1 m wide and 2 m tall, centred on its origin.
    fn place_body(&self, ctx: &mut Context) {
        let (Some(p), Some(b)) = (self.player, self.body) else { return };
        let Some(info) = ctx.character_info(p) else { return };
        let t = Transform {
            position: [info.position[0], info.position[1] + 0.9, info.position[2]],
            rotation: Transform::rotation_y(info.yaw),
            scale: [0.7, 0.9, 0.7],
        };
        let _ = ctx.world.add(b, ctx.core.transform, t);
    }
}

impl Script for OpenWorld {
    fn start(ctx: &mut Context) -> Self {
        let mut s = OpenWorld { player: ctx.find_entity("player"), body: None };
        match s.player {
            Some(_) => {
                let mesh = ctx.primitive(Primitive::Capsule);
                let material = ctx.create_material(&MaterialDesc { base_color: [0.85, 0.35, 0.15, 1.0], roughness: 0.6, ..Default::default() });
                s.body = ctx.spawn_mesh(Transform::IDENTITY, mesh, material).ok();
                s.place_body(ctx);
                ctx.log("openworld: WASD walk, Shift run, Space jump, 1-4 weather, Q / E clock");
            }
            None => ctx.log("openworld: the scene has no entity named \"player\""),
        }
        s
    }
    fn update(&mut self, ctx: &mut Context) {
        self.place_body(ctx);
        let keys = [Key::Num1, Key::Num2, Key::Num3, Key::Num4];
        for (i, k) in keys.iter().enumerate() {
            if pressed(ctx, &format!("weather.{}", WEATHER_PRESETS[i]), *k) && ctx.set_weather(WEATHER_PRESETS[i], Some(8.0)).is_ok() {
                ctx.log(&format!("openworld: the weather turns {}", WEATHER_PRESETS[i]));
            }
        }
        if let Some(s) = ctx.sky() {
            if pressed(ctx, "clock.forward", Key::E) { let _ = ctx.set_time_of_day((s.hours + 1.0) % 24.0); }
            if pressed(ctx, "clock.back", Key::Q) { let _ = ctx.set_time_of_day((s.hours + 23.0) % 24.0); }
        }
    }
}

export_script!(OpenWorld);
