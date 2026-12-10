//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --scene samples/assets/game_scene.json --script bindings/rust/examples/beacons/target/release/libbeacons.so     (from the repository root)
//!
//! Beacon Hunt: a small game that touches most of the engine. You walk a procedural valley (terrain heights and slopes from the host, water you cannot
//! wade into, wind-swept scatter) and collect the glowing beacons before the clock runs out.
//!   WASD walk (Shift runs), arrow keys or the mouse with the right button held look around, E sends a pulse that shoves nearby crates (physics overlap query),
//!   R restarts. A scarecrow on the hill turns its head to follow you (look-at IK). The HUD is a UI canvas (samples/assets/ui/game_hud.ui), pickups play a sound
//!   and a burst of sparks, a flash of exposure and, as time runs low, the post-processing vignette closes in and the colours drain.
//! With no keys pressed for a moment (and always in a headless run) an autopilot plays for you, so `--headless` runs finish the level.
use ignis_rs::{export_script, BodyDesc, Context, Effect, Entity, IkHandle, Key, MaterialDesc, Primitive, Script, Transform};

const BEACONS: usize = 6;
const CRATES: usize = 6;
const TIME_LIMIT: f32 = 90.0;
const WATER_Y: f32 = 12.0;
const EYE: f32 = 1.7;

struct Rng(u32);
impl Rng {
    fn next(&mut self) -> f32 { self.0 = self.0.wrapping_mul(1664525).wrapping_add(1013904223); ((self.0 >> 8) & 0xffff) as f32 / 65535.0 }
}

struct Beacon { entity: Entity, pos: [f32; 3], taken: bool, flame: Option<Effect> }

struct Game {
    ready: bool,
    beacons: Vec<Beacon>,
    crates: Vec<Entity>,
    head: Option<Entity>,
    head_ik: Option<IkHandle>,
    sparks: Option<Effect>,
    pos: [f32; 3],
    yaw: f32,
    pitch: f32,
    taken: usize,
    time_left: f32,
    elapsed: f32,
    flash: f32,
    idle_frames: u32,
    over: bool,
}

fn quat_yaw_pitch(yaw: f32, pitch: f32) -> [f32; 4] {
    let (sy, cy) = (yaw * 0.5).sin_cos();
    let (sp, cp) = (pitch * 0.5).sin_cos();
    // q = qy * qx
    [cy * sp, sy * cp, -sy * sp, cy * cp]
}
fn translation(p: [f32; 3]) -> [f32; 16] { let mut m = [0.0; 16]; m[0] = 1.0; m[5] = 1.0; m[10] = 1.0; m[15] = 1.0; m[12] = p[0]; m[13] = p[1]; m[14] = p[2]; m }
fn ground(ctx: &Context, x: f32, z: f32) -> Option<f32> { ctx.terrain_height(x, z).map(|(y, _)| y) }

impl Game {
    fn dry_spot(ctx: &Context, rng: &mut Rng, centre: [f32; 2], r_min: f32, r_max: f32) -> Option<[f32; 3]> {
        for _ in 0..200 {
            let a = rng.next() * std::f32::consts::TAU;
            let r = r_min + rng.next() * (r_max - r_min);
            let (x, z) = (centre[0] + a.cos() * r, centre[1] + a.sin() * r);
            if let Some((y, n)) = ctx.terrain_height(x, z) {
                if y > WATER_Y + 1.5 && n[1] > 0.85 { return Some([x, y, z]); }
            }
        }
        None
    }

