//! Build:  cargo build --release   (in this directory)
//! Deterministic lockstep for up to 8 players, peer to peer. No world state travels over the network, only each player's input (two bytes per frame): every peer runs the same
//! `Sim::step` on the same inputs in the same order, so every peer sees the same arena. The engine's match (`ignis_run --p2p-host` / `--p2p-join`) delivers the inputs
//! (`p2p_step`), compares checksums to catch a divergence (`p2p_checksum`), and, with `--p2p-rollback`, saves and restores the simulation (`p2p_save` / `p2p_load`) so that
//! a late input is guessed and corrected instead of stalling the game.
//!
//! The simulation lives in `Sim`, not in the ECS: `p2p_step` may run several times for the same frame (rollback), so it must not create entities or play sounds. `update` mirrors
//! the simulation into entities for drawing, once per rendered frame.
//!
//!   ignis_run --project lockstep-demo/.ignisproject --p2p-host :7777 --p2p-players 2
//!   ignis_run --project lockstep-demo/.ignisproject --p2p-join 127.0.0.1:7777
//! WASD moves your cube; collect the coins. IGNIS_LS_BOT=1 makes a peer play by itself (it walks to the nearest coin), which is how CI runs it headless.
use ignis_rs::{export_script, Context, DetRng, Entity, Key, MaterialDesc, Primitive, Script, Transform, P2PEvent, P2PInput, P2PPhase};

const ARENA: f32 = 13.0;
const SPEED: f32 = 0.11;       // per simulation frame
const PICKUP: f32 = 1.2;
const MAX_COINS: usize = 6;
const SPAWN_EVERY: u32 = 45;
const CHECKPOINT: u32 = 300;

#[derive(Clone, Copy, Debug, Default)]
struct Player { x: f32, z: f32, score: u32, active: bool }

/// The whole game state. Everything here is a pure function of the seed and the inputs.
struct Sim { frame: u32, players: Vec<Player>, coins: Vec<[f32; 2]>, rng: DetRng }

impl Sim {
    fn new(players: u32, seed: u64) -> Sim {
        let ring = |i: u32| { let a = i as f32 / players.max(1) as f32 * std::f32::consts::TAU; Player { x: a.cos() * 5.0, z: a.sin() * 5.0, score: 0, active: true } };
        Sim { frame: 0, players: (0..players).map(ring).collect(), coins: Vec::new(), rng: DetRng::new(seed) }
    }
    fn step(&mut self, inputs: &[P2PInput]) {
        for (i, p) in self.players.iter_mut().enumerate() {
            let Some(inp) = inputs.get(i) else { continue };
            p.active = inp.active;
            if !inp.active || inp.data.len() < 2 { continue }
            let (mut dx, mut dz) = (inp.data[0] as i8 as f32, inp.data[1] as i8 as f32);
            let l = (dx * dx + dz * dz).sqrt();
            if l > 1.0 { dx /= l; dz /= l; }
            p.x = (p.x + dx * SPEED).clamp(-ARENA, ARENA);
            p.z = (p.z + dz * SPEED).clamp(-ARENA, ARENA);
        }
        for p in self.players.iter_mut().filter(|p| p.active) {
            let before = self.coins.len();
            self.coins.retain(|c| (c[0] - p.x).powi(2) + (c[1] - p.z).powi(2) >= PICKUP * PICKUP);
            p.score += (before - self.coins.len()) as u32;
        }
        if self.frame % SPAWN_EVERY == 0 && self.coins.len() < MAX_COINS {
            let c = [self.rng.uniform(-ARENA + 1.0, ARENA - 1.0), self.rng.uniform(-ARENA + 1.0, ARENA - 1.0)];
            self.coins.push(c);
        }
        self.frame += 1;
    }
    fn save(&self) -> Vec<u8> {
        let mut b = Vec::new();
        b.extend(self.frame.to_le_bytes());
        b.extend(self.rng.state().to_le_bytes());
        b.extend((self.players.len() as u32).to_le_bytes());
        for p in &self.players { b.extend(p.x.to_le_bytes()); b.extend(p.z.to_le_bytes()); b.extend(p.score.to_le_bytes()); b.push(p.active as u8); }
        b.extend((self.coins.len() as u32).to_le_bytes());
        for c in &self.coins { b.extend(c[0].to_le_bytes()); b.extend(c[1].to_le_bytes()); }
        b
    }
    fn load(&mut self, b: &[u8]) {
        let mut at = 0usize;
        let mut take = |n: usize| { let s = &b[at..at + n]; at += n; s };
        let f4 = |s: &[u8]| f32::from_le_bytes([s[0], s[1], s[2], s[3]]);
        let u4 = |s: &[u8]| u32::from_le_bytes([s[0], s[1], s[2], s[3]]);
        if b.len() < 16 { return }
        self.frame = u4(take(4));
        let st = take(8);
        self.rng.set_state(u64::from_le_bytes([st[0], st[1], st[2], st[3], st[4], st[5], st[6], st[7]]));
        let n = u4(take(4)) as usize;
        self.players.clear();
        for _ in 0..n { let s = take(13); self.players.push(Player { x: f4(&s[0..4]), z: f4(&s[4..8]), score: u4(&s[8..12]), active: s[12] != 0 }); }
        let m = u4(take(4)) as usize;
        self.coins.clear();
        for _ in 0..m { let s = take(8); self.coins.push([f4(&s[0..4]), f4(&s[4..8])]); }
    }
    fn checksum(&self) -> u64 { self.save().iter().fold(0xcbf29ce484222325u64, |h, &b| (h ^ b as u64).wrapping_mul(0x100000001b3)) }
}

