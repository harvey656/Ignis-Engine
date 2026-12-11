//! Build:  cargo build --release   (in this directory)
//! A walled arena. The server owns the world: it spawns eight coins and one player per client that connects, and hands the player to that client (`net_replicate`).
//! Clients predict their own player (`net_enable_prediction` + `net_input` + `net_step`: the same step runs on the server for the authoritative copy and, replayed after
//! every correction, on the client) and see everybody else interpolated. A coin picked up on the server disappears everywhere and its owner is told through an RPC.
//!
//! Run a server and clients (each in its own terminal or window):
//!   ignis_run --project multiplayer-demo/.ignisproject --serve :7777
//!   ignis_run --project multiplayer-demo/.ignisproject --connect 127.0.0.1:7777
//! WASD moves your player. With IGNIS_MP_BOT=1 the client plays by itself (walks to the nearest coin), which is how CI runs it headless.
//!
//! The replicated components are listed in net.json. MeshRenderer is one of them: server and client run this same script, which creates its meshes and materials in
//! the same order, so the ids in a replicated MeshRenderer mean the same on both sides.
use ignis_rs::{export_script, Context, Entity, Key, MaterialDesc, MeshRenderer, NetEvent, NetMode, Primitive, Script, Transform, WorldMatrix};
use std::collections::HashMap;

const SPEED: f32 = 6.0;
const HALF: f32 = 14.0;
const COINS: usize = 8;
const PICKUP: f32 = 1.3;

struct Demo {
    cube: u32, capsule: u32, mat_player: u32, mat_coin: u32,
    mode: NetMode,
    me: u32,
    // server
    players: Vec<(u32, Entity)>, coins: Vec<Entity>, scores: HashMap<u32, u32>, total: u32, announced: bool,
    // client
    own: Option<Entity>, coin_views: Vec<Entity>, bot: bool, last_report: u64,
}

fn pos_of(ctx: &Context, e: Entity) -> Option<[f32; 3]> { ctx.world.get::<Transform>(e, ctx.core.transform).map(|t| t.position) }

fn visual(ctx: &mut Context, mesh: u32, mat: u32, pos: [f32; 3], scale: [f32; 3]) -> Entity {
    let mut t = Transform::from_position(pos);
    t.scale = scale;
    ctx.spawn_mesh(t, mesh, mat).unwrap()
}

impl Demo {
    fn spawn_coins(&mut self, ctx: &mut Context) {
        for i in 0..COINS {
            let a = i as f32 / COINS as f32 * std::f32::consts::TAU;
            let e = visual(ctx, self.cube, self.mat_coin, [a.cos() * 7.0, 0.4, a.sin() * 7.0], [0.5, 0.5, 0.5]);
            ctx.net_replicate(e, 0);
            self.coins.push(e);
        }
    }
    fn serve(&mut self, ctx: &mut Context) {
        let mut taken: Vec<(u32, Entity)> = Vec::new();
        for &coin in &self.coins {
            let Some(cp) = pos_of(ctx, coin) else { continue };
            for &(id, p) in &self.players {
                let Some(pp) = pos_of(ctx, p) else { continue };
                if (pp[0] - cp[0]).powi(2) + (pp[2] - cp[2]).powi(2) < PICKUP * PICKUP { taken.push((id, coin)); break; }
            }
        }
        for (id, coin) in taken {
            let _ = ctx.world.despawn(coin);
            self.coins.retain(|c| *c != coin);
            let score = self.scores.entry(id).or_insert(0);
            *score += 1;
            self.total += 1;
            let s = *score;
            ctx.net_rpc("coin", &s.to_le_bytes(), id, true);
            ctx.log(&format!("mpdemo: server: client {id} collected a coin (score {s})"));
        }
        if self.total as usize >= COINS && self.coins.is_empty() && !self.announced {
            self.announced = true;
            ctx.log("mpdemo: server: all coins collected");
        }
    }
    fn drive(&mut self, ctx: &mut Context) {
        let Some(own) = self.own else { return };
        let Some(me) = pos_of(ctx, own) else { return };
        let (mut dx, mut dz) = (0.0f32, 0.0f32);
        if self.bot {
            // walk to the nearest coin that still exists
            let mut best: Option<([f32; 3], f32)> = None;
            for &c in &self.coin_views {
                if !ctx.world.alive(c) { continue }
                if let Some(p) = pos_of(ctx, c) {
                    let d = (p[0] - me[0]).powi(2) + (p[2] - me[2]).powi(2);
                    if best.map_or(true, |b| d < b.1) { best = Some((p, d)); }
                }
            }
            if let Some((p, d)) = best { let l = d.sqrt().max(0.001); dx = (p[0] - me[0]) / l; dz = (p[2] - me[2]) / l; }
        } else {
            dx = ctx.input.down(Key::D) as i32 as f32 - ctx.input.down(Key::A) as i32 as f32;
            dz = ctx.input.down(Key::S) as i32 as f32 - ctx.input.down(Key::W) as i32 as f32;
        }
        let mut bytes = [0u8; 8];
        bytes[..4].copy_from_slice(&dx.to_le_bytes());
        bytes[4..].copy_from_slice(&dz.to_le_bytes());
        ctx.net_input(&bytes, ctx.dt.min(0.05));
    }
}

