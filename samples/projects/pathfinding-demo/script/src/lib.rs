//! Build:  cargo build --release   (in this directory)
//! A yard split by a wall. Guards (`guard_*`) run the behaviour tree of ai/guards.ignisai (patrol, investigate noises, chase what they see); its `call_out` action is
//! implemented here (`Script::ai_action`). The hero walks to wherever you click (headless runs play a tour of three waypoints instead); the doorway is a `nav_add_obstacle_box` that is removed and re-added every few seconds, and the agents re-plan by
//! themselves. The ledge is only reachable through the scene's NavLink.
use ignis_rs::{export_script, AiCall, AiPhase, AiStatus, Button, Context, Entity, MaterialDesc, NavAgentState, NavObstacleHandle, Primitive, Script, Transform};

const DOOR: [f32; 3] = [11.0, 1.5, 0.0];
const DOOR_PERIOD: u64 = 420;       // frames between door toggles
const IDLE_BEFORE_TOUR: u64 = 300;  // frames without a click before the hero tours on its own
const TOUR: [[f32; 3]; 3] = [[11.0, 0.0, 10.0], [-10.0, 1.0, 12.0], [0.0, 0.0, -12.0]];
const MARKERS: usize = 40;

struct Pathfinding {
    hero: Entity, guards: Vec<Entity>,
    hero_vis: Entity, guard_vis: Vec<Entity>,
    door_vis: Entity, door: Option<NavObstacleHandle>,
    markers: Vec<Entity>,
    dest: Option<[f32; 3]>,
    last_click: u64, tour_step: usize, tour_done: bool,
    links_used: u32, door_toggles: u32, shouts: u32, was_off_mesh: bool,
}

fn quat_pitch(a: f32) -> [f32; 4] { let h = a * 0.5; [h.sin(), 0.0, 0.0, h.cos()] }

fn set_pos(ctx: &mut Context, e: Entity, p: [f32; 3]) {
    if let Some(mut t) = ctx.world.get::<Transform>(e, ctx.core.transform) { t.position = p; let _ = ctx.world.add(e, ctx.core.transform, t); }
}
fn visual(ctx: &mut Context, mesh: Primitive, colour: [f32; 4], pos: [f32; 3], scale: [f32; 3]) -> Entity {
    let m = ctx.primitive(mesh);
    let mat = ctx.create_material(&MaterialDesc { base_color: colour, roughness: 0.6, ..Default::default() });
    let mut t = Transform::from_position(pos);
    t.scale = scale;
    ctx.spawn_mesh(t, m, mat).unwrap()
}
fn pos_of(ctx: &Context, e: Entity) -> Option<[f32; 3]> { ctx.world.get::<Transform>(e, ctx.core.transform).map(|t| t.position) }

impl Pathfinding {
    fn toggle_door(&mut self, ctx: &mut Context) {
        match self.door.take() {
            Some(h) => { ctx.nav_remove_obstacle(h); set_pos(ctx, self.door_vis, [DOOR[0], -5.0, DOOR[2]]); }
            None => { self.door = ctx.nav_add_obstacle_box(DOOR, [2.0, 1.5, 0.5], None); set_pos(ctx, self.door_vis, DOOR); }
        }
        self.door_toggles += 1;
    }
    fn show_path(&mut self, ctx: &mut Context) {
        let mut spots: Vec<[f32; 3]> = Vec::new();
        if let (Some(from), Some(to)) = (pos_of(ctx, self.hero), self.dest) {
            if let Some(path) = ctx.nav_path(from, to, None) {
                for w in path.points.windows(2) {
                    let (a, b) = (w[0].position, w[1].position);
                    let len = ((b[0] - a[0]).powi(2) + (b[2] - a[2]).powi(2)).sqrt();
                    let n = (len / 1.2).ceil().max(1.0) as usize;
                    for i in 0..n { let f = i as f32 / n as f32; spots.push([a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f + 0.15, a[2] + (b[2] - a[2]) * f]); }
                }
                if let Some(l) = path.points.last() { spots.push([l.position[0], l.position[1] + 0.15, l.position[2]]); }
            }
        }
        for (i, m) in self.markers.clone().into_iter().enumerate() { set_pos(ctx, m, spots.get(i).copied().unwrap_or([0.0, -50.0, 0.0])); }
    }
}