struct Demo {
    cube: u32, mats: Vec<u32>, mat_coin: u32,
    sim: Option<Sim>, slot: u32, bot: bool,
    player_ents: Vec<Entity>, coin_ents: Vec<Entity>,
    last_report: u64, last_phase: Option<P2PPhase>,
}

fn place(ctx: &mut Context, e: Entity, pos: [f32; 3], scale: [f32; 3]) {
    let mut t = Transform::from_position(pos);
    t.scale = scale;
    let _ = ctx.world.add(e, ctx.core.transform, t);
}

impl Demo {
    // Mirrors the simulation into entities (drawing only; never feeds back into the simulation).
    fn sync(&mut self, ctx: &mut Context) {
        let Some(sim) = &self.sim else { return };
        while self.player_ents.len() < sim.players.len() {
            let i = self.player_ents.len();
            let m = self.mats[i % self.mats.len()];
            let e = ctx.spawn_mesh(Transform::from_position([0.0, 0.0, 0.0]), self.cube, m).unwrap();
            self.player_ents.push(e);
        }
        for (i, p) in sim.players.iter().enumerate() {
            let e = self.player_ents[i];
            if p.active { place(ctx, e, [p.x, 0.6, p.z], [1.0, 1.2, 1.0]); } else { place(ctx, e, [0.0, -50.0, 0.0], [0.01, 0.01, 0.01]); }
        }
        while self.coin_ents.len() > sim.coins.len() { let e = self.coin_ents.pop().unwrap(); let _ = ctx.world.despawn(e); }
        while self.coin_ents.len() < sim.coins.len() {
            let e = ctx.spawn_mesh(Transform::from_position([0.0, 0.0, 0.0]), self.cube, self.mat_coin).unwrap();
            self.coin_ents.push(e);
        }
        for (i, c) in sim.coins.iter().enumerate() { place(ctx, self.coin_ents[i], [c[0], 0.4, c[1]], [0.5, 0.5, 0.5]); }
    }
    fn input(&self, ctx: &Context) -> [u8; 2] {
        let (mut dx, mut dz) = (0.0f32, 0.0f32);
        if self.bot {
            if let Some(sim) = &self.sim {
                if let Some(me) = sim.players.get(self.slot as usize) {
                    let mut best: Option<f32> = None;
                    for c in &sim.coins {
                        let d = (c[0] - me.x).powi(2) + (c[1] - me.z).powi(2);
                        if best.map_or(true, |b| d < b) { best = Some(d); dx = c[0] - me.x; dz = c[1] - me.z; }
                    }
                    let l = (dx * dx + dz * dz).sqrt().max(0.001);
                    dx /= l; dz /= l;
                }
            }
        } else {
            dx = ctx.input.down(Key::D) as i32 as f32 - ctx.input.down(Key::A) as i32 as f32;
            dz = ctx.input.down(Key::S) as i32 as f32 - ctx.input.down(Key::W) as i32 as f32;
        }
        [(dx * 100.0) as i8 as u8, (dz * 100.0) as i8 as u8]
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
        let cube = ctx.primitive(Primitive::Cube);
        let mat_ground = ctx.create_material(&MaterialDesc { base_color: [0.36, 0.5, 0.38, 1.0], roughness: 0.9, ..Default::default() });
        let mat_wall = ctx.create_material(&MaterialDesc { base_color: [0.55, 0.55, 0.62, 1.0], roughness: 0.7, ..Default::default() });
        let mat_coin = ctx.create_material(&MaterialDesc { base_color: [1.0, 0.8, 0.2, 1.0], roughness: 0.3, ..Default::default() });
        let colors = [[0.25, 0.55, 1.0], [1.0, 0.35, 0.3], [0.4, 0.85, 0.4], [0.8, 0.4, 0.9], [0.95, 0.6, 0.2], [0.3, 0.85, 0.85], [0.9, 0.9, 0.9], [0.5, 0.35, 0.2]];
        let mats = colors.iter().map(|c| ctx.create_material(&MaterialDesc { base_color: [c[0], c[1], c[2], 1.0], roughness: 0.5, ..Default::default() })).collect();
        for e in ctx.find_entities("arena_", 16) {
            let m = if ctx.entity_name(e).as_deref() == Some("arena_ground") { mat_ground } else { mat_wall };
            let _ = ctx.world.add(e, ctx.core.mesh_renderer, ignis_rs::MeshRenderer { mesh: cube, material: m });
        }
        ctx.log("lsdemo: waiting for a match (run with --p2p-host or --p2p-join)");
        Demo { cube, mats, mat_coin, sim: None, slot: 0, bot: std::env::var("IGNIS_LS_BOT").is_ok_and(|v| v == "1"), player_ents: Vec::new(), coin_ents: Vec::new(), last_report: 0, last_phase: None }
    }

