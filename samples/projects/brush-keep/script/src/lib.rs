//! Brush Keep: a keep carved out of one solid block with brushes (scenes/main.json, written by tools/make_brush_keep.py). The camera tours the
//! rooms on its own; the script paints the floors (one face of a brush each), reads the BSP tree the engine builds from them and asks it what can see what:
//! * a gate brush made here (`brush_spawn`) shuts the corridor to the west chamber; it opens (the brush is destroyed) when the camera comes
//!   near and shuts again behind it, and the log says whether the hall can see the west chamber each time;
//! * three watchers (`Watcher *` in the scene) glow while the potentially visible sets say they could see the camera;
//! * every room the camera walks into is logged with the BSP leaf it stands in and how many leaves that leaf can see.
//!
//! Keys are the project's input actions (config/settings.json, Edit > Project Settings > Input): gate.lock (G) keeps the gate shut,
//! tour.pause (Space) stops / restarts the tour. Each change is written to the log ("brushkeep: ...").
use ignis_rs::{export_script, BrushShape, Context, Entity, Key, MaterialDesc, MeshRenderer, Primitive, Script, Transform};

/// The tour: corners the camera walks through, round and round.
const TOUR: [[f32; 3]; 14] = [
    [6.0, 2.6, -6.0], [-6.0, 2.3, -1.5], [-12.0, 1.9, 0.0], [-25.0, 2.0, 0.0], [-21.0, 2.2, -4.5], [-19.0, 2.0, 0.0], [-12.0, 1.9, 0.0],
    [0.0, 2.3, -3.0], [9.0, 2.0, 0.0], [14.0, 1.9, 0.0], [25.0, 2.2, 0.0], [20.0, 2.6, -5.5], [19.0, 2.2, 0.0], [10.5, 2.0, 0.0],
];
const SPEED: f32 = 4.0;   // metres a second
/// The gate across the west corridor (x -18..-10, y 0..4, z -2..2), a little bigger than its opening so that it seals it.
const GATE_MIN: [f32; 3] = [-14.5, -0.5, -2.5];
const GATE_MAX: [f32; 3] = [-13.5, 4.5, 2.5];
const GATE_RANGE: f32 = 7.0;   // the gate opens while the camera is this close (on the floor plan)
/// Points in the middle of the rooms, for the "who sees whom" lines of the log.
const HALL: [f32; 3] = [0.0, 3.0, -2.0];
const WEST: [f32; 3] = [-24.0, 3.0, 0.0];
/// The rooms by floor plan (x0, x1, z0, z1), for naming where the camera is.
const ROOMS: [(&str, [f32; 4]); 5] = [
    ("the hall", [-10.0, 10.0, -8.0, 8.0]), ("the west corridor", [-18.0, -10.0, -2.0, 2.0]), ("the west chamber", [-30.0, -18.0, -7.0, 7.0]),
    ("the east corridor", [10.0, 18.0, -2.0, 2.0]), ("the crypt", [18.0, 30.0, -7.0, 7.0]),
];

struct Watcher { name: String, pos: [f32; 3], vis: Entity, sees: bool }

struct Keep {
    gate: Option<Entity>,
    gate_material: u32,
    locked: bool,
    paused: bool,
    leg: usize,     // walking from TOUR[leg] to TOUR[leg + 1]
    along: f32,     // metres along that leg
    yaw: f32,
    room: Option<usize>,
    watchers: Vec<Watcher>,
    lit: u32, dim: u32,
}