    /// Builds the level once the terrain answers height queries.
    fn setup(&mut self, ctx: &mut Context) -> bool {
        let mut rng = Rng(12345);
        // the player starts on dry ground near the middle of the valley
        let mut start = None;
        'search: for r in [0.0f32, 20.0, 40.0, 70.0, 100.0] {
            for k in 0..16 {
                let a = k as f32 * 0.7;
                let (x, z) = (160.0 + a.cos() * r, 160.0 + a.sin() * r);
                if let Some((y, n)) = ctx.terrain_height(x, z) {
                    if y > WATER_Y + 1.5 && n[1] > 0.9 { start = Some([x, y, z]); break 'search; }
                }
            }
        }
        let Some(start) = start else { return false };
        self.pos = [start[0], start[1] + EYE, start[2]];

        let sphere = ctx.primitive(Primitive::Sphere);
        let cube = ctx.primitive(Primitive::Cube);
        let glow = ctx.create_material(&MaterialDesc { base_color: [1.0, 0.7, 0.2, 1.0], roughness: 0.3, emissive: [6.0, 3.2, 0.6], ..Default::default() });
        for _ in 0..BEACONS {
            let Some(p) = Self::dry_spot(ctx, &mut rng, [start[0], start[2]], 12.0, 42.0) else { continue };
            let mut t = Transform::from_position([p[0], p[1] + 1.4, p[2]]);
            t.scale = [0.7; 3];
            let Ok(e) = ctx.spawn_mesh(t, sphere, glow) else { continue };
            let flame = ctx.spawn_effect("samples/assets/fx/campfire.vfx", Some(translation(p)), 3);
            self.beacons.push(Beacon { entity: e, pos: t.position, taken: false, flame });
        }
        if self.beacons.is_empty() { return false; }

        // crates to shove around with the pulse
        let wood = ctx.create_material(&MaterialDesc { base_color: [0.55, 0.38, 0.2, 1.0], roughness: 0.8, ..Default::default() });
        for _ in 0..CRATES {
            let Some(p) = Self::dry_spot(ctx, &mut rng, [start[0], start[2]], 6.0, 25.0) else { continue };
            let mut t = Transform::from_position([p[0], p[1] + 1.0, p[2]]);
            t.scale = [0.8; 3];
            if let Ok(e) = ctx.spawn_mesh(t, cube, wood) {
                let _ = ctx.add_body(e, &BodyDesc::cube(0.5).material(0.1, 0.7));
                self.crates.push(e);
            }
        }

        // a scarecrow whose head follows the player (look-at IK: it turns its -Z axis toward the target, at most 100 degrees)
        if let Some(p) = Self::dry_spot(ctx, &mut rng, [start[0], start[2]], 10.0, 30.0) {
            let post = ctx.create_material(&MaterialDesc { base_color: [0.4, 0.3, 0.2, 1.0], roughness: 0.9, ..Default::default() });
            let mut body = Transform::from_position([p[0], p[1] + 1.0, p[2]]);
            body.scale = [0.25, 2.0, 0.25];
            let _ = ctx.spawn_mesh(body, cube, post);
            let mut head = Transform::from_position([p[0], p[1] + 2.3, p[2]]);
            head.scale = [0.45, 0.45, 0.8];
            if let Ok(h) = ctx.spawn_mesh(head, cube, glow) {
                self.head_ik = ctx.ik_look_at(h, self.pos, None, 1.0, 1.75);
                self.head = Some(h);
            }
        }

        self.sparks = ctx.spawn_effect("samples/assets/fx/leaves.vfx", Some(translation(self.pos)), 9);
        self.time_left = TIME_LIMIT;
        self.ready = true;
        ctx.log(&format!("level ready: {} beacons, {} crates", self.beacons.len(), self.crates.len()));
        true
    }

    fn restart(&mut self, ctx: &mut Context) {
        for b in &mut self.beacons {
            b.taken = false;
            if let Some(mut t) = ctx.world.get::<Transform>(b.entity, ctx.core.transform) { t.scale = [0.7; 3]; let _ = ctx.world.add(b.entity, ctx.core.transform, t); }
            if b.flame.is_none() { b.flame = ctx.spawn_effect("samples/assets/fx/campfire.vfx", Some(translation([b.pos[0], b.pos[1] - 1.4, b.pos[2]])), 3); }
        }
        self.taken = 0;
        self.time_left = TIME_LIMIT;
        self.elapsed = 0.0;
        self.over = false;
        let _ = ctx.set_ui_text(None, "msg", "Find them all!");
    }

