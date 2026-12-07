//! Build:  cargo build --release   (in this directory)
//! Run:    ignis_run --script target/release/libtoss.so       (toss.dll / libtoss.dylib elsewhere)
//! Space (or frame 30, so headless runs see it too) throws a ball from the camera at whatever it is looking at; 1 (or frame 90)
//! swings a wrecking ball on a rod joint into the pyramid; R resets everything. Bodies that come to rest fall asleep.
use ignis_rs::{export_script, BodyDesc, Context, Entity, JointDesc, Key, Light, MaterialDesc, Primitive, Script, Transform};

const LAYERS: usize = 5;

struct Toss {
    cube: u32,
    sphere: u32,
    crate_mat: u32,
    ball_mat: u32,
    pyramid: Vec<Entity>,
    balls: Vec<Entity>,
    thrown: u32,
    wrecker: Option<(Entity, Entity)>,
}

impl Toss {
    fn build(&mut self, ctx: &mut Context) {
        for e in self.pyramid.drain(..).chain(self.balls.drain(..)) { let _ = ctx.world.despawn(e); }
        if let Some((ball, joint)) = self.wrecker.take() { let _ = ctx.world.despawn(ball); let _ = ctx.world.despawn(joint); }
        for layer in 0..LAYERS {
            let n = LAYERS - layer;
            for i in 0..n {
                let x = (i as f32 - (n as f32 - 1.0) / 2.0) * 1.05;
                let e = ctx.spawn_mesh(Transform::from_position([x, 0.5 + layer as f32 * 1.0, 0.0]), self.cube, self.crate_mat).unwrap();
                ctx.add_body(e, &BodyDesc::cube(0.5).material(0.1, 0.6)).unwrap();
                self.pyramid.push(e);
            }
        }
        // a heavy block on a rail (slider joint to the world) with a motor: it creeps towards the pyramid and shoves it over
        let mut t = Transform::from_position([-8.0, 0.75, 0.0]);
        t.scale = [1.5; 3];
        let pusher = ctx.spawn_mesh(t, self.cube, self.crate_mat).unwrap();
        ctx.add_body(pusher, &BodyDesc::cube(0.5).mass(300.0).material(0.0, 0.3)).unwrap();
        let rail = JointDesc::slider(Entity::NONE, pusher, [-8.0, 0.75, 0.0], [0.0; 3], [1.0, 0.0, 0.0], [1.0, 0.0, 0.0]).limits(0.0, 6.0).motor(0.8, 20000.0);
        let joint = ctx.add_joint(&rail).unwrap();
        self.pyramid.push(pusher);
        self.pyramid.push(joint);
    }
    /// A heavy ball hanging from a point in the air by a rigid rod (a distance joint to the world), pulled back and let go.
    fn wreck(&mut self, ctx: &mut Context) {
        if self.wrecker.is_some() { return; }
        let anchor = [0.0, 9.0, 0.0];
        let (len, start) = (7.0f32, [-6.0f32, 5.4, 0.0]);
        let mut t = Transform::from_position(start);
        t.scale = [1.4; 3];
        let ball = ctx.spawn_mesh(t, self.sphere, self.ball_mat).unwrap();
        ctx.add_body(ball, &BodyDesc::sphere(0.5).mass(40.0).material(0.1, 0.5)).unwrap();
        let joint = ctx.add_joint(&JointDesc::distance(Entity::NONE, ball, anchor, [0.0; 3], len)).unwrap();
        self.wrecker = Some((ball, joint));
        ctx.log("wrecking ball released");
    }
    fn throw(&mut self, ctx: &mut Context) {
        let cam: Transform = ctx.world.get(ctx.camera, ctx.core.transform).unwrap();
        let [x, y, z, w] = cam.rotation;
        // camera looks down -Z: rotate (0,0,-1) by the quaternion
        let fwd = [-2.0 * (x * z + w * y), -2.0 * (y * z - w * x), -(1.0 - 2.0 * (x * x + y * y))];
        if let Some(h) = ctx.raycast(cam.position, fwd, 100.0) {
            ctx.log(&format!("throwing ball {}: the view ray hits entity {:?} at {:.2} m", self.thrown + 1, h.entity, h.distance));
        }
        let mut t = Transform::from_position([cam.position[0] + fwd[0], cam.position[1] + fwd[1] - 0.3, cam.position[2] + fwd[2]]);
        t.scale = [0.7; 3];
        let b = ctx.spawn_mesh(t, self.sphere, self.ball_mat).unwrap();
        ctx.add_body(b, &BodyDesc::sphere(0.5).mass(8.0).material(0.3, 0.4)).unwrap();
        // aim slightly upwards so the arc meets the pyramid
        ctx.set_velocity(b, [fwd[0] * 16.0, fwd[1] * 16.0 + 2.5, fwd[2] * 16.0]).unwrap();
        self.balls.push(b);
        self.thrown += 1;
    }
}

impl Script for Toss {
    fn start(ctx: &mut Context) -> Self {
        let (cube, sphere, plane) = (ctx.primitive(Primitive::Cube), ctx.primitive(Primitive::Sphere), ctx.primitive(Primitive::Plane));
        let floor = ctx.create_material(&MaterialDesc { base_color: [0.55, 0.57, 0.6, 1.0], roughness: 0.9, ..Default::default() });
        let crate_mat = ctx.create_material(&MaterialDesc { base_color: [0.75, 0.5, 0.25, 1.0], roughness: 0.6, ..Default::default() });
        let ball_mat = ctx.create_material(&MaterialDesc { base_color: [0.85, 0.15, 0.12, 1.0], roughness: 0.3, ..Default::default() });
        // the ground: a thick static box whose top face is the plane (collider centre offset half a unit down)
        let mut t = Transform::from_position([0.0, 0.0, 0.0]);
        t.scale = [60.0, 1.0, 60.0];
        let g = ctx.spawn_mesh(t, plane, floor).unwrap();
        let mut ground = BodyDesc::cube(0.5).fixed();
        ground.offset = [0.0, -0.5, 0.0];
        ctx.add_body(g, &ground).unwrap();
        let mut sun = Transform::IDENTITY;
        sun.rotation = [-0.5, 0.35, 0.2, 0.77];
        ctx.spawn_light(sun, Light { kind: Light::DIRECTIONAL, color: [1.0, 0.96, 0.9], intensity: 3.0, range: 0.0, inner_cone: 0.0, outer_cone: 0.0, cast_shadows: 1 }).unwrap();
        ctx.render.shadows = 1;
        ctx.render.ssao = 1;
        ctx.render.bloom = 1;
        let mut s = Toss { cube, sphere, crate_mat, ball_mat, pyramid: vec![], balls: vec![], thrown: 0, wrecker: None };
        s.build(ctx);
        ctx.log("toss started: Space throws a ball, R rebuilds the pyramid");
        s
    }

    fn update(&mut self, ctx: &mut Context) {
        if ctx.input.pressed(Key::R) { self.build(ctx); }
        if ctx.input.pressed(Key::Space) || ctx.frame == 30 { self.throw(ctx); }
        if ctx.input.pressed(Key::Num1) || ctx.frame == 90 { self.wreck(ctx); }
        if ctx.frame % 120 == 119 {
            let asleep = self.pyramid.iter().filter(|&&e| ctx.is_sleeping(e)).count();
            ctx.log(&format!("{} of {} crates asleep", asleep, self.pyramid.len()));
        }
    }
}

export_script!(Toss);