fn yes(b: bool) -> &'static str { if b { "yes" } else { "no" } }
fn sub(a: [f32; 3], b: [f32; 3]) -> [f32; 3] { [a[0] - b[0], a[1] - b[1], a[2] - b[2]] }
fn len(v: [f32; 3]) -> f32 { (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt() }
fn lerp(a: [f32; 3], b: [f32; 3], t: f32) -> [f32; 3] { [a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t] }
/// Turned `yaw` about +Y (0 looks down -Z), then tipped `pitch` about X.
fn look(yaw: f32, pitch: f32) -> [f32; 4] {
    let (sy, cy, sx, cx) = ((yaw * 0.5).sin(), (yaw * 0.5).cos(), (pitch * 0.5).sin(), (pitch * 0.5).cos());
    [cy * sx, sy * cx, -sy * sx, cy * cx]
}
fn heading(d: [f32; 3]) -> f32 { (-d[0]).atan2(-d[2]) }
fn wrap(a: f32) -> f32 { let t = std::f32::consts::TAU; (a + std::f32::consts::PI).rem_euclid(t) - std::f32::consts::PI }
fn pressed_named(ctx: &Context, action: &str, key: &str) -> bool { ctx.action(action).or_else(|| ctx.key(key)).is_some_and(|s| s.pressed) }

impl Keep {
    fn camera_pos(&self) -> [f32; 3] { lerp(TOUR[self.leg], TOUR[(self.leg + 1) % TOUR.len()], self.along / self.leg_len()) }
    fn leg_len(&self) -> f32 { len(sub(TOUR[(self.leg + 1) % TOUR.len()], TOUR[self.leg])).max(1e-3) }

    fn shut_gate(&mut self, ctx: &mut Context) {
        if self.gate.is_some() { return; }
        let made = ctx.brush_spawn(BrushShape::Box, GATE_MIN, GATE_MAX, false);
        let Some(&g) = made.first() else { ctx.log("brushkeep: this host cannot make brushes"); return };
        let _ = ctx.brush_set_material(g, None, Some(self.gate_material));
        self.gate = Some(g);
    }
    fn open_gate(&mut self, ctx: &mut Context) {
        if let Some(g) = self.gate.take() { let _ = ctx.world.despawn(g); }
    }
    fn set_gate(&mut self, ctx: &mut Context, shut: bool, why: &str) {
        if shut == self.gate.is_some() { return; }
        if shut { self.shut_gate(ctx) } else { self.open_gate(ctx) }
        ctx.log(&format!("brushkeep: the west gate {} ({why}): the hall sees the west chamber: {}", if shut { "shuts" } else { "opens" },
                         yes(ctx.bsp_can_see(HALL, WEST))));
    }

    fn watch(&mut self, ctx: &mut Context, cam: [f32; 3]) {
        let mut changed = false;
        for w in &mut self.watchers {
            let sees = ctx.bsp_can_see(w.pos, cam);
            if sees != w.sees {
                w.sees = sees;
                changed = true;
                let mesh = ctx.world.get::<MeshRenderer>(w.vis, ctx.core.mesh_renderer).map(|m| m.mesh).unwrap_or(0);
                let _ = ctx.world.add(w.vis, ctx.core.mesh_renderer, MeshRenderer { mesh, material: if sees { self.lit } else { self.dim } });
            }
        }
        if changed {
            let who: Vec<&str> = self.watchers.iter().filter(|w| w.sees).map(|w| w.name.as_str()).collect();
            ctx.log(&format!("brushkeep: watchers that could see the camera: {}", if who.is_empty() { "none".to_string() } else { who.join(", ") }));
        }
    }

    fn walk(&mut self, ctx: &mut Context) {
        if !self.paused {
            self.along += SPEED * ctx.dt;
            while self.along >= self.leg_len() {
                self.along -= self.leg_len();
                self.leg = (self.leg + 1) % TOUR.len();
                if self.leg == 0 { ctx.log("brushkeep: the tour starts again"); }
            }
        }
        let pos = self.camera_pos();
        // look a little ahead along the path
        let ahead = lerp(TOUR[(self.leg + 1) % TOUR.len()], TOUR[(self.leg + 2) % TOUR.len()], (self.along / self.leg_len() - 0.6).max(0.0));
        let d = sub(ahead, pos);
        if len(d) > 0.1 { self.yaw += wrap(heading(d) - self.yaw) * (ctx.dt * 2.5).min(1.0); }
        if let Some(mut t) = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform) {
            t.position = pos;
            t.rotation = look(self.yaw, -0.08);
            let _ = ctx.world.add(ctx.camera, ctx.core.transform, t);
        }
    }

    fn rooms(&mut self, ctx: &mut Context, cam: [f32; 3]) {
        let room = ROOMS.iter().position(|(_, r)| cam[0] >= r[0] && cam[0] <= r[1] && cam[2] >= r[2] && cam[2] <= r[3]);
        if room == self.room || room.is_none() { return; }
        self.room = room;
        let name = ROOMS[room.unwrap_or(0)].0;
        match ctx.bsp_locate(cam) {
            Some(p) => ctx.log(&format!("brushkeep: the camera walks into {name} (leaf {}, which sees {} leaves)", p.leaf, p.visible_leaves)),
            None => ctx.log(&format!("brushkeep: the camera walks into {name}")),
        }
    }
}