impl Script for Demo {
    fn start(ctx: &mut Context) -> Self {
        if let Some(mut t) = ctx.world.get::<Transform>(ctx.camera, ctx.core.transform) {
            t.position = [0.0, 24.0, 17.0];
            let h = -0.96f32 * 0.5;
            t.rotation = [h.sin(), 0.0, 0.0, h.cos()];
            let _ = ctx.world.add(ctx.camera, ctx.core.transform, t);
        }
        // meshes and materials in a fixed order: replicated MeshRenderer ids must mean the same thing on every peer
        let cube = ctx.primitive(ignis_rs::Primitive::Cube);
        let capsule = ctx.primitive(Primitive::Capsule);
        let mat_ground = ctx.create_material(&MaterialDesc { base_color: [0.36, 0.5, 0.38, 1.0], roughness: 0.9, ..Default::default() });
        let mat_wall = ctx.create_material(&MaterialDesc { base_color: [0.55, 0.55, 0.62, 1.0], roughness: 0.7, ..Default::default() });
        let mat_player = ctx.create_material(&MaterialDesc { base_color: [0.25, 0.55, 1.0, 1.0], roughness: 0.5, ..Default::default() });
        let mat_coin = ctx.create_material(&MaterialDesc { base_color: [1.0, 0.8, 0.2, 1.0], roughness: 0.3, ..Default::default() });
        for e in ctx.find_entities("arena_", 16) {
            let m = if ctx.entity_name(e).as_deref() == Some("arena_ground") { mat_ground } else { mat_wall };
            let _ = ctx.world.add(e, ctx.core.mesh_renderer, MeshRenderer { mesh: cube, material: m });
        }
        let mode = ctx.net_mode();
        let mut d = Demo { cube, capsule, mat_player, mat_coin, mode, me: 0, players: Vec::new(), coins: Vec::new(), scores: HashMap::new(), total: 0, announced: false,
                           own: None, coin_views: Vec::new(), bot: std::env::var("IGNIS_MP_BOT").is_ok_and(|v| v == "1"), last_report: 0 };
        if mode != NetMode::Offline {
            ctx.net_enable_prediction();
            ctx.net_rpc_on("coin");
        }
        match mode {
            NetMode::Server => { d.spawn_coins(ctx); ctx.log("mpdemo: server: arena ready"); }
            NetMode::Client => ctx.log("mpdemo: connecting"),
            NetMode::Offline => ctx.log("mpdemo: offline (run with --serve or --connect)"),
        }
        d
    }

    fn update(&mut self, ctx: &mut Context) {
        match self.mode {
            NetMode::Server => self.serve(ctx),
            NetMode::Client => {
                self.drive(ctx);
                if ctx.frame >= self.last_report + 300 {
                    self.last_report = ctx.frame;
                    if let Some(s) = ctx.net_stats() { ctx.log(&format!("mpdemo: client {}: {} entities, rtt {:.0} ms, {:.0} B/s in", s.client_id, s.entities, s.rtt * 1000.0, s.bytes_in)); }
                }
            }
            NetMode::Offline => {}
        }
    }

    fn net_event(&mut self, ctx: &mut Context, event: NetEvent) {
        match event {
            NetEvent::ClientConnected(id) => {
                let angle = id as f32 * 2.4;
                let e = visual(ctx, self.capsule, self.mat_player, [angle.cos() * 3.0, 0.9, angle.sin() * 3.0], [0.8, 0.9, 0.8]);
                ctx.net_replicate(e, id);
                self.players.push((id, e));
                ctx.log(&format!("mpdemo: server: client {id} joined ({} players)", self.players.len()));
            }
            NetEvent::ClientDisconnected(id) => {
                if let Some(i) = self.players.iter().position(|p| p.0 == id) { let _ = ctx.world.despawn(self.players.remove(i).1); }
                ctx.log(&format!("mpdemo: server: client {id} left"));
            }
            NetEvent::Joined(id) => { self.me = id; ctx.log(&format!("mpdemo: joined as client {id}")); }
            NetEvent::Left => { self.own = None; ctx.log("mpdemo: lost the server"); }
            NetEvent::EntitySpawned(e) => {
                // replicated entities arrive without a WorldMatrix (it is derived data): give them one so they are drawn
                let _ = ctx.world.add(e, ctx.core.world_matrix, WorldMatrix { m: [0.0; 16] });
                if self.me != 0 && ctx.net_owner(e) == self.me { self.own = Some(e); ctx.log("mpdemo: own player spawned"); }
                else if ctx.net_owner(e) == 0 { self.coin_views.push(e); }
            }
            NetEvent::EntityDespawned(e) => { self.coin_views.retain(|c| *c != e); }
        }
    }

    fn net_rpc(&mut self, ctx: &mut Context, name: &str, _from: u32, data: &[u8]) {
        if name == "coin" && data.len() >= 4 {
            let score = u32::from_le_bytes([data[0], data[1], data[2], data[3]]);
            ctx.log(&format!("mpdemo: coin collected, score {score}"));
        }
    }

    // One predicted input: runs on the server for the authoritative player and on the client for the local copy (and again when the client replays after a correction).
    fn net_step(ctx: &mut Context, entity: Entity, input: &[u8], dt: f32) {
        if input.len() < 8 { return }
        let (mut dx, mut dz) = (f32::from_le_bytes([input[0], input[1], input[2], input[3]]), f32::from_le_bytes([input[4], input[5], input[6], input[7]]));
        let l = (dx * dx + dz * dz).sqrt();
        if l > 1.0 { dx /= l; dz /= l; }
        if let Some(mut t) = ctx.world.get::<Transform>(entity, ctx.core.transform) {
            t.position[0] = (t.position[0] + dx * SPEED * dt).clamp(-HALF, HALF);
            t.position[2] = (t.position[2] + dz * SPEED * dt).clamp(-HALF, HALF);
            let _ = ctx.world.add(entity, ctx.core.transform, t);
        }
    }
}

export_script!(Demo);