    fn collect(&mut self, ctx: &mut Context, i: usize) {
        let pos = self.beacons[i].pos;
        self.beacons[i].taken = true;
        self.taken += 1;
        if let Some(mut t) = ctx.world.get::<Transform>(self.beacons[i].entity, ctx.core.transform) { t.scale = [0.0; 3]; let _ = ctx.world.add(self.beacons[i].entity, ctx.core.transform, t); }
        if let Some(f) = self.beacons[i].flame.take() { let _ = ctx.stop_effect(f); }
        if let Some(s) = self.sparks {
            let _ = ctx.move_effect(s, translation(pos));
            let _ = ctx.burst_effect(s, None, 40);
        }
        let _ = ctx.play_sound("samples/assets/audio/impact.sound", Some(pos), 1.0, 1.0 + 0.1 * self.taken as f32);
        self.flash = 1.0;
        ctx.log(&format!("beacon {} collected ({}/{})", i, self.taken, self.beacons.len()));
        let _ = ctx.set_ui_text(None, "score", &format!("Beacons {} / {}", self.taken, self.beacons.len()));
        let _ = ctx.set_ui_value(None, "progress", self.taken as f32 / self.beacons.len() as f32);
        if self.taken == self.beacons.len() {
            self.over = true;
            let _ = ctx.set_ui_text(None, "msg", &format!("All beacons found in {:.1} s! Press R to play again", self.elapsed));
            ctx.log(&format!("all beacons collected in {:.1} s", self.elapsed));
        }
    }

    /// The autopilot: walk toward the nearest beacon that is left.
    fn autopilot(&mut self, dt: f32) -> Option<f32> {
        let (mut best, mut bd) = (None, f32::MAX);
        for b in self.beacons.iter().filter(|b| !b.taken) {
            let d = (b.pos[0] - self.pos[0]).powi(2) + (b.pos[2] - self.pos[2]).powi(2);
            if d < bd { bd = d; best = Some(b.pos); }
        }
        let target = best?;
        let want = (-(target[0] - self.pos[0])).atan2(-(target[2] - self.pos[2]));   // yaw whose -Z points at the target
        let mut diff = want - self.yaw;
        while diff > std::f32::consts::PI { diff -= std::f32::consts::TAU; }
        while diff < -std::f32::consts::PI { diff += std::f32::consts::TAU; }
        self.yaw += diff.clamp(-6.0 * dt, 6.0 * dt);
        Some(if diff.abs() < 0.6 { 1.0 } else { 0.0 })
    }
}

impl Script for Game {
    fn start(_ctx: &mut Context) -> Self {
        Game { ready: false, beacons: Vec::new(), crates: Vec::new(), head: None, head_ik: None, sparks: None, pos: [0.0; 3], yaw: 0.0, pitch: -0.05,
               taken: 0, time_left: TIME_LIMIT, elapsed: 0.0, flash: 0.0, idle_frames: 0, over: false }
    }