impl Script for Keep {
    fn start(ctx: &mut Context) -> Self {
        // paint the floors: a box brush's faces are +x, -x, +y, -y, +z, -z, and a subtractive brush's faces are the walls, floor and ceiling it
        // carves, so a room's floor is face 3 (-y) of its brush and the gallery's walkway face 2 (+y) of its own
        let paint = [("Hall", 3, [0.42, 0.33, 0.25, 1.0]), ("West chamber", 3, [0.30, 0.36, 0.42, 1.0]), ("Crypt", 3, [0.25, 0.36, 0.28, 1.0]),
                     ("Gallery", 2, [0.45, 0.30, 0.20, 1.0])];
        let mut painted = 0;
        for (name, face, colour) in paint {
            let Some(e) = ctx.find_entity(name) else { continue };
            let m = ctx.create_material(&MaterialDesc { base_color: colour, roughness: 0.7, ..Default::default() });
            if ctx.brush_set_material(e, Some(face), Some(m)).is_ok() { painted += 1; }
        }
        let gate_material = ctx.create_material(&MaterialDesc { base_color: [0.35, 0.22, 0.12, 1.0], metallic: 0.2, roughness: 0.6, ..Default::default() });
        let lit = ctx.create_material(&MaterialDesc { base_color: [1.0, 0.3, 0.2, 1.0], emissive: [6.0, 1.2, 0.6], ..Default::default() });
        let dim = ctx.create_material(&MaterialDesc { base_color: [0.2, 0.25, 0.3, 1.0], emissive: [0.2, 0.3, 0.5], ..Default::default() });
        let sphere = ctx.primitive(Primitive::Sphere);
        let mut watchers = Vec::new();
        for e in ctx.find_entities("Watcher ", 8) {
            let (Some(name), Some(t)) = (ctx.entity_name(e), ctx.world.get::<Transform>(e, ctx.core.transform)) else { continue };
            let mut vt = Transform::from_position(t.position);
            vt.scale = [0.35; 3];
            let Ok(vis) = ctx.spawn_mesh(vt, sphere, dim) else { continue };
            watchers.push(Watcher { name: name.trim_start_matches("Watcher ").to_string(), pos: t.position, vis, sees: false });
        }
        match ctx.bsp_info() {
            Some(b) => ctx.log(&format!("brushkeep: {painted} floors painted; BSP: {} leaves ({} empty), {} portals, {} areas ({} leaked), each empty leaf sees {:.1} on average, built in {:.1} ms",
                                        b.leaves, b.empty_leaves, b.portals, b.areas, b.leaked_areas, b.average_visible, b.build_ms)),
            None => ctx.log("brushkeep: no BSP tree (this scene has no brushes, or the host predates the brush calls)"),
        }
        let mut k = Keep { gate: None, gate_material, locked: false, paused: false, leg: 0, along: 0.0, yaw: heading(sub(TOUR[1], TOUR[0])), room: None,
                           watchers, lit, dim };
        let before = ctx.bsp_can_see(HALL, WEST);
        k.shut_gate(ctx);
        ctx.log(&format!("brushkeep: the hall sees the west chamber: {}; with the gate shut: {}", yes(before), yes(ctx.bsp_can_see(HALL, WEST))));
        k.walk(ctx);
        k
    }

    fn update(&mut self, ctx: &mut Context) {
        if pressed_named(ctx, "gate.lock", "G") {
            self.locked = !self.locked;
            ctx.log(&format!("brushkeep: the gate is {}", if self.locked { "locked" } else { "unlocked" }));
        }
        if ctx.action("tour.pause").map_or(ctx.input.pressed(Key::Space), |s| s.pressed) {
            self.paused = !self.paused;
            ctx.log(&format!("brushkeep: the tour {}", if self.paused { "stops" } else { "goes on" }));
        }
        self.walk(ctx);
        let cam = self.camera_pos();
        let d = sub(cam, [(GATE_MIN[0] + GATE_MAX[0]) * 0.5, cam[1], (GATE_MIN[2] + GATE_MAX[2]) * 0.5]);
        let near = len(d) < GATE_RANGE;
        if self.locked { self.set_gate(ctx, true, "locked"); }
        else { self.set_gate(ctx, !near, if near { "the camera comes near" } else { "the camera has gone" }); }
        self.rooms(ctx, cam);
        if ctx.frame.is_multiple_of(10) { self.watch(ctx, cam); }
    }
}

export_script!(Keep);