impl Script for Pathfinding {
    fn start(ctx: &mut Context) -> Self {
        // look down at the yard
        if let Some(mut t) = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform) {
            t.position = [0.0, 32.0, 24.0];
            t.rotation = quat_pitch(-0.93);
            let _ = ctx.world.add(ctx.camera, ctx.core.transform, t);
        }
        // scene colliders have no look of their own: give the named blocks a mesh
        let cube = ctx.primitive(Primitive::Cube);
        for e in ctx.find_entities("block_", 16) {
            let Some(name) = ctx.entity_name(e) else { continue };
            let colour = match name.as_str() { "block_ground" => [0.38, 0.5, 0.36, 1.0], "block_dais" => [0.65, 0.55, 0.4, 1.0], _ => [0.55, 0.55, 0.6, 1.0] };
            let mat = ctx.create_material(&MaterialDesc { base_color: colour, roughness: 0.8, ..Default::default() });
            let _ = ctx.world.add(e, ctx.core.mesh_renderer, ignis_rs::MeshRenderer { mesh: cube, material: mat });
        }
        let hero = ctx.find_entities("hero", 1).first().copied().unwrap_or(Entity::NONE);
        let guards = ctx.find_entities("guard_", 16);
        let hero_vis = visual(ctx, Primitive::Capsule, [0.2, 0.55, 1.0, 1.0], [0.0, -50.0, 0.0], [0.8, 0.9, 0.8]);
        let guard_vis = guards.iter().map(|_| visual(ctx, Primitive::Capsule, [0.9, 0.3, 0.2, 1.0], [0.0, -50.0, 0.0], [0.8, 0.9, 0.8])).collect();
        visual(ctx, Primitive::Cube, [0.45, 0.3, 0.15, 1.0], [0.0, 0.52, 5.0], [12.0, 0.04, 6.0]);   // the mud strip
        let door_vis = visual(ctx, Primitive::Cube, [0.7, 0.45, 0.2, 1.0], [DOOR[0], -5.0, DOOR[2]], [4.0, 3.0, 1.0]);
        let markers = (0..MARKERS).map(|_| visual(ctx, Primitive::Sphere, [1.0, 0.9, 0.2, 1.0], [0.0, -50.0, 0.0], [0.25, 0.25, 0.25])).collect();
        let mut s = Pathfinding { hero, guards, hero_vis, guard_vis, door_vis, door: None, markers, dest: None, last_click: 0, tour_step: 0, tour_done: false,
                                  links_used: 0, door_toggles: 0, shouts: 0, was_off_mesh: false };
        s.toggle_door(ctx);   // the door starts shut
        ctx.log("pathdemo: start");
        s
    }

    fn update(&mut self, ctx: &mut Context) {
        let frame = ctx.frame;
        if frame > 0 && frame % DOOR_PERIOD == 0 { self.toggle_door(ctx); }

        // click to send the hero somewhere
        let p = ctx.pointer;
        if p.pressed(Button::Left) {
            if let Some((o, d)) = ctx.pointer_ray() {
                if d[1] < -1e-4 {
                    let t = -o[1] / d[1];
                    let ground = [o[0] + d[0] * t, 0.0, o[2] + d[2] * t];
                    if let Some(q) = ctx.nav_nearest_point(ground, Some([2.0, 4.0, 2.0])) { ctx.nav_move_to(self.hero, q); self.dest = Some(q); self.last_click = frame; }
                }
            }
        }
        if p.wheel != 0.0 {
            if let Some(mut t) = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform) {
                t.position[1] = (t.position[1] - p.wheel * 2.0).clamp(12.0, 60.0);
                let _ = ctx.world.add(ctx.camera, ctx.core.transform, t);
            }
        }

        // the hero's own tour when nobody is clicking
        let info = ctx.nav_agent(self.hero);
        if let Some(i) = info {
            if i.state == NavAgentState::OffMesh && !self.was_off_mesh { self.links_used += 1; }
            self.was_off_mesh = i.state == NavAgentState::OffMesh;
            let still = matches!(i.state, NavAgentState::Arrived | NavAgentState::Idle | NavAgentState::NoPath);
            if still && frame > 30 && frame.saturating_sub(self.last_click) > IDLE_BEFORE_TOUR.min(frame) && !self.tour_done {
                if self.dest.is_some() && i.state == NavAgentState::Arrived { self.tour_step += 1; }
                if self.tour_step >= TOUR.len() {
                    self.tour_done = true;
                    ctx.log(&format!("pathdemo: tour complete (waypoints {}, links {}, door toggles {}, guard shouts {})", TOUR.len(), self.links_used, self.door_toggles, self.shouts));
                } else {
                    let g = TOUR[self.tour_step];
                    ctx.nav_move_to(self.hero, g);
                    self.dest = Some(g);
                }
            }
        }

        // visuals follow the agents (their transforms are the feet)
        if let Some(pp) = pos_of(ctx, self.hero) { set_pos(ctx, self.hero_vis, [pp[0], pp[1] + 0.9, pp[2]]); }
        for (g, v) in self.guards.clone().into_iter().zip(self.guard_vis.clone()) {
            if let Some(pp) = pos_of(ctx, g) { set_pos(ctx, v, [pp[0], pp[1] + 0.9, pp[2]]); }
        }
        if frame % 20 == 0 { self.show_path(ctx); }
    }

    /// The tree's `call_out` action: a guard that has just spotted the hero shouts, which the other guards can hear (they go and investigate).
    fn ai_action(&mut self, ctx: &mut Context, call: &AiCall) -> AiStatus {
        match call.name.as_str() {
            "call_out" => {
                if call.phase == AiPhase::Update && call.first {
                    if let Some(p) = pos_of(ctx, call.agent) { ctx.ai_emit_sound(p, 18.0, Some(call.agent)); }
                    self.shouts += 1;
                    if self.shouts <= 3 { ctx.log(&format!("pathdemo: a guard shouts ({} so far)", self.shouts)); }
                }
                AiStatus::Success
            }
            _ => AiStatus::Failure,
        }
    }
}

export_script!(Pathfinding);