    fn update(&mut self, ctx: &mut Context) {
        if !self.ready {
            if !self.setup(ctx) { return; }   // the terrain is built on the first frames
            let _ = ctx.set_ui_text(None, "score", &format!("Beacons 0 / {}", self.beacons.len()));
        }
        let dt = ctx.dt.min(0.05);
        let input = ctx.input;
        if input.pressed(Key::R) { self.restart(ctx); }

        // ---- steering ----
        let keys = [Key::W, Key::A, Key::S, Key::D, Key::Up, Key::Down, Key::Left, Key::Right, Key::Q, Key::E].iter().any(|&k| input.down(k));
        self.idle_frames = if keys { 0 } else { self.idle_frames + 1 };
        let auto = self.idle_frames > 20 && !self.over;
        let (mut fwd, mut side) = (0.0f32, 0.0f32);
        if auto {
            fwd = self.autopilot(dt).unwrap_or(0.0);
        } else {
            if input.down(Key::W) || input.down(Key::Up) { fwd += 1.0; }
            if input.down(Key::S) || input.down(Key::Down) { fwd -= 1.0; }
            if input.down(Key::D) { side += 1.0; }
            if input.down(Key::A) { side -= 1.0; }
            if input.down(Key::Left) { self.yaw += 1.8 * dt; }
            if input.down(Key::Right) { self.yaw -= 1.8 * dt; }
            self.yaw -= input.mouse_dx * 0.003;
            self.pitch = (self.pitch - input.mouse_dy * 0.003).clamp(-1.2, 1.2);
        }
        let speed = if auto { 36.0 } else if input.down(Key::Shift) { 16.0 } else { 8.0 };
        let (sy, cy) = self.yaw.sin_cos();
        let step = [(-sy * fwd + cy * side) * speed * dt, (-cy * fwd - sy * side) * speed * dt];
        let (nx, nz) = (self.pos[0] + step[0], self.pos[2] + step[1]);
        // stay on dry land: water and the map edge block the way (slide along either axis)
        let dry = |c: &Context, x: f32, z: f32| ground(c, x, z).is_some_and(|y| y > WATER_Y + 0.4);
        if dry(ctx, nx, nz) { self.pos[0] = nx; self.pos[2] = nz; }
        else if dry(ctx, nx, self.pos[2]) { self.pos[0] = nx; }
        else if dry(ctx, self.pos[0], nz) { self.pos[2] = nz; }
        if let Some(y) = ground(ctx, self.pos[0], self.pos[2]) { self.pos[1] += (y + EYE - self.pos[1]) * (1.0 - (-12.0 * dt).exp()); }
        if let Some(mut t) = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform) {
            t.position = self.pos;
            t.rotation = quat_yaw_pitch(self.yaw, if auto { -0.05 } else { self.pitch });
            let _ = ctx.world.add(ctx.camera, ctx.core.transform, t);
        }

        // ---- the pulse: a sphere overlap query shoves the crates (and anything with a collider) away ----
        if input.pressed(Key::E) || (auto && ctx.frame % 90 == 45) {
            let c = [self.pos[0], self.pos[1] - 0.5, self.pos[2]];
            for e in ctx.overlap_sphere(c, 9.0, u32::MAX, 32) {
                if let Some(t) = ctx.world.get::<Transform>(e, ctx.core.transform) {
                    let (dx, dz) = (t.position[0] - c[0], t.position[2] - c[2]);
                    let l = (dx * dx + dz * dz).sqrt().max(0.5);
                    let _ = ctx.apply_impulse(e, [dx / l * 4.0, 5.0, dz / l * 4.0]);
                }
            }
            let _ = ctx.play_sound("samples/assets/audio/impact.sound", Some(self.pos), 0.6, 0.6);
        }

        // ---- pickups, the clock ----
        if !self.over {
            self.elapsed += dt;
            self.time_left -= dt;
            for i in 0..self.beacons.len() {
                let b = &self.beacons[i];
                if b.taken { continue; }
                let d = [b.pos[0] - self.pos[0], b.pos[1] - self.pos[1], b.pos[2] - self.pos[2]];
                if d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 2.6 * 2.6 { self.collect(ctx, i); }
            }
            if self.time_left <= 0.0 && !self.over {
                self.over = true;
                let _ = ctx.set_ui_text(None, "msg", "Time's up! Press R to try again");
                ctx.log(&format!("time is up with {}/{} beacons", self.taken, self.beacons.len()));
            }
            let _ = ctx.set_ui_text(None, "timer", &format!("Time {:.0}", self.time_left.max(0.0)));
        }

        // ---- the scarecrow watches you ----
        if let Some(h) = self.head_ik { ctx.ik_set_target(h, [self.pos[0], self.pos[1], self.pos[2]], None, None); }

        // ---- post-processing: a flash on pickups; the world drains of colour and darkens at the edges as the clock runs out ----
        self.flash = (self.flash - dt * 2.5).max(0.0);
        let urgency = if self.over { 0.0 } else { (1.0 - self.time_left / 25.0).clamp(0.0, 1.0) };
        ctx.post.exposure = 1.0 + 0.7 * self.flash;
        ctx.post.vignette = 0.25 + 0.5 * urgency;
        ctx.post.saturation = 1.1 - 0.7 * urgency;
    }
}

export_script!(Game);