    fn update(&mut self, ctx: &mut Context) {
        let Some(stats) = ctx.p2p_stats() else { return };
        if self.last_phase != Some(stats.phase) {
            self.last_phase = Some(stats.phase);
            ctx.log(&format!("lsdemo: {:?} ({} of {} joined)", stats.phase, stats.joined, stats.players));
        }
        if stats.phase != P2PPhase::Running { return }
        let bytes = self.input(ctx);
        ctx.p2p_input(&bytes);
        self.sync(ctx);
        if ctx.frame >= self.last_report + 240 {
            self.last_report = ctx.frame;
            if let Some(sim) = &self.sim {
                let scores: Vec<u32> = sim.players.iter().map(|p| p.score).collect();
                ctx.log(&format!("lsdemo: frame {} confirmed {} scores {:?} rtt {:.0} ms rollbacks {}", stats.frame, stats.confirmed, scores, stats.rtt * 1000.0, stats.rollbacks));
            }
        }
    }

    fn p2p_step(&mut self, ctx: &mut Context, _frame: u32, inputs: &[P2PInput]) {
        let Some(sim) = &mut self.sim else { return };
        sim.step(inputs);
        if sim.frame == CHECKPOINT {
            let scores: Vec<u32> = sim.players.iter().map(|p| p.score).collect();
            ctx.log(&format!("lsdemo: checkpoint frame {} sum {:016x} scores {:?}", sim.frame, sim.checksum(), scores));
        }
    }
    fn p2p_checksum(&mut self, _ctx: &mut Context) -> u64 { self.sim.as_ref().map_or(0, |s| s.checksum()) }
    fn p2p_save(&mut self, _ctx: &mut Context) -> Vec<u8> { self.sim.as_ref().map_or_else(Vec::new, |s| s.save()) }
    fn p2p_load(&mut self, _ctx: &mut Context, state: &[u8]) { if let Some(s) = &mut self.sim { s.load(state); } }

    fn p2p_event(&mut self, ctx: &mut Context, event: P2PEvent) {
        match event {
            P2PEvent::Started { slot, players } => {
                let seed = ctx.p2p_stats().map_or(1, |s| s.seed);
                self.slot = slot;
                self.sim = Some(Sim::new(players, seed));
                ctx.log(&format!("lsdemo: match started, slot {slot} of {players}"));
            }
            P2PEvent::PlayerLeft { slot, frame } => ctx.log(&format!("lsdemo: player {slot} left at frame {frame}")),
            P2PEvent::PlayerJoined { slot, frame } => ctx.log(&format!("lsdemo: player {slot} joined at frame {frame}")),
            P2PEvent::Desync { player, frame } => ctx.log(&format!("lsdemo: DESYNC with player {player} at frame {frame}")),
            P2PEvent::Ended => ctx.log("lsdemo: match ended"),
            P2PEvent::Failed => ctx.log("lsdemo: could not start the match"),
        }
    }
}

export_script!(Demo);
