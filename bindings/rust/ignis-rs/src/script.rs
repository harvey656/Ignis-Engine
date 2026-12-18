//! Scripting plugin support (feature `plugin`). Implement [`Script`] and export it with [`export_script!`]:
//!
//! ```ignore
//! struct Spinner { cube: ignis_rs::Entity }
//! impl ignis_rs::Script for Spinner {
//!     fn start(ctx: &mut ignis_rs::Context) -> Self { /* spawn entities */ }
//!     fn update(&mut self, ctx: &mut ignis_rs::Context) { /* every frame */ }
//! }
//! ignis_rs::export_script!(Spinner);
//! ```
use super::*;

pub use ffi::Api as RawApi;

/// Mirrors `IgnisInput`.
#[derive(Clone, Copy)] #[repr(C)]
pub struct Input { key_down: [u8; 32], key_pressed: [u8; 32], pub mouse_dx: f32, pub mouse_dy: f32 }
/// Keys, same order as `IgnisKey`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)] #[repr(usize)]
pub enum Key { W, A, S, D, Q, E, Space, Shift, Ctrl, Up, Down, Left, Right, R, F, Num1, Num2, Num3, Num4 }
impl Input {
    pub fn down(&self, k: Key) -> bool { self.key_down[k as usize] != 0 }
    pub fn pressed(&self, k: Key) -> bool { self.key_pressed[k as usize] != 0 }
}

/// Mouse buttons, mirrors `IGNIS_BUTTON_*`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)] #[repr(u32)]
pub enum Button { Left = 1, Right = 2, Middle = 4 }
/// The pointer over the viewport, mirrors `IgnisPointer`. All zero when the host does not provide one.
#[derive(Clone, Copy, Debug, Default)] #[repr(C)]
pub struct Pointer {
    /// Pixels in the viewport, top-left origin.
    pub x: f32, pub y: f32,
    /// Scroll notches this frame, up positive.
    pub wheel: f32,
    buttons: u32, pressed: u32, released: u32,
    /// The size the host renders at (0 when unknown).
    pub viewport_w: u32, pub viewport_h: u32,
    inside: u32,
}
impl Pointer {
    pub fn down(&self, b: Button) -> bool { self.buttons & b as u32 != 0 }
    /// True only on the frame the button went down.
    pub fn pressed(&self, b: Button) -> bool { self.pressed & b as u32 != 0 }
    pub fn released(&self, b: Button) -> bool { self.released & b as u32 != 0 }
    /// True when the pointer is over the viewport (and not over the host's own UI).
    pub fn inside(&self) -> bool { self.inside != 0 }
}

/// Mirrors `IgnisMaterialDesc`.
#[derive(Clone, Copy, Debug)] #[repr(C)]
pub struct MaterialDesc { pub base_color: [f32; 4], pub metallic: f32, pub roughness: f32, pub emissive: [f32; 3] }
impl Default for MaterialDesc { fn default() -> Self { MaterialDesc { base_color: [1.0; 4], metallic: 0.0, roughness: 0.5, emissive: [0.0; 3] } } }

/// Built-in primitive meshes (unit size).
#[derive(Clone, Copy, Debug)] #[repr(u32)]
pub enum Primitive { Cube = 0, Sphere = 1, Plane = 2, Capsule = 3, Prism = 4 }

#[repr(C)]
struct RawHost {
    size: u32, user: *mut c_void,
    mesh_primitive: unsafe extern "C" fn(*mut c_void, u32) -> u32,
    create_material: unsafe extern "C" fn(*mut c_void, *const MaterialDesc) -> u32,
    load_gltf: unsafe extern "C" fn(*mut c_void, *const c_char) -> i32,
    quit: unsafe extern "C" fn(*mut c_void),
    log: unsafe extern "C" fn(*mut c_void, *const c_char),
    // present only if the host's `size` covers them (older hosts: treated as no animations)
    animation_count: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    animation_name: Option<unsafe extern "C" fn(*mut c_void, u32) -> *const c_char>,
    animation_duration: Option<unsafe extern "C" fn(*mut c_void, u32) -> f32>,
    animation_play: Option<unsafe extern "C" fn(*mut c_void, u32, u32, f32) -> i32>,
    animation_stop: Option<unsafe extern "C" fn(*mut c_void, u32) -> i32>,
    // animation graphs (state machines): present only if `size` covers them
    model_count: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    graph_load: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char) -> i32>,
    graph_set_float: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char, f32) -> i32>,
    graph_trigger: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char) -> i32>,
    graph_crossfade: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char, f32) -> i32>,
    graph_state: Option<unsafe extern "C" fn(*mut c_void, u32) -> *const c_char>,
    // physics: present only if `size` covers them
    physics_add_body: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const BodyDesc) -> i32>,
    physics_set_gravity: Option<unsafe extern "C" fn(*mut c_void, f32, f32, f32)>,
    physics_impulse: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32) -> i32>,
    physics_set_velocity: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32) -> i32>,
    physics_velocity: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut f32) -> i32>,
    physics_raycast: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, f32, *mut RayHitRaw) -> u32>,
    // joints and sleeping: present only if `size` covers them
    physics_add_joint: Option<unsafe extern "C" fn(*mut c_void, *const JointDesc, *mut ffi::IgnisEntity) -> i32>,
    physics_wake: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity) -> i32>,
    physics_is_sleeping: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity) -> u32>,
    // triangle-mesh colliders: present only if `size` covers them
    physics_add_mesh: Option<unsafe extern "C" fn(*mut c_void, *const f32, u32, *const u32, u32, *mut u32) -> i32>,
    physics_add_mesh_body: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32, f32, f32) -> i32>,
    physics_collide_gltf: Option<unsafe extern "C" fn(*mut c_void, u32)>,
    // convex hulls and continuous collision detection: present only if `size` covers them
    physics_add_hull: Option<unsafe extern "C" fn(*mut c_void, *const f32, u32, *mut u32) -> i32>,
    physics_add_hull_body: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32, u32, f32, f32, f32) -> i32>,
    physics_set_ccd: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32) -> i32>,
    // collision filtering, triggers, compound shapes: present only if `size` covers them
    physics_set_filter: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32, u32) -> i32>,
    physics_set_trigger: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32) -> i32>,
    physics_trigger_events: Option<unsafe extern "C" fn(*mut c_void, *mut TriggerEventRaw, u32) -> u32>,
    physics_raycast_mask: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, f32, u32, *mut RayHitRaw) -> u32>,
    physics_add_decomposition: Option<unsafe extern "C" fn(*mut c_void, *const f32, u32, *const u32, u32, u32, u32, *mut u32, *mut u32) -> i32>,
    physics_add_compound_body: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32, u32, f32, f32, f32) -> i32>,
    mesh_create: Option<unsafe extern "C" fn(*mut c_void, *const f32, u32, *const u32, u32) -> u32>,
    physics_set_rolling_resistance: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, f32) -> i32>,
    set_morph_weights: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32, u32) -> i32>,
    // audio: present only if `size` covers them
    audio_play: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *const f32, f32, f32) -> u32>,
    audio_stop: Option<unsafe extern "C" fn(*mut c_void, u32, f32) -> i32>,
    audio_is_playing: Option<unsafe extern "C" fn(*mut c_void, u32) -> u32>,
    audio_set_voice: Option<unsafe extern "C" fn(*mut c_void, u32, *const f32, *const f32, f32, f32) -> i32>,
    audio_set_bus: Option<unsafe extern "C" fn(*mut c_void, *const c_char, f32, u32) -> i32>,
    // particle effects: present only if `size` covers them
    vfx_spawn: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *const f32, u32) -> u32>,
    vfx_move: Option<unsafe extern "C" fn(*mut c_void, u32, *const f32) -> i32>,
    vfx_burst: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char, u32) -> i32>,
    vfx_stop: Option<unsafe extern "C" fn(*mut c_void, u32) -> i32>,
    vfx_is_alive: Option<unsafe extern "C" fn(*mut c_void, u32) -> u32>,
    // runtime UI: present only if `size` covers them
    ui_events: Option<unsafe extern "C" fn(*mut c_void, *mut UiEventRaw, u32) -> u32>,
    ui_set_text: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, *const c_char) -> i32>,
    ui_get_text: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, *mut c_char, u32) -> i32>,
    ui_set_value: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, f32) -> i32>,
    ui_get_value: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, *mut f32) -> i32>,
    ui_set_visible: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, u32) -> i32>,
    ui_set_enabled: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, u32) -> i32>,
    ui_pointer_over: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    // terrain ground queries: present only if `size` covers them
    terrain_height: Option<unsafe extern "C" fn(*mut c_void, f32, f32, *mut f32, *mut f32) -> u32>,
    terrain_raycast: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, f32, *mut RayHitRaw) -> u32>,
    // entity lookup, picking, angular velocity: present only if `size` covers them
    find_entity: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *mut ffi::IgnisEntity) -> i32>,
    find_entities: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *mut ffi::IgnisEntity, u32) -> u32>,
    entity_name: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut c_char, u32) -> u32>,
    screen_ray: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, f32, f32, u32, u32, *mut f32, *mut f32) -> i32>,
    physics_angular_velocity: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut f32) -> i32>,
    physics_set_angular_velocity: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32) -> i32>,
    // overlap queries: present only if `size` covers them
    physics_overlap_sphere: Option<unsafe extern "C" fn(*mut c_void, *const f32, f32, u32, *mut ffi::IgnisEntity, u32) -> u32>,
    physics_overlap_box: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *const f32, u32, *mut ffi::IgnisEntity, u32) -> u32>,
    // prefabs: present only if `size` covers it
    spawn_prefab: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *const Transform, *mut ffi::IgnisEntity, u32) -> u32>,
    // inverse kinematics: present only if `size` covers them
    ik_add_two_bone: Option<unsafe extern "C" fn(*mut c_void, *const IkTwoBoneRaw) -> u32>,
    ik_add_look_at: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32, *const f32, f32, f32) -> u32>,
    ik_set_target: Option<unsafe extern "C" fn(*mut c_void, u32, *const f32, *const f32, f32) -> i32>,
    ik_remove: Option<unsafe extern "C" fn(*mut c_void, u32) -> i32>,
    // navigation: present only if `size` covers them
    nav_find_path: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *const NavFilterRaw, *mut NavPointRaw, u32, *mut u32) -> u32>,
    nav_nearest_point: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *mut f32) -> u32>,
    nav_raycast: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *const NavFilterRaw, *mut f32, *mut f32, *mut f32) -> u32>,
    nav_random_point: Option<unsafe extern "C" fn(*mut c_void, *const f32, f32, u32, *mut f32) -> u32>,
    nav_move_to: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32) -> i32>,
    nav_stop: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity) -> i32>,
    nav_agent_info: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut NavAgentInfoRaw) -> u32>,
    nav_add_obstacle: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *const f32, u32) -> u32>,
    nav_remove_obstacle: Option<unsafe extern "C" fn(*mut c_void, u32) -> i32>,
    ai_bb_get: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, *mut AiValueRaw) -> u32>,
    ai_bb_set: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, *const AiValueRaw) -> i32>,
    ai_bb_erase: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char) -> i32>,
    ai_emit_sound: Option<unsafe extern "C" fn(*mut c_void, *const f32, f32, ffi::IgnisEntity) -> i32>,
    ai_agent_info: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut AiAgentInfoRaw) -> u32>,
    ai_set_tree: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const c_char, *const c_char) -> i32>,
    net_mode: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    net_stats: Option<unsafe extern "C" fn(*mut c_void, *mut NetStatsRaw) -> u32>,
    net_client_id: Option<unsafe extern "C" fn(*mut c_void) -> u32>,
    net_replicate: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32) -> i32>,
    net_id_of: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity) -> u32>,
    net_entity: Option<unsafe extern "C" fn(*mut c_void, u32) -> ffi::IgnisEntity>,
    net_owner: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity) -> u32>,
    net_rpc_on: Option<unsafe extern "C" fn(*mut c_void, *const c_char) -> i32>,
    net_rpc: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *const u8, u32, u32, u32) -> i32>,
    net_clients: Option<unsafe extern "C" fn(*mut c_void, *mut u32, u32) -> u32>,
    net_enable_prediction: Option<unsafe extern "C" fn(*mut c_void) -> i32>,
    net_input: Option<unsafe extern "C" fn(*mut c_void, *const u8, u32, f32) -> u32>,
    net_kick: Option<unsafe extern "C" fn(*mut c_void, u32) -> i32>,
    p2p_stats: Option<unsafe extern "C" fn(*mut c_void, *mut P2PStatsRaw) -> u32>,
    p2p_input: Option<unsafe extern "C" fn(*mut c_void, *const u8, u32) -> i32>,
    p2p_peer: Option<unsafe extern "C" fn(*mut c_void, u32, *mut P2PPeerRaw) -> u32>,
    p2p_world_checksum: Option<unsafe extern "C" fn(*mut c_void, *const *const c_char, u32) -> u64>,
    p2p_leave: Option<unsafe extern "C" fn(*mut c_void) -> i32>,
    p2p_start: Option<unsafe extern "C" fn(*mut c_void) -> i32>,
    sky_info: Option<unsafe extern "C" fn(*mut c_void, *mut SkyInfoRaw) -> u32>,
    sky_set_time: Option<unsafe extern "C" fn(*mut c_void, f32) -> i32>,
    sky_set_time_speed: Option<unsafe extern "C" fn(*mut c_void, f32) -> i32>,
    weather_set: Option<unsafe extern "C" fn(*mut c_void, *const c_char, f32) -> i32>,
    input_action: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *mut u32) -> u32>,
    input_key: Option<unsafe extern "C" fn(*mut c_void, *const c_char, *mut u32) -> u32>,
    clouds_get: Option<unsafe extern "C" fn(*mut c_void, *mut CloudSettings) -> u32>,
    clouds_set: Option<unsafe extern "C" fn(*mut c_void, *const CloudSettings) -> i32>,
    brush_spawn: Option<unsafe extern "C" fn(*mut c_void, u32, *const f32, *const f32, u32, *mut ffi::IgnisEntity, u32) -> u32>,
    brush_info: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut BrushInfo) -> u32>,
    brush_set_material: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, u32, u32) -> i32>,
    bsp_info: Option<unsafe extern "C" fn(*mut c_void, *mut BspInfo) -> u32>,
    bsp_locate: Option<unsafe extern "C" fn(*mut c_void, *const f32, *mut BspPointRaw) -> u32>,
    bsp_can_see: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32) -> u32>,
    bsp_box_visible: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *const f32) -> u32>,
    character_add: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, f32, f32, u32) -> i32>,
    character_move: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *const f32, u32, u32) -> i32>,
    character_info: Option<unsafe extern "C" fn(*mut c_void, ffi::IgnisEntity, *mut CharacterInfo) -> u32>,
    material_graph_load: Option<unsafe extern "C" fn(*mut c_void, *const c_char) -> u32>,
    material_set_graph: Option<unsafe extern "C" fn(*mut c_void, u32, u32) -> i32>,
    material_set_param: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char, *const f32) -> i32>,
    material_get_param: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char, *mut f32) -> u32>,
    material_set_texture: Option<unsafe extern "C" fn(*mut c_void, u32, *const c_char, *const c_char) -> i32>,
    gi_info: Option<unsafe extern "C" fn(*mut c_void, *mut GiInfo) -> u32>,
    gi_sample: Option<unsafe extern "C" fn(*mut c_void, *const f32, *const f32, *mut f32) -> u32>,
    gi_set_quality: Option<unsafe extern "C" fn(*mut c_void, u32) -> i32>,
    gi_reset: Option<unsafe extern "C" fn(*mut c_void) -> i32>,
}
#[repr(C)]
struct SkyInfoRaw {
    year: i32, month: u32, day: u32, hours: f32, sun_dir: [f32; 3], moon_dir: [f32; 3], sun_elevation: f32, moon_elevation: f32, moon_phase: f32,
    light: [f32; 3], night: u32, star_visibility: f32, cloud_coverage: f32, cloud_transmittance: f32, weather_progress: f32, wind: f32, weather: [c_char; 32],
}
/// The state of an input action or key this frame ([`Context::action`], [`Context::key`]).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ButtonState {
    /// Held now.
    pub held: bool,
    /// Went down this frame.
    pub pressed: bool,
    /// Went up this frame.
    pub released: bool,
}
impl ButtonState {
    fn from_flags(f: u32) -> Self { ButtonState { held: f & 1 != 0, pressed: f & 2 != 0, released: f & 4 != 0 } }
}

/// The clouds' settings ([`Context::clouds`], [`Context::set_clouds`]): the sky's `Clouds` component and `Sky.light_shafts`. While a `Weather`
/// component is on the sky the weather sets coverage, density and type; these are the component's own values, used without one.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct CloudSettings {
    /// 0 off, 1 flat layer (cheap), 2 volumetric.
    pub mode: u32,
    /// Volumetric samples: 0 low (32), 1 medium (48), 2 high (64), 3 epic (128).
    pub quality: u32,
    /// The clouds' own pass: 0 full, 1 half, 2 quarter size.
    pub resolution: u32,
    /// 1: blend each frame's clouds with the last ones.
    pub temporal: u32,
    /// 0 clear .. 1 overcast.
    pub coverage: f32,
    /// Multiple of a typical cumulus' extinction.
    pub density: f32,
    /// 0 stratus, 1 stratocumulus, 2 cumulus, 3 cumulonimbus (fractions blend).
    pub cloud_type: f32,
    /// Strength of the rays from the sun or moon, 0 off .. 1.
    pub light_shafts: f32,
}
// IgnisCloudSettings: four uint32_t, then four float
const _: () = assert!(std::mem::size_of::<CloudSettings>() == 32 && std::mem::offset_of!(CloudSettings, coverage) == 16);
/// Brush shapes for [`Context::brush_spawn`] (docs/BRUSHES.md, "Scripts").
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BrushShape { Box = 0, Wedge = 1, Cylinder = 2, Cone = 3, Stairs = 4 }
/// A brush ([`Context::brush_info`]).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct BrushInfo {
    /// Planes of the convex solid.
    pub faces: u32,
    /// 0 adds solid, 1 subtracts (carves the brushes before it in CSG order).
    pub op: u32,
    /// CSG order: lower first.
    pub order: u32,
    /// 1: its visible faces get a static collider.
    pub collide: u32,
    /// World bounds.
    pub min: [f32; 3],
    pub max: [f32; 3],
}
const _: () = assert!(std::mem::size_of::<BrushInfo>() == 40);
/// The BSP tree of the world's brushes ([`Context::bsp_info`]); built on first use and again whenever a brush changes.
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct BspInfo {
    pub leaves: u32,
    pub empty_leaves: u32,
    pub solid_leaves: u32,
    /// Between two empty leaves.
    pub portals: u32,
    /// Connected groups of empty leaves.
    pub areas: u32,
    /// Areas open to the space round the level (every leaf of one sees the whole area).
    pub leaked_areas: u32,
    /// The box the tree covers.
    pub min: [f32; 3],
    pub max: [f32; 3],
    /// Mean number of leaves an empty leaf can see (itself included).
    pub average_visible: f32,
    /// Time of the last build, in milliseconds.
    pub build_ms: f32,
}
const _: () = assert!(std::mem::size_of::<BspInfo>() == 56);
/// Lumina GI's state ([`Context::gi_info`]).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct GiInfo {
    /// Probes of every level, and those not inside geometry.
    pub probes: u32,
    pub active_probes: u32,
    /// Cascades in use.
    pub levels: u32,
    /// 0 low, 1 medium, 2 high, 3 epic.
    pub quality: u32,
    /// 1: rough reflections from the probes.
    pub reflections: u32,
    /// Triangles in the scene the probes trace.
    pub triangles: u32,
    /// Probe updates since the volume was made.
    pub probe_updates: u64,
    /// The last update's time (ms).
    pub last_ms: f32,
}
/// GI scalability ([`Context::gi_set_quality`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GiQuality {
    Low = 0,
    Medium = 1,
    High = 2,
    Epic = 3,
}
/// A character controller's state ([`Context::character_info`]).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct CharacterInfo {
    /// The feet.
    pub position: [f32; 3],
    /// Metres per second.
    pub velocity: [f32; 3],
    /// (0, 1, 0) while airborne.
    pub ground_normal: [f32; 3],
    /// 1 while standing on walkable ground.
    pub grounded: u32,
    /// View angles in radians.
    pub yaw: f32,
    pub pitch: f32,
}
const _: () = assert!(std::mem::size_of::<CharacterInfo>() == 48);
#[repr(C)]
#[derive(Default)]
struct BspPointRaw { leaf: i32, solid: u32, area: u32, visible_leaves: u32, leaked: u32 }
/// Where a point lies in the BSP tree ([`Context::bsp_locate`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BspPoint {
    pub leaf: u32,
    /// Inside solid space.
    pub solid: bool,
    /// Its area (`None` in solid space).
    pub area: Option<u32>,
    /// How many leaves it can see (0 in solid space).
    pub visible_leaves: u32,
    /// Its area is open to the outside.
    pub leaked: bool,
}
/// What the sky shows this frame ([`Context::sky`]).
#[derive(Clone, Debug, PartialEq)]
pub struct SkyInfo {
    pub year: i32,
    pub month: u32,
    pub day: u32,
    /// Local clock time, 0..24.
    pub hours: f32,
    /// Unit vector from the scene towards the sun.
    pub sun_dir: [f32; 3],
    pub moon_dir: [f32; 3],
    /// Degrees above the horizon (negative: below).
    pub sun_elevation: f32,
    pub moon_elevation: f32,
    /// Lit fraction of the moon's disc, 0..1.
    pub moon_phase: f32,
    /// The driven light at the ground (colour times intensity), before the clouds.
    pub light: [f32; 3],
    /// The moon drives the light (the sun is down).
    pub night: bool,
    /// 0 by day .. 1 at night.
    pub star_visibility: f32,
    /// 0 without clouds.
    pub cloud_coverage: f32,
    /// Share of the driven light that gets through the clouds above the world origin.
    pub cloud_transmittance: f32,
    /// The weather preset ("" without a `Weather` component) and how far the blend towards it has come (0..1).
    pub weather: String,
    pub weather_progress: f32,
    /// m/s the weather sets (0 without weather).
    pub wind: f32,
}
/// The built-in weather presets, for [`Context::set_weather`].
pub const WEATHER_PRESETS: [&str; 6] = ["clear", "fair", "cloudy", "overcast", "hazy", "storm"];
#[repr(C)] struct P2PStatsRaw { phase: u32, slot: u32, players: u32, joined: u32, frame: u32, confirmed: u32, desynced: u32, desync_frame: u32, desync_player: u32, stalled: u32, stall_seconds: f32, rtt: f32, seed: u64, rollbacks: u64, resimulated: u64 }
#[repr(C)] struct P2PPeerRaw { alive: u32, connected: u32, rtt: f32, loss: f32 }
/// Where a peer-to-peer lockstep match stands ([`Context::p2p_stats`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum P2PPhase { Connecting, Lobby, Running, Ended, Failed }
/// State of the lockstep match.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct P2PStats { pub phase: P2PPhase, pub slot: u32, pub players: u32, pub joined: u32, pub frame: u32, pub confirmed: u32, pub desynced: bool, pub desync_frame: u32, pub desync_player: u32,
                      pub stalled: bool, pub stall_seconds: f32, pub rtt: f32, pub seed: u64, pub rollbacks: u64, pub resimulated: u64 }
/// Another player of the match ([`Context::p2p_peer`]).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct P2PPeer { pub alive: bool, pub connected: bool, pub rtt: f32, pub loss: f32 }
/// One player's input for the frame being simulated ([`Script::p2p_step`]).
#[derive(Clone, Copy, Debug)]
pub struct P2PInput<'a> { /// False once the player has left the match.
    pub active: bool, pub data: &'a [u8] }
/// Match events handed to [`Script::p2p_event`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum P2PEvent {
    /// The match began: our slot and the number of players (the seed is in [`P2PStats`]).
    Started { slot: u32, players: u32 },
    /// A player left; `frame` is the first lockstep frame without them (the same on every peer).
    PlayerLeft { slot: u32, frame: u32 },
    /// A player joined the running match (late join); `frame` is the first lockstep frame with them. A joiner itself gets [`P2PEvent::Started`] and then its state through
    /// [`Script::p2p_load`](crate::Script).
    PlayerJoined { slot: u32, frame: u32 },
    /// A checksum mismatch: the simulations of this peer and `player` differ at `frame`.
    Desync { player: u32, frame: u32 },
    /// The match is over (we left, the host left, or we were removed).
    Ended,
    /// The session failed (could not join, lobby full, ...).
    Failed,
}

#[repr(C)] struct NetStatsRaw { mode: u32, connected: u32, client_id: u32, clients: u32, entities: u32, rtt: f32, loss: f32, bytes_in: f32, bytes_out: f32 }
/// What kind of multiplayer session the process runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NetMode { Offline, Server, Client }
/// State of the multiplayer session ([`Context::net_stats`]).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct NetStats { pub mode: NetMode, pub connected: bool, pub client_id: u32, pub clients: u32, pub entities: u32, pub rtt: f32, pub loss: f32, pub bytes_in: f32, pub bytes_out: f32 }
/// Session events handed to [`Script::net_event`].
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum NetEvent {
    /// Server: a client connected (its id).
    ClientConnected(u32),
    /// Server: a client left.
    ClientDisconnected(u32),
    /// Client: the server accepted us (our id).
    Joined(u32),
    /// Client: the connection to the server ended.
    Left,
    /// Client: a replicated entity appeared in our world.
    EntitySpawned(Entity),
    /// Client: a replicated entity is about to be removed from our world.
    EntityDespawned(Entity),
}
#[repr(C)] struct NavFilterRaw { include: u32, exclude: u32, cost: [f32; 8] }
#[repr(C)] struct NavPointRaw { p: [f32; 3], flag: u32, area: u32 }
#[repr(C)] #[derive(Clone, Copy)] struct AiValueRaw { ty: u32, number: f64, vec: [f32; 3], entity: ffi::IgnisEntity, text: [u8; 64] }
#[repr(C)] struct AiAgentInfoRaw { status: u32, visible: u32, has_target: u32, heard: u32, target: ffi::IgnisEntity, last_seen: [f32; 3], last_heard: [f32; 3], distance: f32, since_seen: f32 }
/// A blackboard value of an AI agent.
#[derive(Clone, Debug, PartialEq)]
pub enum BbValue { Bool(bool), Number(f64), Vec3([f32; 3]), Entity(Entity), Text(String) }
/// Result of an AI action (what [`Script::ai_action`] returns).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AiStatus { Failure = 0, Success = 1, Running = 2 }
/// What the behaviour tree of an agent is doing and what its perception reports ([`Context::ai_agent`]).
#[derive(Clone, Copy, Debug)]
pub struct AiAgentInfo { pub status: AiStatus, pub visible: bool, pub has_target: bool, pub heard: bool, pub target: Option<Entity>, pub last_seen: [f32; 3], pub last_heard: [f32; 3], pub distance: f32, pub since_seen: f32 }
/// Why an action is being called: a normal update, or the tree dropped it while it was running (clean up; the return value is ignored).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AiPhase { Update, Abort }
/// An `action` node of a behaviour tree that the engine does not implement, handed to [`Script::ai_action`].
#[derive(Clone, Debug)]
pub struct AiCall { pub name: String, pub args: AiArgs, pub agent: Entity, pub phase: AiPhase, pub first: bool, pub dt: f32, pub time: f64 }
#[repr(C)] struct NavAgentInfoRaw { state: u32, partial: u32, velocity: [f32; 3], remaining: f32, position: [f32; 3] }
/// Which areas a navigation query may use and what they cost. Area ids are 0..31 (0 = not walkable, 1 = ground); `cost[i]` scales the distance walked through area `i` (for `i < 8`).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct NavFilter { pub include: u32, pub exclude: u32, pub cost: [f32; 8] }
impl Default for NavFilter { fn default() -> Self { NavFilter { include: u32::MAX, exclude: 0, cost: [1.0; 8] } } }
/// What a point of a [`NavPath`] means for whoever walks it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NavPointKind { Walk, LinkStart, LinkEnd }
/// A corner of a navigation path. Between a `LinkStart` and the following `LinkEnd` the agent crosses an off-mesh link (a jump, a ladder) instead of walking.
#[derive(Clone, Copy, Debug)]
pub struct NavPoint { pub position: [f32; 3], pub kind: NavPointKind, pub area: u32 }
/// Result of [`Context::nav_path`]. `complete` is false when the goal is unreachable and the path only gets as near as it can.
#[derive(Clone, Debug)]
pub struct NavPath { pub points: Vec<NavPoint>, pub complete: bool }
impl NavPath {
    /// Length of the path in metres.
    pub fn length(&self) -> f32 { self.points.windows(2).map(|w| { let (a, b) = (w[0].position, w[1].position); ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt() }).sum() }
}
/// A navigation ray cast that was blocked: `t` is the fraction of the segment walked, `normal` the blocking wall's normal pointing back into the mesh.
#[derive(Clone, Copy, Debug)]
pub struct NavRayHit { pub t: f32, pub point: [f32; 3], pub normal: [f32; 3] }
/// What a `NavAgent` is doing (mirrors the C `state` field).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NavAgentState { Idle, Moving, Arrived, NoPath, OffMesh, Lost }
/// Output of [`Context::nav_agent`].
#[derive(Clone, Copy, Debug)]
pub struct NavAgentInfo { pub state: NavAgentState, pub partial: bool, pub velocity: [f32; 3], pub remaining: f32, pub position: [f32; 3] }
/// Handle of an obstacle made by [`Context::nav_add_obstacle_box`] / [`Context::nav_add_obstacle_cylinder`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct NavObstacleHandle(pub u32);
#[repr(C)] struct IkTwoBoneRaw { root: ffi::IgnisEntity, mid: ffi::IgnisEntity, end: ffi::IgnisEntity, target: [f32; 3], pole: [f32; 3], use_pole: u32, weight: f32 }
/// Handle of an inverse-kinematics constraint made by [`Context::ik_two_bone`] / [`Context::ik_look_at`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct IkHandle(pub u32);
#[repr(C)] struct UiEventRaw { canvas: ffi::IgnisEntity, kind: u32, value: f32, index: i32, node: [c_char; 48], text: [c_char; 96] }
/// What happened to a UI widget (mirrors the `IGNIS_UI_*` constants).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UiEventKind { Click, Toggled, SliderChanged, TextChanged, TextSubmitted, ListSelected, ListActivated, FocusGained, FocusLost, Cancel, Hover, Unhover, AnimationDone }
/// A UI event of the latest frame; see [`Context::ui_events`].
#[derive(Clone, Debug)]
pub struct UiEvent {
    /// The canvas entity the widget belongs to.
    pub canvas: Entity,
    pub kind: UiEventKind,
    /// The widget's `"name"` in the `.ui` asset ("" when it has none).
    pub node: String,
    /// Toggled: 0 / 1; SliderChanged: the value.
    pub value: f32,
    /// List events: the item index (else -1).
    pub index: i32,
    /// Text field events: the text.
    pub text: String,
}
/// Handle of a spawned particle effect (see [`Context::spawn_effect`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Effect(pub u32);
/// Handle of a playing sound (see [`Context::play_sound`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Voice(pub u32);
#[repr(C)] struct TriggerEventRaw { trigger: ffi::IgnisEntity, other: ffi::IgnisEntity, enter: u32 }
/// A body started (`enter`) or stopped overlapping a trigger collider; see [`Context::trigger_events`].
#[derive(Clone, Copy, Debug)]
pub struct TriggerEvent { pub trigger: Entity, pub other: Entity, pub enter: bool }
/// A joint between two bodies (or a body and the world: pass [`Entity::NONE`], then anchors and axes are world-space).
/// Anchors are local to each entity's origin and axes. Build with [`JointDesc::ball`] / [`hinge`](JointDesc::hinge) /
/// [`distance`](JointDesc::distance) / [`fixed`](JointDesc::fixed) and refine with the struct fields.
#[derive(Clone, Copy, Debug)] #[repr(C)]
pub struct JointDesc {
    pub kind: u32, pub a: Entity, pub b: Entity,
    pub anchor_a: [f32; 3], pub anchor_b: [f32; 3], pub axis_a: [f32; 3], pub axis_b: [f32; 3],
    pub limit_min: f32, pub limit_max: f32, pub motor_speed: f32, pub motor_torque: f32,
    pub rest_length: f32, pub frequency: f32, pub damping_ratio: f32, pub break_force: f32, pub collide_connected: u32,
}
impl JointDesc {
    fn base(kind: u32, a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3]) -> Self {
        Self { kind, a, b, anchor_a, anchor_b, axis_a: [0.0, 1.0, 0.0], axis_b: [0.0, 1.0, 0.0], limit_min: 0.0, limit_max: 0.0, motor_speed: 0.0, motor_torque: 0.0,
               rest_length: 0.0, frequency: 0.0, damping_ratio: 0.0, break_force: 0.0, collide_connected: 0 }
    }
    /// Ball-and-socket: the two anchor points coincide.
    pub fn ball(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3]) -> Self { Self::base(0, a, b, anchor_a, anchor_b) }
    /// Hinge about `axis` (given in each entity's local frame, or in world space for the world).
    pub fn hinge(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3], axis_a: [f32; 3], axis_b: [f32; 3]) -> Self {
        Self { axis_a, axis_b, ..Self::base(1, a, b, anchor_a, anchor_b) }
    }
    /// Keeps the anchors `length` apart (<= 0: as far apart as they start); `frequency > 0` makes it a spring.
    pub fn distance(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3], length: f32) -> Self { Self { rest_length: length, ..Self::base(2, a, b, anchor_a, anchor_b) } }
    /// Welds the two bodies at their current relative pose.
    pub fn fixed(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3]) -> Self { Self::base(3, a, b, anchor_a, anchor_b) }
    /// Slider (prismatic joint): `b` slides along `axis_a` (local to `a`, or world-space for the world) and cannot rotate relative to `a`.
    /// Limits (metres from the initial pose) and a motor ([`motor`](JointDesc::motor): m/s and the most force) act along the axis.
    pub fn slider(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3], axis_a: [f32; 3], axis_b: [f32; 3]) -> Self {
        Self { axis_a, axis_b, ..Self::base(4, a, b, anchor_a, anchor_b) }
    }
    /// Cone (ball-and-socket with a swing limit): the angle between `axis_a` and `axis_b` stays within `half_angle` radians.
    pub fn cone(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3], axis_a: [f32; 3], axis_b: [f32; 3], half_angle: f32) -> Self {
        Self { axis_a, axis_b, limit_max: half_angle, ..Self::base(5, a, b, anchor_a, anchor_b) }
    }
    /// Twist limit for a cone joint: rotation about the axis stays within `half_angle` radians of the initial pose.
    pub fn twist_limit(self, half_angle: f32) -> Self { Self { limit_min: half_angle, ..self } }
    /// Pulley: a rope of `lenA + ratio * lenB` (its initial length unless `.rest_length(..)` says otherwise) runs from `a` over the world point
    /// `pulley_a` and from `b` over `pulley_b`; it never pushes. A world-side body is not supported.
    pub fn pulley(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3], pulley_a: [f32; 3], pulley_b: [f32; 3], ratio: f32) -> Self {
        Self { axis_a: pulley_a, axis_b: pulley_b, limit_max: ratio, ..Self::base(6, a, b, anchor_a, anchor_b) }
    }
    /// Gear: `w_a . axis_a + ratio * w_b . axis_b = 0` (local axes; same-direction axes spin opposite ways, like meshed gears). Velocity-level, so the
    /// measured angle error is fed back, so the pair stays in mesh.
    pub fn gear(a: Entity, b: Entity, axis_a: [f32; 3], axis_b: [f32; 3], ratio: f32) -> Self {
        Self { axis_a, axis_b, limit_max: ratio, ..Self::base(7, a, b, [0.0; 3], [0.0; 3]) }
    }
    /// 6-DOF: per axis of `a`'s local frame, `linear` is the range of the anchor and `angular` the rotation range in radians from the initial pose.
    /// 0 locks the axis, a positive value limits it to +-value, a negative value leaves it free. `.spring(f, z)` adds a centering spring on every unlocked axis.
    pub fn six_dof(a: Entity, b: Entity, anchor_a: [f32; 3], anchor_b: [f32; 3], linear: [f32; 3], angular: [f32; 3]) -> Self {
        Self { axis_a: linear, axis_b: angular, ..Self::base(8, a, b, anchor_a, anchor_b) }
    }
    /// 6-DOF motor: drive `axis` (0-2 linear, 3-5 angular) at `speed` with at most `max` force/torque. (Uses `limit_min` as the axis index.)
    pub fn six_dof_motor(self, axis: u32, speed: f32, max: f32) -> Self { Self { limit_min: axis as f32, motor_speed: speed, motor_torque: max, ..self } }
    pub fn limits(self, min: f32, max: f32) -> Self { Self { limit_min: min, limit_max: max, ..self } }
    pub fn motor(self, speed: f32, torque: f32) -> Self { Self { motor_speed: speed, motor_torque: torque, ..self } }
    pub fn spring(self, frequency: f32, damping_ratio: f32) -> Self { Self { frequency, damping_ratio, ..self } }
    pub fn breaking(self, force: f32) -> Self { Self { break_force: force, ..self } }
    pub fn collide_connected(self) -> Self { Self { collide_connected: 1, ..self } }
}
/// Body kinds and shapes of a [`BodyDesc`].
pub struct BodyType; impl BodyType { pub const STATIC: u32 = 0; pub const DYNAMIC: u32 = 1; pub const KINEMATIC: u32 = 2; }
pub struct Shape; impl Shape { pub const BOX: u32 = 0; pub const SPHERE: u32 = 1; pub const CAPSULE: u32 = 2; }
/// A rigid body + collider. Sizes are in local units times the entity's scale (box: half extents, so the unit cube is 0.5; sphere: radius in `size[0]`).
#[derive(Clone, Copy, Debug)] #[repr(C)]
pub struct BodyDesc { pub kind: u32, pub shape: u32, pub mass: f32, pub restitution: f32, pub friction: f32, pub size: [f32; 3], pub offset: [f32; 3] }
impl BodyDesc {
    pub fn cube(half: f32) -> Self { Self { kind: BodyType::DYNAMIC, shape: Shape::BOX, mass: 1.0, restitution: 0.2, friction: 0.5, size: [half; 3], offset: [0.0; 3] } }
    pub fn sphere(radius: f32) -> Self { Self { shape: Shape::SPHERE, size: [radius, 0.0, 0.0], ..Self::cube(0.5) } }
    /// Capsule along the local Y axis: `radius`, and `half_length` of its cylindrical part (the primitive capsule is 0.5 / 0.5).
    pub fn capsule(radius: f32, half_length: f32) -> Self { Self { shape: Shape::CAPSULE, size: [radius, half_length, 0.0], ..Self::cube(0.5) } }
    pub fn fixed(self) -> Self { Self { kind: BodyType::STATIC, ..self } }
    pub fn kinematic(self) -> Self { Self { kind: BodyType::KINEMATIC, ..self } }
    pub fn mass(self, mass: f32) -> Self { Self { mass, ..self } }
    pub fn material(self, restitution: f32, friction: f32) -> Self { Self { restitution, friction, ..self } }
}
#[repr(C)] struct RayHitRaw { entity: ffi::IgnisEntity, distance: f32, point: [f32; 3], normal: [f32; 3] }
/// Result of [`Context::raycast`].
#[derive(Clone, Copy, Debug)]
pub struct RayHit { pub entity: Entity, pub distance: f32, pub point: [f32; 3], pub normal: [f32; 3] }
#[repr(C)]
struct RawContext {
    abi_version: u32, size: u32, api: *const ffi::Api, host: *const RawHost, world: *mut c_void, core: ffi::IgnisCore, camera: ffi::IgnisEntity,
    time: f64, dt: f32, frame: u64, input: Input, render: RenderSettings,
    pointer: Pointer,   // present only if `size` covers it
    post: PostSettings, // present only if `size` covers it
}

/// Everything a script sees each frame.
pub struct Context<'a> {
    raw: &'a mut RawContext,
    pub world: World,
    pub core: Core,
    pub camera: Entity,
    pub time: f64,
    pub dt: f32,
    pub frame: u64,
    pub input: Input,
    /// The mouse over the viewport (all zero when the host has none).
    pub pointer: Pointer,
    pub render: RenderSettings,
    /// Post-processing (exposure, grading, vignette, depth of field); changes apply to the next frame. Ignored by hosts that predate it.
    pub post: PostSettings,
}
impl Context<'_> {
    fn host(&self) -> &RawHost { unsafe { &*self.raw.host } }
    fn has_animation_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, model_count) } }
    fn has_graph_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_add_body) } }
    /// Number of animation clips of the glTF files loaded so far (`load_gltf` registers one per clip, in file order).
    pub fn animation_count(&self) -> u32 {
        let h = self.host();
        match h.animation_count { Some(f) if self.has_animation_api() => unsafe { f(h.user) }, _ => 0 }
    }
    pub fn animation_name(&self, index: u32) -> Option<String> {
        let h = self.host();
        let f = h.animation_name.filter(|_| self.has_animation_api())?;
        let p = unsafe { f(h.user, index) };
        if p.is_null() { None } else { Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()) }
    }
    /// Clip length in seconds (0 for a bad index).
    pub fn animation_duration(&self, index: u32) -> f32 {
        let h = self.host();
        match h.animation_duration { Some(f) if self.has_animation_api() => unsafe { f(h.user, index) }, _ => 0.0 }
    }
    /// Starts clip `index` from its beginning (a negative `speed` plays backwards from the end).
    pub fn play_animation(&mut self, index: u32, looping: bool, speed: f32) -> Result<(), Error> {
        let h = self.host();
        match h.animation_play { Some(f) if self.has_animation_api() => check(unsafe { f(h.user, index, looping as u32, speed) }), _ => Err(Error::InvalidArg) }
    }
    pub fn stop_animation(&mut self, index: u32) -> Result<(), Error> {
        let h = self.host();
        match h.animation_stop { Some(f) if self.has_animation_api() => check(unsafe { f(h.user, index) }), _ => Err(Error::InvalidArg) }
    }
    /// Number of animated glTF models loaded so far (the `model` index of the graph calls).
    pub fn model_count(&self) -> u32 {
        let h = self.host();
        match h.model_count { Some(f) if self.has_graph_api() => unsafe { f(h.user) }, _ => 0 }
    }
    /// Loads an animation graph (state machine, JSON) for `model` from a file; replaces any previous graph.
    pub fn graph_load(&mut self, model: u32, json_path: &str) -> Result<(), Error> {
        let p = CString::new(json_path).map_err(|_| Error::InvalidArg)?;
        let h = self.host();
        match h.graph_load { Some(f) if self.has_graph_api() => check(unsafe { f(h.user, model, p.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    /// Sets a float parameter of the model's graph (use 0.0 / 1.0 for bools).
    pub fn graph_set_float(&mut self, model: u32, name: &str, value: f32) -> Result<(), Error> {
        let p = CString::new(name).map_err(|_| Error::InvalidArg)?;
        let h = self.host();
        match h.graph_set_float { Some(f) if self.has_graph_api() => check(unsafe { f(h.user, model, p.as_ptr(), value) }), _ => Err(Error::InvalidArg) }
    }
    pub fn graph_set_bool(&mut self, model: u32, name: &str, value: bool) -> Result<(), Error> { self.graph_set_float(model, name, if value { 1.0 } else { 0.0 }) }
    /// Fires a trigger parameter (consumed by the next transition that tests it).
    pub fn graph_trigger(&mut self, model: u32, name: &str) -> Result<(), Error> {
        let p = CString::new(name).map_err(|_| Error::InvalidArg)?;
        let h = self.host();
        match h.graph_trigger { Some(f) if self.has_graph_api() => check(unsafe { f(h.user, model, p.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    /// Forces a crossfade to the named state.
    pub fn graph_crossfade(&mut self, model: u32, state: &str, seconds: f32) -> Result<(), Error> {
        let p = CString::new(state).map_err(|_| Error::InvalidArg)?;
        let h = self.host();
        match h.graph_crossfade { Some(f) if self.has_graph_api() => check(unsafe { f(h.user, model, p.as_ptr(), seconds) }), _ => Err(Error::InvalidArg) }
    }
    /// Name of the graph's current state.
    pub fn graph_state(&self, model: u32) -> Option<String> {
        let h = self.host();
        let f = h.graph_state.filter(|_| self.has_graph_api())?;
        let p = unsafe { f(h.user, model) };
        if p.is_null() { None } else { Some(unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()) }
    }
    fn has_physics_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_add_joint) } }
    /// Makes `e` (which needs a `Transform`) a collider / rigid body. The host simulates it from then on and writes its `Transform`.
    pub fn add_body(&mut self, e: Entity, d: &BodyDesc) -> Result<(), Error> {
        let h = self.host();
        match h.physics_add_body { Some(f) if self.has_physics_api() => check(unsafe { f(h.user, e.into(), d) }), _ => Err(Error::InvalidArg) }
    }
    pub fn set_gravity(&mut self, g: [f32; 3]) {
        let h = self.host();
        if let Some(f) = h.physics_set_gravity { if self.has_physics_api() { unsafe { f(h.user, g[0], g[1], g[2]) } } }
    }
    /// Instant velocity change of `impulse / mass` (dynamic bodies only).
    pub fn apply_impulse(&mut self, e: Entity, impulse: [f32; 3]) -> Result<(), Error> {
        let h = self.host();
        match h.physics_impulse { Some(f) if self.has_physics_api() => check(unsafe { f(h.user, e.into(), impulse.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    pub fn set_velocity(&mut self, e: Entity, v: [f32; 3]) -> Result<(), Error> {
        let h = self.host();
        match h.physics_set_velocity { Some(f) if self.has_physics_api() => check(unsafe { f(h.user, e.into(), v.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    pub fn velocity(&self, e: Entity) -> Option<[f32; 3]> {
        let h = self.host();
        let f = h.physics_velocity.filter(|_| self.has_physics_api())?;
        let mut v = [0.0f32; 3];
        if unsafe { f(h.user, e.into(), v.as_mut_ptr()) } == 0 { Some(v) } else { None }
    }
    /// Closest collider hit by the ray (`dir` need not be normalised).
    pub fn raycast(&self, origin: [f32; 3], dir: [f32; 3], max_distance: f32) -> Option<RayHit> {
        let h = self.host();
        let f = h.physics_raycast.filter(|_| self.has_physics_api())?;
        let mut r = RayHitRaw { entity: ffi::IgnisEntity { index: 0, generation: 0 }, distance: 0.0, point: [0.0; 3], normal: [0.0; 3] };
        if unsafe { f(h.user, origin.as_ptr(), dir.as_ptr(), max_distance, &mut r) } == 0 { return None; }
        Some(RayHit { entity: r.entity.into(), distance: r.distance, point: r.point, normal: r.normal })
    }
    fn has_joint_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_add_mesh) } }
    fn has_mesh_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_add_hull) } }
    fn has_hull_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_set_filter) } }
    fn has_filter_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, mesh_create) } }
    fn has_mesh_create(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_set_rolling_resistance) } }
    fn has_rolling_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, set_morph_weights) } }
    fn has_morph_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, audio_play) } }
    fn has_audio_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, vfx_spawn) } }
    fn has_vfx_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, ui_events) } }
    fn has_ui_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, terrain_height) } }
    fn has_terrain_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, find_entity) } }
    fn has_query_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, physics_overlap_sphere) } }
    fn has_overlap_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, spawn_prefab) } }
    fn has_prefab_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, ik_add_two_bone) } }
    fn has_ik_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, nav_find_path) } }
    fn has_nav_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, ai_bb_get) } }
    fn has_ai_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, net_mode) } }
    fn has_net_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, p2p_stats) } }
    fn has_p2p_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, sky_info) } }
    fn has_sky_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, input_action) } }
    fn has_input_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, clouds_get) } }
    fn has_cloud_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, brush_spawn) } }
    fn has_brush_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, character_add) } }
    fn has_character_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, material_graph_load) } }
    fn has_material_graph_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::offset_of!(RawHost, gi_info) } }
    fn has_gi_api(&self) -> bool { unsafe { (*self.raw.host).size as usize >= std::mem::size_of::<RawHost>() } }
    /// Lumina GI's state, or `None` without a GiVolume (or in a host that does not run GI).
    pub fn gi_info(&self) -> Option<GiInfo> {
        let h = self.host();
        let f = h.gi_info.filter(|_| self.has_gi_api())?;
        let mut out = GiInfo::default();
        if unsafe { f(h.user, &mut out) } == 0 { None } else { Some(out) }
    }
    /// The bounced light arriving at `p` on a surface facing `n` (rgb, irradiance / pi times the volume's intensity) and how much the probes
    /// cover `p` (0..1). `None` outside every level. Handy for "how lit is this spot": add the direct lights yourself if you need them.
    pub fn gi_sample(&self, p: [f32; 3], n: [f32; 3]) -> Option<([f32; 3], f32)> {
        let h = self.host();
        let f = h.gi_sample.filter(|_| self.has_gi_api())?;
        let mut out = [0.0f32; 4];
        if unsafe { f(h.user, p.as_ptr(), n.as_ptr(), out.as_mut_ptr()) } == 0 { None } else { Some(([out[0], out[1], out[2]], out[3])) }
    }
    /// Sets the GI scalability (rays, probe updates, levels, rough reflections).
    pub fn gi_set_quality(&mut self, quality: GiQuality) -> Result<(), Error> {
        let h = self.host();
        match h.gi_set_quality {
            Some(f) if self.has_gi_api() => check(unsafe { f(h.user, quality as u32) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// Forgets the probes: they are traced again from scratch (after a teleport far away, say).
    pub fn gi_reset(&mut self) -> Result<(), Error> {
        let h = self.host();
        match h.gi_reset {
            Some(f) if self.has_gi_api() => check(unsafe { f(h.user) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// The path from `start` to `end` over the navigation mesh (corner points, funnelled). `None` if the scene has no baked NavMesh volume or no polygon is near `start`. A goal the agent
    /// cannot reach gives a path to the nearest point with `complete == false`. `filter` chooses the areas it may use and what they cost (`None`: every area, with the volume's costs).
    pub fn nav_path(&self, start: [f32; 3], end: [f32; 3], filter: Option<&NavFilter>) -> Option<NavPath> {
        let h = self.host();
        let f = h.nav_find_path.filter(|_| self.has_nav_api())?;
        let raw = filter.map(|f| NavFilterRaw { include: f.include, exclude: f.exclude, cost: f.cost });
        let fp = raw.as_ref().map(|r| r as *const NavFilterRaw).unwrap_or(std::ptr::null());
        let mut pts: Vec<NavPointRaw> = (0..256).map(|_| NavPointRaw { p: [0.0; 3], flag: 0, area: 0 }).collect();
        let mut complete = 0u32;
        let n = unsafe { f(h.user, start.as_ptr(), end.as_ptr(), fp, pts.as_mut_ptr(), pts.len() as u32, &mut complete) } as usize;
        if n == 0 { return None; }
        let points = pts.into_iter().take(n).map(|p| NavPoint { position: p.p, kind: match p.flag { 1 => NavPointKind::LinkStart, 2 => NavPointKind::LinkEnd, _ => NavPointKind::Walk }, area: p.area }).collect();
        Some(NavPath { points, complete: complete != 0 })
    }
    /// The closest point of the navigation mesh to `p` within the half sizes `extent` (`None` = 2, 4, 2 metres).
    pub fn nav_nearest_point(&self, p: [f32; 3], extent: Option<[f32; 3]>) -> Option<[f32; 3]> {
        let h = self.host();
        let f = h.nav_nearest_point.filter(|_| self.has_nav_api())?;
        let e = extent.as_ref().map(|e| e.as_ptr()).unwrap_or(std::ptr::null());
        let mut out = [0.0f32; 3];
        (unsafe { f(h.user, p.as_ptr(), e, out.as_mut_ptr()) } != 0).then_some(out)
    }
    /// Walks the segment `start -> end` over the mesh surface; `Some` if it hits a wall or the edge of the mesh first (line-of-walk checks, cover finding), `None` if the way is clear
    /// (or there is no mesh).
    pub fn nav_raycast(&self, start: [f32; 3], end: [f32; 3], filter: Option<&NavFilter>) -> Option<NavRayHit> {
        let h = self.host();
        let f = h.nav_raycast.filter(|_| self.has_nav_api())?;
        let raw = filter.map(|f| NavFilterRaw { include: f.include, exclude: f.exclude, cost: f.cost });
        let fp = raw.as_ref().map(|r| r as *const NavFilterRaw).unwrap_or(std::ptr::null());
        let (mut t, mut point, mut normal) = (0.0f32, [0.0f32; 3], [0.0f32; 3]);
        (unsafe { f(h.user, start.as_ptr(), end.as_ptr(), fp, &mut t, point.as_mut_ptr(), normal.as_mut_ptr()) } != 0).then_some(NavRayHit { t, point, normal })
    }
    /// A random point of the mesh within `radius` of `center` (wandering, spawn points). `seed` varies the result between calls.
    pub fn nav_random_point(&self, center: [f32; 3], radius: f32, seed: u32) -> Option<[f32; 3]> {
        let h = self.host();
        let f = h.nav_random_point.filter(|_| self.has_nav_api())?;
        let mut out = [0.0f32; 3];
        (unsafe { f(h.user, center.as_ptr(), radius, seed, out.as_mut_ptr()) } != 0).then_some(out)
    }
    /// Sends an entity with a `NavAgent` component to `dest`: the host plans, walks, avoids other agents and moves its Transform. False if the entity is no agent.
    pub fn nav_move_to(&mut self, agent: Entity, dest: [f32; 3]) -> bool {
        let h = self.host();
        let Some(f) = h.nav_move_to.filter(|_| self.has_nav_api()) else { return false };
        unsafe { f(h.user, agent.into(), dest.as_ptr()) == 0 }
    }
    /// Makes an agent stand still.
    pub fn nav_stop(&mut self, agent: Entity) -> bool {
        let h = self.host();
        let Some(f) = h.nav_stop.filter(|_| self.has_nav_api()) else { return false };
        unsafe { f(h.user, agent.into()) == 0 }
    }
    /// What an agent is doing; `None` if the entity has no `NavAgent`.
    pub fn nav_agent(&self, agent: Entity) -> Option<NavAgentInfo> {
        let h = self.host();
        let f = h.nav_agent_info.filter(|_| self.has_nav_api())?;
        let mut raw = NavAgentInfoRaw { state: 0, partial: 0, velocity: [0.0; 3], remaining: 0.0, position: [0.0; 3] };
        if unsafe { f(h.user, agent.into(), &mut raw) } == 0 { return None; }
        let state = match raw.state { 1 => NavAgentState::Moving, 2 => NavAgentState::Arrived, 3 => NavAgentState::NoPath, 4 => NavAgentState::OffMesh, 5 => NavAgentState::Lost, _ => NavAgentState::Idle };
        Some(NavAgentInfo { state, partial: raw.partial != 0, velocity: raw.velocity, remaining: raw.remaining, position: raw.position })
    }
    /// Cuts a box out of the navigation mesh (a barricade, a closed door); `rotation` is a quaternion xyzw (`None` = axis aligned). Agents re-plan around it. Remove it with
    /// [`Context::nav_remove_obstacle`]. `None` if there is no mesh.
    pub fn nav_add_obstacle_box(&mut self, centre: [f32; 3], half: [f32; 3], rotation: Option<[f32; 4]>) -> Option<NavObstacleHandle> {
        let h = self.host();
        let f = h.nav_add_obstacle.filter(|_| self.has_nav_api())?;
        let r = rotation.as_ref().map(|r| r.as_ptr()).unwrap_or(std::ptr::null());
        match unsafe { f(h.user, centre.as_ptr(), half.as_ptr(), r, 0) } { 0 => None, id => Some(NavObstacleHandle(id)) }
    }
    /// Cuts a vertical cylinder (`radius`, `half_height`) out of the navigation mesh.
    pub fn nav_add_obstacle_cylinder(&mut self, centre: [f32; 3], radius: f32, half_height: f32) -> Option<NavObstacleHandle> {
        let h = self.host();
        let f = h.nav_add_obstacle.filter(|_| self.has_nav_api())?;
        let half = [radius, half_height, radius];
        match unsafe { f(h.user, centre.as_ptr(), half.as_ptr(), std::ptr::null(), 1) } { 0 => None, id => Some(NavObstacleHandle(id)) }
    }
    /// Removes an obstacle made by this context; false if the handle is unknown.
    pub fn nav_remove_obstacle(&mut self, handle: NavObstacleHandle) -> bool {
        let h = self.host();
        let Some(f) = h.nav_remove_obstacle.filter(|_| self.has_nav_api()) else { return false };
        unsafe { f(h.user, handle.0) == 0 }
    }
    /// A value of an AI agent's blackboard (what its tree and perception wrote, or what you set). `None` if the agent has no AIAgent yet, or the key is unset.
    pub fn ai_get(&self, agent: Entity, key: &str) -> Option<BbValue> {
        let h = self.host();
        let f = h.ai_bb_get.filter(|_| self.has_ai_api())?;
        let k = CString::new(key).ok()?;
        let mut raw = AiValueRaw { ty: 0, number: 0.0, vec: [0.0; 3], entity: ffi::IgnisEntity { index: u32::MAX, generation: 0 }, text: [0; 64] };
        if unsafe { f(h.user, agent.into(), k.as_ptr(), &mut raw) } == 0 { return None; }
        Some(match raw.ty {
            1 => BbValue::Bool(raw.number != 0.0),
            2 => BbValue::Number(raw.number),
            3 => BbValue::Vec3(raw.vec),
            4 => BbValue::Entity(raw.entity.into()),
            5 => { let n = raw.text.iter().position(|&c| c == 0).unwrap_or(raw.text.len()); BbValue::Text(String::from_utf8_lossy(&raw.text[..n]).into_owned()) }
            _ => return None,
        })
    }
    pub fn ai_get_f64(&self, agent: Entity, key: &str) -> Option<f64> { match self.ai_get(agent, key)? { BbValue::Number(n) => Some(n), BbValue::Bool(b) => Some(b as u8 as f64), _ => None } }
    pub fn ai_get_bool(&self, agent: Entity, key: &str) -> bool { matches!(self.ai_get(agent, key), Some(BbValue::Bool(true))) || matches!(self.ai_get(agent, key), Some(BbValue::Number(n)) if n != 0.0) }
    pub fn ai_get_vec3(&self, agent: Entity, key: &str) -> Option<[f32; 3]> { match self.ai_get(agent, key)? { BbValue::Vec3(v) => Some(v), _ => None } }
    /// Writes a blackboard value of an agent (the agent must have ticked once, so that it has a blackboard). Trees read it on their next tick.
    pub fn ai_set(&mut self, agent: Entity, key: &str, value: BbValue) -> bool {
        let h = self.host();
        let Some(f) = h.ai_bb_set.filter(|_| self.has_ai_api()) else { return false };
        let Ok(k) = CString::new(key) else { return false };
        let mut raw = AiValueRaw { ty: 0, number: 0.0, vec: [0.0; 3], entity: ffi::IgnisEntity { index: u32::MAX, generation: 0 }, text: [0; 64] };
        match value {
            BbValue::Bool(b) => { raw.ty = 1; raw.number = b as u8 as f64; }
            BbValue::Number(n) => { raw.ty = 2; raw.number = n; }
            BbValue::Vec3(v) => { raw.ty = 3; raw.vec = v; }
            BbValue::Entity(e) => { raw.ty = 4; raw.entity = e.into(); }
            BbValue::Text(t) => { raw.ty = 5; let n = t.len().min(63); raw.text[..n].copy_from_slice(&t.as_bytes()[..n]); }
        }
        unsafe { f(h.user, agent.into(), k.as_ptr(), &raw) == 0 }
    }
    pub fn ai_erase(&mut self, agent: Entity, key: &str) -> bool {
        let h = self.host();
        let Some(f) = h.ai_bb_erase.filter(|_| self.has_ai_api()) else { return false };
        let Ok(k) = CString::new(key) else { return false };
        unsafe { f(h.user, agent.into(), k.as_ptr()) == 0 }
    }
    /// Makes a noise: agents with an AIPerception within `loudness` metres (and their own hearing range) hear it. `source` never hears itself.
    pub fn ai_emit_sound(&mut self, pos: [f32; 3], loudness: f32, source: Option<Entity>) -> bool {
        let h = self.host();
        let Some(f) = h.ai_emit_sound.filter(|_| self.has_ai_api()) else { return false };
        let src = source.unwrap_or(Entity::NONE);
        unsafe { f(h.user, pos.as_ptr(), loudness, src.into()) == 0 }
    }
    /// The status of an agent's tree and what its AIPerception reports. `None` if the entity has no AIAgent.
    pub fn ai_agent(&self, agent: Entity) -> Option<AiAgentInfo> {
        let h = self.host();
        let f = h.ai_agent_info.filter(|_| self.has_ai_api())?;
        let mut r = AiAgentInfoRaw { status: 0, visible: 0, has_target: 0, heard: 0, target: ffi::IgnisEntity { index: u32::MAX, generation: 0 }, last_seen: [0.0; 3], last_heard: [0.0; 3], distance: 0.0, since_seen: -1.0 };
        if unsafe { f(h.user, agent.into(), &mut r) } == 0 { return None; }
        let t: Entity = r.target.into();
        Some(AiAgentInfo { status: match r.status { 1 => AiStatus::Success, 2 => AiStatus::Running, _ => AiStatus::Failure }, visible: r.visible != 0, has_target: r.has_target != 0, heard: r.heard != 0,
                           target: (t != Entity::NONE).then_some(t), last_seen: r.last_seen, last_heard: r.last_heard, distance: r.distance, since_seen: r.since_seen })
    }
    /// Switches an agent to the tree `tree` (of the document `file`, `None` = keep its document).
    pub fn ai_set_tree(&mut self, agent: Entity, file: Option<&str>, tree: &str) -> bool {
        let h = self.host();
        let Some(f) = h.ai_set_tree.filter(|_| self.has_ai_api()) else { return false };
        let (Ok(t), Ok(fl)) = (CString::new(tree), CString::new(file.unwrap_or(""))) else { return false };
        unsafe { f(h.user, agent.into(), if file.is_some() { fl.as_ptr() } else { std::ptr::null() }, t.as_ptr()) == 0 }
    }
    // ---- multiplayer ----
    /// Whether this process is a server, a client or offline.
    pub fn net_mode(&self) -> NetMode {
        let h = self.host();
        match h.net_mode.filter(|_| self.has_net_api()).map(|f| unsafe { f(h.user) }) { Some(1) => NetMode::Server, Some(2) => NetMode::Client, _ => NetMode::Offline }
    }
    /// Connection and traffic figures of the session; `None` offline.
    pub fn net_stats(&self) -> Option<NetStats> {
        let h = self.host();
        let f = h.net_stats.filter(|_| self.has_net_api())?;
        let mut r = NetStatsRaw { mode: 0, connected: 0, client_id: 0, clients: 0, entities: 0, rtt: 0.0, loss: 0.0, bytes_in: 0.0, bytes_out: 0.0 };
        if unsafe { f(h.user, &mut r) } == 0 { return None; }
        Some(NetStats { mode: if r.mode == 1 { NetMode::Server } else { NetMode::Client }, connected: r.connected != 0, client_id: r.client_id, clients: r.clients, entities: r.entities, rtt: r.rtt, loss: r.loss, bytes_in: r.bytes_in, bytes_out: r.bytes_out })
    }
    /// Our id on the server (what `NetIdentity.owner` holds for our entities); 0 on the server or offline.
    pub fn net_client_id(&self) -> u32 { let h = self.host(); h.net_client_id.filter(|_| self.has_net_api()).map_or(0, |f| unsafe { f(h.user) }) }
    /// Server: replicates `e` to the clients (adds a `NetIdentity`), owned by the client `owner` (0 = the server).
    pub fn net_replicate(&mut self, e: Entity, owner: u32) -> bool {
        let h = self.host();
        h.net_replicate.filter(|_| self.has_net_api()).is_some_and(|f| unsafe { f(h.user, e.into(), owner) } == 0)
    }
    /// The network id of a replicated entity (0 if it is not replicated).
    pub fn net_id_of(&self, e: Entity) -> u32 { let h = self.host(); h.net_id_of.filter(|_| self.has_net_api()).map_or(0, |f| unsafe { f(h.user, e.into()) }) }
    /// The local entity with the network id `id`, if it exists here.
    pub fn net_entity(&self, id: u32) -> Option<Entity> {
        let h = self.host();
        let f = h.net_entity.filter(|_| self.has_net_api())?;
        let e = unsafe { f(h.user, id) };
        if e.index == u32::MAX { None } else { Some(e.into()) }
    }
    /// The client that owns a replicated entity (0 = the server / not replicated).
    pub fn net_owner(&self, e: Entity) -> u32 { let h = self.host(); h.net_owner.filter(|_| self.has_net_api()).map_or(0, |f| unsafe { f(h.user, e.into()) }) }
    /// Receives the calls named `name` in [`Script::net_rpc`]. Register in `start` (hot reload runs it again).
    pub fn net_rpc_on(&mut self, name: &str) -> bool {
        let h = self.host();
        let Some(f) = h.net_rpc_on.filter(|_| self.has_net_api()) else { return false };
        let Ok(n) = CString::new(name) else { return false };
        unsafe { f(h.user, n.as_ptr()) == 0 }
    }
    /// Calls the RPC `name` on the other side. A client calls the server (`target` is ignored); the server calls the client `target`, or every client when `target` is 0.
    /// `reliable = false` sends one unreliable datagram (it may be lost; the payload must then fit a datagram).
    pub fn net_rpc(&mut self, name: &str, data: &[u8], target: u32, reliable: bool) -> bool {
        let h = self.host();
        let Some(f) = h.net_rpc.filter(|_| self.has_net_api()) else { return false };
        let Ok(n) = CString::new(name) else { return false };
        unsafe { f(h.user, n.as_ptr(), data.as_ptr(), data.len() as u32, target, reliable as u32) == 0 }
    }
    /// The ids of the connected clients (server only).
    pub fn net_clients(&self) -> Vec<u32> {
        let h = self.host();
        let Some(f) = h.net_clients.filter(|_| self.has_net_api()) else { return Vec::new() };
        let mut ids = vec![0u32; 64];
        let n = unsafe { f(h.user, ids.as_mut_ptr(), ids.len() as u32) } as usize;
        ids.truncate(n.min(64));
        ids
    }
    /// Server: disconnects a client.
    pub fn net_kick(&mut self, client: u32) -> bool { let h = self.host(); h.net_kick.filter(|_| self.has_net_api()).is_some_and(|f| unsafe { f(h.user, client) } == 0) }
    /// Turns on client-side prediction: [`Script::net_step`] then runs for every input (on the server, authoritative; on the client, predicted and replayed after each correction).
    /// Call it once in `start`, on both sides; the replication rules must mark the components the step changes as `predicted`.
    pub fn net_enable_prediction(&mut self) -> bool { let h = self.host(); h.net_enable_prediction.filter(|_| self.has_net_api()).is_some_and(|f| unsafe { f(h.user) } == 0) }
    /// Client: applies one input command to our entity right now (through [`Script::net_step`]) and sends it to the server. Returns its sequence number (0 = not accepted).
    pub fn net_input(&mut self, input: &[u8], dt: f32) -> u32 {
        let h = self.host();
        h.net_input.filter(|_| self.has_net_api()).map_or(0, |f| unsafe { f(h.user, input.as_ptr(), input.len() as u32, dt) })
    }
    /// The state of the peer-to-peer lockstep match, `None` when the process runs none.
    pub fn p2p_stats(&self) -> Option<P2PStats> {
        let h = self.host();
        let f = h.p2p_stats.filter(|_| self.has_p2p_api())?;
        let mut r = P2PStatsRaw { phase: 0, slot: 0, players: 0, joined: 0, frame: 0, confirmed: 0, desynced: 0, desync_frame: 0, desync_player: 0, stalled: 0, stall_seconds: 0.0, rtt: 0.0, seed: 0, rollbacks: 0, resimulated: 0 };
        if unsafe { f(h.user, &mut r) } == 0 { return None; }
        let phase = match r.phase { 1 => P2PPhase::Connecting, 2 => P2PPhase::Lobby, 3 => P2PPhase::Running, 4 => P2PPhase::Ended, _ => P2PPhase::Failed };
        Some(P2PStats { phase, slot: r.slot, players: r.players, joined: r.joined, frame: r.frame, confirmed: r.confirmed, desynced: r.desynced != 0, desync_frame: r.desync_frame, desync_player: r.desync_player,
                        stalled: r.stalled != 0, stall_seconds: r.stall_seconds, rtt: r.rtt, seed: r.seed, rollbacks: r.rollbacks, resimulated: r.resimulated })
    }
    /// Sets this peer's input (at most 64 bytes) for the lockstep frame it samples next. Call it every frame; the match sends it and hands it, with everyone else's, to [`Script::p2p_step`].
    pub fn p2p_input(&mut self, data: &[u8]) -> bool {
        let h = self.host();
        h.p2p_input.filter(|_| self.has_p2p_api()).is_some_and(|f| unsafe { f(h.user, data.as_ptr(), data.len() as u32) } == 0)
    }
    /// Another player of the match (`None` for an invalid slot or without a match).
    pub fn p2p_peer(&self, slot: u32) -> Option<P2PPeer> {
        let h = self.host();
        let f = h.p2p_peer.filter(|_| self.has_p2p_api())?;
        let mut r = P2PPeerRaw { alive: 0, connected: 0, rtt: 0.0, loss: 0.0 };
        if unsafe { f(h.user, slot, &mut r) } == 0 { return None; }
        Some(P2PPeer { alive: r.alive != 0, connected: r.connected != 0, rtt: r.rtt, loss: r.loss })
    }
    /// A checksum of the named components over every entity (for [`Script::p2p_checksum`] when the simulation lives in the ECS). Components without a scene schema are ignored.
    pub fn p2p_world_checksum(&self, components: &[&str]) -> u64 {
        let h = self.host();
        let Some(f) = h.p2p_world_checksum.filter(|_| self.has_p2p_api()) else { return 0 };
        let owned: Vec<CString> = components.iter().filter_map(|c| CString::new(*c).ok()).collect();
        let ptrs: Vec<*const c_char> = owned.iter().map(|c| c.as_ptr()).collect();
        unsafe { f(h.user, ptrs.as_ptr(), ptrs.len() as u32) }
    }
    /// Leaves the match (the others carry on without us).
    pub fn p2p_leave(&mut self) -> bool { let h = self.host(); h.p2p_leave.filter(|_| self.has_p2p_api()).is_some_and(|f| unsafe { f(h.user) } == 0) }
    /// Lobby host with automatic start off: starts the match once everybody is connected (false if not yet).
    pub fn p2p_start(&mut self) -> bool { let h = self.host(); h.p2p_start.filter(|_| self.has_p2p_api()).is_some_and(|f| unsafe { f(h.user) } == 0) }
    /// A two-bone inverse-kinematics constraint (arm / leg): after animation every frame, `end` is brought to the world-space `target` by rotating `root` and `mid`
    /// (`mid` must descend from `root`, `end` from `mid`). `pole` is a world point the `mid` joint bends toward. `weight` is 0..1. The constraint is solved after the
    /// animated pose is written, so call [`Context::ik_set_target`] every frame to keep it moving. `None` if the host has no IK or an entity is dead.
    pub fn ik_two_bone(&mut self, root: Entity, mid: Entity, end: Entity, target: [f32; 3], pole: Option<[f32; 3]>, weight: f32) -> Option<IkHandle> {
        let h = self.host();
        let f = h.ik_add_two_bone.filter(|_| self.has_ik_api())?;
        let c = IkTwoBoneRaw { root: root.into(), mid: mid.into(), end: end.into(), target, pole: pole.unwrap_or([0.0; 3]), use_pole: pole.is_some() as u32, weight };
        match unsafe { f(h.user, &c) } { 0 => None, id => Some(IkHandle(id)) }
    }
    /// A look-at constraint: turns `joint` so its local `axis` (`None` = -Z, the camera forward) points at `target`, by at most `max_angle` radians (0 = unlimited).
    pub fn ik_look_at(&mut self, joint: Entity, target: [f32; 3], axis: Option<[f32; 3]>, weight: f32, max_angle: f32) -> Option<IkHandle> {
        let h = self.host();
        let f = h.ik_add_look_at.filter(|_| self.has_ik_api())?;
        let a = axis.as_ref().map(|a| a.as_ptr()).unwrap_or(std::ptr::null());
        match unsafe { f(h.user, joint.into(), target.as_ptr(), a, weight, max_angle) } { 0 => None, id => Some(IkHandle(id)) }
    }
    /// Moves a constraint's target (and its pole, if given); `weight` of `None` keeps the weight. False if the handle is unknown.
    pub fn ik_set_target(&mut self, handle: IkHandle, target: [f32; 3], pole: Option<[f32; 3]>, weight: Option<f32>) -> bool {
        let h = self.host();
        let Some(f) = h.ik_set_target.filter(|_| self.has_ik_api()) else { return false };
        let p = pole.as_ref().map(|p| p.as_ptr()).unwrap_or(std::ptr::null());
        unsafe { f(h.user, handle.0, target.as_ptr(), p, weight.unwrap_or(-1.0)) == 0 }
    }
    /// Removes a constraint (the pose it left is replaced by the animation next frame).
    pub fn ik_remove(&mut self, handle: IkHandle) -> bool {
        let h = self.host();
        let Some(f) = h.ik_remove.filter(|_| self.has_ik_api()) else { return false };
        unsafe { f(h.user, handle.0) == 0 }
    }
    /// Spawns a prefab file (`*.prefab`, made by the editor) with its root at `root` (`None` = identity). Returns the created entities, the root first; empty on failure (the
    /// host logs why). Built-in cube / sphere / plane meshes map to the host's primitives; meshes of imported glTF files come out cleared, so give those entities a mesh yourself.
    pub fn spawn_prefab(&mut self, path: &str, root: Option<Transform>, max: usize) -> Vec<Entity> {
        let h = self.host();
        let (Some(f), Ok(c)) = (h.spawn_prefab.filter(|_| self.has_prefab_api()), CString::new(path)) else { return Vec::new() };
        let mut out = vec![ffi::IgnisEntity { index: 0, generation: 0 }; max];
        let r = root.as_ref().map(|t| t as *const Transform).unwrap_or(std::ptr::null());
        let n = unsafe { f(h.user, c.as_ptr(), r, out.as_mut_ptr(), max as u32) } as usize;
        out.into_iter().take(n.min(max)).map(Entity::from).collect()
    }
    /// The entities whose colliders touch a sphere (world `center`, `radius`), among the colliders whose layer is in `layer_mask` (`u32::MAX` = all); triggers are not reported.
    pub fn overlap_sphere(&self, center: [f32; 3], radius: f32, layer_mask: u32, max: usize) -> Vec<Entity> {
        let h = self.host();
        let Some(f) = h.physics_overlap_sphere.filter(|_| self.has_overlap_api()) else { return Vec::new() };
        let mut out = vec![ffi::IgnisEntity { index: 0, generation: 0 }; max];
        let n = unsafe { f(h.user, center.as_ptr(), radius, layer_mask, out.as_mut_ptr(), max as u32) } as usize;
        out.into_iter().take(n.min(max)).map(Entity::from).collect()
    }
    /// The same for a box: world `center`, `half` extents, `rotation` as a quaternion `[x, y, z, w]` (`None` = axis aligned).
    pub fn overlap_box(&self, center: [f32; 3], half: [f32; 3], rotation: Option<[f32; 4]>, layer_mask: u32, max: usize) -> Vec<Entity> {
        let h = self.host();
        let Some(f) = h.physics_overlap_box.filter(|_| self.has_overlap_api()) else { return Vec::new() };
        let mut out = vec![ffi::IgnisEntity { index: 0, generation: 0 }; max];
        let r = rotation.as_ref().map(|r| r.as_ptr()).unwrap_or(std::ptr::null());
        let n = unsafe { f(h.user, center.as_ptr(), half.as_ptr(), r, layer_mask, out.as_mut_ptr(), max as u32) } as usize;
        out.into_iter().take(n.min(max)).map(Entity::from).collect()
    }
    // ---- entity lookup and picking ----
    /// The first entity (in creation order) whose `Name` is exactly `name`.
    pub fn find_entity(&self, name: &str) -> Option<Entity> {
        let h = self.host();
        let f = h.find_entity.filter(|_| self.has_query_api())?;
        let c = CString::new(name).ok()?;
        let mut e = ffi::IgnisEntity { index: 0, generation: 0 };
        if unsafe { f(h.user, c.as_ptr(), &mut e) } == 0 { Some(e.into()) } else { None }
    }
    /// Up to `max` entities whose `Name` starts with `prefix` (empty = every named entity), in creation order.
    pub fn find_entities(&self, prefix: &str, max: usize) -> Vec<Entity> {
        let h = self.host();
        let (Some(f), Ok(c)) = (h.find_entities.filter(|_| self.has_query_api()), CString::new(prefix)) else { return Vec::new() };
        let mut out = vec![ffi::IgnisEntity { index: 0, generation: 0 }; max];
        let n = unsafe { f(h.user, c.as_ptr(), out.as_mut_ptr(), max as u32) } as usize;
        out.into_iter().take(n.min(max)).map(Entity::from).collect()
    }
    /// The entity's `Name` (`None` when it has none or is gone).
    pub fn entity_name(&self, e: Entity) -> Option<String> {
        let h = self.host();
        let f = h.entity_name.filter(|_| self.has_query_api())?;
        let mut buf = [0 as c_char; 64];
        let len = unsafe { f(h.user, e.into(), buf.as_mut_ptr(), buf.len() as u32) };
        if len == 0 { None } else { Some(unsafe { CStr::from_ptr(buf.as_ptr()) }.to_string_lossy().into_owned()) }
    }
    /// The world-space ray (origin, unit direction) through viewport pixel (x, y) of the `camera` entity for a `viewport` of that many pixels.
    pub fn screen_ray(&self, camera: Entity, x: f32, y: f32, viewport: (u32, u32)) -> Option<([f32; 3], [f32; 3])> {
        let h = self.host();
        let f = h.screen_ray.filter(|_| self.has_query_api())?;
        let (mut o, mut d) = ([0.0f32; 3], [0.0f32; 3]);
        if unsafe { f(h.user, camera.into(), x, y, viewport.0, viewport.1, o.as_mut_ptr(), d.as_mut_ptr()) } == 0 { Some((o, d)) } else { None }
    }
    /// The ray under the pointer from the host's camera; `None` when the pointer is not over the viewport (or there is no viewport size).
    pub fn pointer_ray(&self) -> Option<([f32; 3], [f32; 3])> {
        let p = &self.pointer;
        if !p.inside() || p.viewport_w == 0 || p.viewport_h == 0 { return None; }
        self.screen_ray(self.camera, p.x, p.y, (p.viewport_w, p.viewport_h))
    }
    pub fn angular_velocity(&self, e: Entity) -> Option<[f32; 3]> {
        let h = self.host();
        let f = h.physics_angular_velocity.filter(|_| self.has_query_api())?;
        let mut v = [0.0f32; 3];
        if unsafe { f(h.user, e.into(), v.as_mut_ptr()) } == 0 { Some(v) } else { None }
    }
    pub fn set_angular_velocity(&mut self, e: Entity, w: [f32; 3]) -> Result<(), Error> {
        let h = self.host();
        match h.physics_set_angular_velocity { Some(f) if self.has_query_api() => check(unsafe { f(h.user, e.into(), w.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    /// Registers a triangle mesh (positions, triangle index list) for collisions and returns its id. Meshes are for static geometry.
    pub fn add_mesh(&mut self, positions: &[[f32; 3]], indices: &[u32]) -> Result<u32, Error> {
        let h = self.host();
        let f = match h.physics_add_mesh { Some(f) if self.has_mesh_api() => f, _ => return Err(Error::InvalidArg) };
        let mut id = 0u32;
        check(unsafe { f(h.user, positions.as_ptr() as *const f32, positions.len() as u32, indices.as_ptr(), (indices.len() / 3) as u32, &mut id) })?;
        Ok(id)
    }
    /// Makes `e` (which needs a `Transform`; its scale applies) a static collider using mesh `mesh`.
    pub fn add_mesh_body(&mut self, e: Entity, mesh: u32, friction: f32, restitution: f32) -> Result<(), Error> {
        let h = self.host();
        match h.physics_add_mesh_body { Some(f) if self.has_mesh_api() => check(unsafe { f(h.user, e.into(), mesh, friction, restitution) }), _ => Err(Error::InvalidArg) }
    }
    /// While enabled, [`load_gltf`](Self::load_gltf) also adds one static triangle-mesh collider for the model's meshes.
    pub fn collide_gltf(&mut self, enable: bool) {
        let h = self.host();
        if let Some(f) = h.physics_collide_gltf { if self.has_mesh_api() { unsafe { f(h.user, enable as u32) } } }
    }
    /// Registers a convex hull of a point cloud (keep it to a few dozen vertices) and returns its id. Fails if the points are flat or collinear.
    pub fn add_hull(&mut self, positions: &[[f32; 3]]) -> Result<u32, Error> {
        let h = self.host();
        let f = match h.physics_add_hull { Some(f) if self.has_hull_api() => f, _ => return Err(Error::InvalidArg) };
        let mut id = 0u32;
        check(unsafe { f(h.user, positions.as_ptr() as *const f32, positions.len() as u32, &mut id) })?;
        Ok(id)
    }
    /// Makes `e` (which needs a `Transform`; its scale applies) a body with the convex hull `hull`. Use `BodyType::DYNAMIC` for a moving body: mass,
    /// centre of mass and inertia come from the hull's volume.
    pub fn add_hull_body(&mut self, e: Entity, hull: u32, kind: u32, mass: f32, friction: f32, restitution: f32) -> Result<(), Error> {
        let h = self.host();
        match h.physics_add_hull_body { Some(f) if self.has_hull_api() => check(unsafe { f(h.user, e.into(), hull, kind, mass, friction, restitution) }), _ => Err(Error::InvalidArg) }
    }
    /// Continuous collision detection for a body: a fast "bullet" cannot tunnel through thin geometry. Costs a little more per step.
    pub fn set_ccd(&mut self, e: Entity, enable: bool) -> Result<(), Error> {
        let h = self.host();
        match h.physics_set_ccd { Some(f) if self.has_hull_api() => check(unsafe { f(h.user, e.into(), enable as u32) }), _ => Err(Error::InvalidArg) }
    }
    /// Rolling resistance of a body, in metres: contacts resist rolling and pivoting with a torque of this times the normal force (0 = free rolling).
    pub fn set_rolling_resistance(&mut self, e: Entity, resistance: f32) -> Result<(), Error> {
        let h = self.host();
        match h.physics_set_rolling_resistance { Some(f) if self.has_rolling_api() => check(unsafe { f(h.user, e.into(), resistance) }), _ => Err(Error::InvalidArg) }
    }
    /// Creates a flat-shaded render mesh from positions and a triangle index list (material comes from `spawn_mesh`); `None` if the host lacks it.
    pub fn create_mesh(&mut self, positions: &[[f32; 3]], indices: &[u32]) -> Option<u32> {
        let h = self.host();
        let f = h.mesh_create.filter(|_| self.has_mesh_create())?;
        let id = unsafe { f(h.user, positions.as_ptr() as *const f32, positions.len() as u32, indices.as_ptr(), (indices.len() / 3) as u32) };
        if id == u32::MAX { None } else { Some(id) }
    }
    /// Collision filtering: `e` (which needs a collider) belongs to the layers in `layer` and collides only with bodies whose layer is in `mask`
    /// (and whose mask contains `e`'s layer). The default is layer 1, mask all.
    pub fn set_collision_filter(&mut self, e: Entity, layer: u32, mask: u32) -> Result<(), Error> {
        let h = self.host();
        match h.physics_set_filter { Some(f) if self.has_filter_api() => check(unsafe { f(h.user, e.into(), layer, mask) }), _ => Err(Error::InvalidArg) }
    }
    /// Turns a collider into a trigger (sensor): nothing collides with it, but [`trigger_events`](Self::trigger_events) reports what enters and leaves.
    pub fn set_trigger(&mut self, e: Entity, enable: bool) -> Result<(), Error> {
        let h = self.host();
        match h.physics_set_trigger { Some(f) if self.has_filter_api() => check(unsafe { f(h.user, e.into(), enable as u32) }), _ => Err(Error::InvalidArg) }
    }
    /// Enter / exit events of triggers from the latest physics step (the previous frame's, since the host steps physics after `update`).
    pub fn trigger_events(&self) -> Vec<TriggerEvent> {
        let h = self.host();
        let f = match h.physics_trigger_events { Some(f) if self.has_filter_api() => f, _ => return Vec::new() };
        let mut buf: Vec<TriggerEventRaw> = (0..256).map(|_| TriggerEventRaw { trigger: ffi::IgnisEntity { index: 0, generation: 0 }, other: ffi::IgnisEntity { index: 0, generation: 0 }, enter: 0 }).collect();
        let n = unsafe { f(h.user, buf.as_mut_ptr(), buf.len() as u32) } as usize;
        buf.iter().take(n).map(|r| TriggerEvent { trigger: r.trigger.into(), other: r.other.into(), enter: r.enter != 0 }).collect()
    }
    /// Like [`raycast`](Self::raycast) but only colliders whose layer is in `layer_mask` count.
    pub fn raycast_mask(&self, origin: [f32; 3], dir: [f32; 3], max_distance: f32, layer_mask: u32) -> Option<RayHit> {
        let h = self.host();
        let f = h.physics_raycast_mask.filter(|_| self.has_filter_api())?;
        let mut r = RayHitRaw { entity: ffi::IgnisEntity { index: 0, generation: 0 }, distance: 0.0, point: [0.0; 3], normal: [0.0; 3] };
        if unsafe { f(h.user, origin.as_ptr(), dir.as_ptr(), max_distance, layer_mask, &mut r) } == 0 { return None; }
        Some(RayHit { entity: r.entity.into(), distance: r.distance, point: r.point, normal: r.normal })
    }
    /// Splits a closed triangle mesh into convex hulls (a compound shape, accurate to about 1/`resolution` of its longest side; 0 = defaults) and
    /// returns `(compound id, number of parts)`. Use [`add_compound_body`](Self::add_compound_body) to give an entity that shape: concave bodies can be dynamic.
    pub fn add_decomposition(&mut self, positions: &[[f32; 3]], indices: &[u32], resolution: u32, max_hulls: u32) -> Result<(u32, u32), Error> {
        let h = self.host();
        let f = match h.physics_add_decomposition { Some(f) if self.has_filter_api() => f, _ => return Err(Error::InvalidArg) };
        let (mut id, mut parts) = (0u32, 0u32);
        check(unsafe { f(h.user, positions.as_ptr() as *const f32, positions.len() as u32, indices.as_ptr(), (indices.len() / 3) as u32, resolution, max_hulls, &mut id, &mut parts) })?;
        Ok((id, parts))
    }
    /// Makes `e` (which needs a `Transform`; its scale applies) a body with the compound shape `compound`.
    pub fn add_compound_body(&mut self, e: Entity, compound: u32, kind: u32, mass: f32, friction: f32, restitution: f32) -> Result<(), Error> {
        let h = self.host();
        match h.physics_add_compound_body { Some(f) if self.has_filter_api() => check(unsafe { f(h.user, e.into(), compound, kind, mass, friction, restitution) }), _ => Err(Error::InvalidArg) }
    }
    /// Creates a joint (an entity of its own: `ctx.world.despawn(joint)` removes it). Both endpoints need colliders ([`add_body`](Self::add_body)).
    pub fn add_joint(&mut self, d: &JointDesc) -> Result<Entity, Error> {
        let h = self.host();
        let f = match h.physics_add_joint { Some(f) if self.has_joint_api() => f, _ => return Err(Error::InvalidArg) };
        let mut out = ffi::IgnisEntity { index: u32::MAX, generation: 0 };
        check(unsafe { f(h.user, d, &mut out) })?;
        Ok(out.into())
    }
    /// Wakes a sleeping body together with everything resting on it or joined to it.
    pub fn wake_body(&mut self, e: Entity) -> Result<(), Error> {
        let h = self.host();
        match h.physics_wake { Some(f) if self.has_joint_api() => check(unsafe { f(h.user, e.into()) }), _ => Err(Error::InvalidArg) }
    }
    pub fn is_sleeping(&self, e: Entity) -> bool {
        let h = self.host();
        match h.physics_is_sleeping { Some(f) if self.has_joint_api() => unsafe { f(h.user, e.into()) != 0 }, _ => false }
    }
    pub fn primitive(&self, p: Primitive) -> u32 { let h = self.host(); unsafe { (h.mesh_primitive)(h.user, p as u32) } }
    pub fn create_material(&self, m: &MaterialDesc) -> u32 { let h = self.host(); unsafe { (h.create_material)(h.user, m) } }
    pub fn load_gltf(&mut self, path: &str) -> Result<(), SceneError> {
        let p = CString::new(path).map_err(|_| SceneError { kind: Error::InvalidArg, message: "path contains NUL".into() })?;
        let h = self.host();
        scene_check(unsafe { (h.load_gltf)(h.user, p.as_ptr()) })
    }
    /// Saves the world plus this context's render settings (shadows, SSAO, bloom, sky...) to a scene file.
    pub fn save_scene(&mut self, path: &str) -> Result<(), SceneError> { let r = self.render; self.world.save_file_with_render(path, &r) }
    /// Loads a scene file additively; its `"render"` block (if any) overrides `self.render`. Returns the entity count.
    pub fn load_scene(&mut self, path: &str) -> Result<usize, SceneError> {
        let mut r = self.render;
        let (n, _) = self.world.load_file_with_render(path, &mut r)?;
        self.render = r;
        Ok(n)
    }
    /// Sets the morph target weights of an entity that has morph targets (glTF nodes with targets do; at most 32 weights).
    /// Weights set here stay until a glTF weights animation or your next call changes them.
    pub fn set_morph_weights(&mut self, e: Entity, weights: &[f32]) -> Result<(), Error> {
        let h = self.host();
        match h.set_morph_weights { Some(f) if self.has_morph_api() => check(unsafe { f(h.user, e.into(), weights.as_ptr(), weights.len() as u32) }), _ => Err(Error::InvalidArg) }
    }
    /// Plays a `.sound` asset or a clip file (wav / ogg / flac / mp3). `pos`: a world position, or `None` for a sound that is not placed in the
    /// world (UI, music). `volume` / `pitch` multiply the sound's own settings. Returns the voice, or `None` if nothing played (the host logs why).
    pub fn play_sound(&mut self, sound: &str, pos: Option<[f32; 3]>, volume: f32, pitch: f32) -> Option<Voice> {
        let h = self.host();
        let f = h.audio_play.filter(|_| self.has_audio_api())?;
        let c = CString::new(sound).ok()?;
        let p = pos.map(|p| p.as_ptr()).unwrap_or(std::ptr::null());
        let v = unsafe { f(h.user, c.as_ptr(), p, volume, pitch) };
        if v == 0 { None } else { Some(Voice(v)) }
    }
    /// Stops a voice, fading out over `fade_seconds`.
    pub fn stop_sound(&mut self, v: Voice, fade_seconds: f32) -> Result<(), Error> {
        let h = self.host();
        match h.audio_stop { Some(f) if self.has_audio_api() => check(unsafe { f(h.user, v.0, fade_seconds) }), _ => Err(Error::InvalidArg) }
    }
    /// True while the voice is still playing.
    pub fn sound_playing(&self, v: Voice) -> bool {
        let h = self.host();
        match h.audio_is_playing { Some(f) if self.has_audio_api() => unsafe { f(h.user, v.0) != 0 }, _ => false }
    }
    /// Moves / changes a playing voice. `None` leaves position and velocity alone; negative `volume` / `pitch` leave those alone.
    pub fn set_voice(&mut self, v: Voice, pos: Option<[f32; 3]>, vel: Option<[f32; 3]>, volume: f32, pitch: f32) -> Result<(), Error> {
        let h = self.host();
        let f = match h.audio_set_voice { Some(f) if self.has_audio_api() => f, _ => return Err(Error::InvalidArg) };
        let p = pos.as_ref().map(|p| p.as_ptr()).unwrap_or(std::ptr::null());
        let q = vel.as_ref().map(|p| p.as_ptr()).unwrap_or(std::ptr::null());
        check(unsafe { f(h.user, v.0, p, q, volume, pitch) })
    }
    /// Sets the volume (dB) and mute of a mixer bus ("sfx", "music", "voice", "ambient", or any gain node of the project mixer).
    pub fn set_bus(&mut self, bus: &str, volume_db: f32, mute: bool) -> Result<(), Error> {
        let h = self.host();
        let c = CString::new(bus).map_err(|_| Error::InvalidArg)?;
        match h.audio_set_bus { Some(f) if self.has_audio_api() => check(unsafe { f(h.user, c.as_ptr(), volume_db, mute as u32) }), _ => Err(Error::InvalidArg) }
    }
    /// Starts a fire-and-forget particle effect (`.vfx`) at a column-major world matrix (`None` = identity; `seed` 0 = derived). It removes itself once its
    /// particles are gone. Returns `None` if the file cannot be loaded or the host has no particle support (the host logs why).
    pub fn spawn_effect(&mut self, effect: &str, world: Option<[f32; 16]>, seed: u32) -> Option<Effect> {
        let h = self.host();
        let f = h.vfx_spawn.filter(|_| self.has_vfx_api())?;
        let c = CString::new(effect).ok()?;
        let m = world.as_ref().map(|m| m.as_ptr()).unwrap_or(std::ptr::null());
        let v = unsafe { f(h.user, c.as_ptr(), m, seed) };
        if v == 0 { None } else { Some(Effect(v)) }
    }
    /// Moves a spawned effect (applied at the next update; its emitters inherit the velocity).
    pub fn move_effect(&mut self, e: Effect, world: [f32; 16]) -> Result<(), Error> {
        let h = self.host();
        match h.vfx_move { Some(f) if self.has_vfx_api() => check(unsafe { f(h.user, e.0, world.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    // ---- sky and weather (docs/LIGHTING.md) ----
    /// What the sky shows this frame; `None` without a `Sky` in the scene (or a host without one).
    pub fn sky(&self) -> Option<SkyInfo> {
        let h = self.host();
        let f = h.sky_info.filter(|_| self.has_sky_api())?;
        // SAFETY: plain old data, all zeros is valid
        let mut r: SkyInfoRaw = unsafe { std::mem::zeroed() };
        if unsafe { f(h.user, &mut r) } == 0 { return None; }
        let name: Vec<u8> = r.weather.iter().take_while(|c| **c != 0).map(|c| *c as u8).collect();
        Some(SkyInfo {
            year: r.year, month: r.month, day: r.day, hours: r.hours, sun_dir: r.sun_dir, moon_dir: r.moon_dir, sun_elevation: r.sun_elevation,
            moon_elevation: r.moon_elevation, moon_phase: r.moon_phase, light: r.light, night: r.night != 0, star_visibility: r.star_visibility,
            cloud_coverage: r.cloud_coverage, cloud_transmittance: r.cloud_transmittance, weather: String::from_utf8_lossy(&name).into_owned(),
            weather_progress: r.weather_progress, wind: r.wind,
        })
    }
    /// Moves the sky's clock to `hours` (0..24) of the day it shows.
    pub fn set_time_of_day(&mut self, hours: f32) -> Result<(), Error> {
        let h = self.host();
        match h.sky_set_time { Some(f) if self.has_sky_api() => check(unsafe { f(h.user, hours) }), _ => Err(Error::InvalidArg) }
    }
    /// How fast the clock runs: game seconds per real second (60 = a day in 24 minutes, 0 stops it).
    pub fn set_time_speed(&mut self, speed: f32) -> Result<(), Error> {
        let h = self.host();
        match h.sky_set_time_speed { Some(f) if self.has_sky_api() => check(unsafe { f(h.user, speed) }), _ => Err(Error::InvalidArg) }
    }
    /// Changes the weather to a preset ([`WEATHER_PRESETS`]), blending over `seconds` (`None`: the `Weather` component's transition; 0: at once).
    pub fn set_weather(&mut self, preset: &str, seconds: Option<f32>) -> Result<(), Error> {
        let h = self.host();
        let Some(f) = h.weather_set.filter(|_| self.has_sky_api()) else { return Err(Error::InvalidArg) };
        let name = CString::new(preset).map_err(|_| Error::InvalidArg)?;
        check(unsafe { f(h.user, name.as_ptr(), seconds.unwrap_or(-1.0)) })
    }
    /// The clouds' settings; `None` without a sky with a `Clouds` component (or a host older than this call).
    pub fn clouds(&self) -> Option<CloudSettings> {
        let h = self.host();
        let f = h.clouds_get.filter(|_| self.has_cloud_api())?;
        let mut c = CloudSettings::default();
        if unsafe { f(h.user, &mut c) } == 0 { None } else { Some(c) }
    }
    /// Changes the clouds' settings (read them with [`Context::clouds`] first and change what you need). Out-of-range values are clamped
    /// when the sky next updates; NaN or infinite ones are refused.
    pub fn set_clouds(&mut self, c: &CloudSettings) -> Result<(), Error> {
        let h = self.host();
        match h.clouds_set { Some(f) if self.has_cloud_api() => check(unsafe { f(h.user, c) }), _ => Err(Error::InvalidArg) }
    }
    // ---- brushes and BSP visibility (docs/BRUSHES.md, "Scripts") ----
    /// Adds the brushes of a shape filling the world box `min`..`max` (stairs give one brush per step, the others one), each an entity at its
    /// centre, after every existing brush in CSG order; `subtract` carves the brushes before it instead of adding solid. Their meshes and
    /// colliders appear at the next update; destroy the entities to remove them. Empty for bad arguments (or a host older than this call).
    pub fn brush_spawn(&mut self, shape: BrushShape, min: [f32; 3], max: [f32; 3], subtract: bool) -> Vec<Entity> {
        let h = self.host();
        let Some(f) = h.brush_spawn.filter(|_| self.has_brush_api()) else { return Vec::new() };
        let mut out = vec![ffi::IgnisEntity { index: u32::MAX, generation: 0 }; 64];
        let n = unsafe { f(h.user, shape as u32, min.as_ptr(), max.as_ptr(), subtract as u32, out.as_mut_ptr(), out.len() as u32) } as usize;
        out.truncate(n.min(64));
        out.into_iter().map(Entity::from).collect()
    }
    /// A brush entity's planes count, operation, CSG order and world bounds; `None` for anything else.
    pub fn brush_info(&self, brush: Entity) -> Option<BrushInfo> {
        let h = self.host();
        let f = h.brush_info.filter(|_| self.has_brush_api())?;
        let mut i = BrushInfo::default();
        if unsafe { f(h.user, brush.into(), &mut i) } == 0 { None } else { Some(i) }
    }
    /// Sets the material ([`Context::create_material`]) of one face of a brush, or of every face with `face == None`; `material == None` is
    /// the default grid.
    pub fn brush_set_material(&mut self, brush: Entity, face: Option<u32>, material: Option<u32>) -> Result<(), Error> {
        let h = self.host();
        match h.brush_set_material {
            Some(f) if self.has_brush_api() => check(unsafe { f(h.user, brush.into(), face.unwrap_or(u32::MAX), material.unwrap_or(u32::MAX)) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// The BSP tree of the world's brushes; `None` when no brush shows a face.
    pub fn bsp_info(&self) -> Option<BspInfo> {
        let h = self.host();
        let f = h.bsp_info.filter(|_| self.has_brush_api())?;
        let mut i = BspInfo::default();
        if unsafe { f(h.user, &mut i) } == 0 { None } else { Some(i) }
    }
    /// Where a point lies in the BSP tree; `None` outside the tree's box or with no tree.
    pub fn bsp_locate(&self, p: [f32; 3]) -> Option<BspPoint> {
        let h = self.host();
        let f = h.bsp_locate.filter(|_| self.has_brush_api())?;
        let mut r = BspPointRaw::default();
        if unsafe { f(h.user, p.as_ptr(), &mut r) } == 0 || r.leaf < 0 { return None; }
        Some(BspPoint {
            leaf: r.leaf as u32, solid: r.solid != 0, area: if r.solid != 0 { None } else { Some(r.area) }, visible_leaves: r.visible_leaves, leaked: r.leaked != 0,
        })
    }
    /// Whether anything at `to` could be seen from `from` by the potentially visible sets: false only when it surely cannot (different sealed
    /// areas, no line of sight through the portals, or either point in solid space). Conservative and blind to entities: use it to skip work for
    /// what is out of sight, not as a line-of-sight test. True with no brushes (or an older host).
    pub fn bsp_can_see(&self, from: [f32; 3], to: [f32; 3]) -> bool {
        let h = self.host();
        match h.bsp_can_see { Some(f) if self.has_brush_api() => (unsafe { f(h.user, from.as_ptr(), to.as_ptr()) }) != 0, _ => true }
    }
    /// [`Context::bsp_can_see`] for a world box.
    pub fn bsp_box_visible(&self, from: [f32; 3], min: [f32; 3], max: [f32; 3]) -> bool {
        let h = self.host();
        match h.bsp_box_visible { Some(f) if self.has_brush_api() => (unsafe { f(h.user, from.as_ptr(), min.as_ptr(), max.as_ptr()) }) != 0, _ => true }
    }
    // ---- character controllers (docs/CHARACTER.md) ----
    /// Gives an entity with a Transform (at its feet) a character controller (`radius` / `height` `None`: 0.35 / 1.8 m) and, if it has no
    /// collider, a matching capsule. `player`: the keyboard, mouse and camera of ignis_run and the editor's Play drive it.
    pub fn character_add(&mut self, e: Entity, radius: Option<f32>, height: Option<f32>, player: bool) -> Result<(), Error> {
        let h = self.host();
        match h.character_add {
            Some(f) if self.has_character_api() => check(unsafe { f(h.user, e.into(), radius.unwrap_or(0.0), height.unwrap_or(0.0), player as u32) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// What a character does from now on: walk along `dir` (world space, y ignored; a length below 1 walks slower), run, and jump once if
    /// it stands on the ground.
    pub fn character_move(&mut self, e: Entity, dir: [f32; 3], run: bool, jump: bool) -> Result<(), Error> {
        let h = self.host();
        match h.character_move {
            Some(f) if self.has_character_api() => check(unsafe { f(h.user, e.into(), dir.as_ptr(), run as u32, jump as u32) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// Loads a material graph (`.igmat`, docs/MATERIALS.md) once and returns its index; the same file again gives the same index. `None` if the
    /// file cannot be read (the host logs why) or the host is older. A graph with errors loads but draws as the plain material.
    pub fn material_graph_load(&mut self, path: &str) -> Option<u32> {
        let h = self.host();
        let f = h.material_graph_load.filter(|_| self.has_material_graph_api())?;
        let p = CString::new(path).ok()?;
        let g = unsafe { f(h.user, p.as_ptr()) };
        if g == NO_ASSET { None } else { Some(g) }
    }
    /// Makes `material` (from [`Context::create_material`]) an instance of `graph` (`None`: no graph). Its parameters start at the graph's defaults
    /// and belong to this material alone.
    pub fn material_set_graph(&mut self, material: u32, graph: Option<u32>) -> Result<(), Error> {
        let h = self.host();
        match h.material_set_graph {
            Some(f) if self.has_material_graph_api() => check(unsafe { f(h.user, material, graph.unwrap_or(NO_ASSET)) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// Sets a scalar (`value[0]`) or vector parameter of one material by name. No recompiling: it shows next frame.
    pub fn material_set_param(&mut self, material: u32, name: &str, value: [f32; 4]) -> Result<(), Error> {
        let h = self.host();
        let n = CString::new(name).map_err(|_| Error::InvalidArg)?;
        match h.material_set_param {
            Some(f) if self.has_material_graph_api() => check(unsafe { f(h.user, material, n.as_ptr(), value.as_ptr()) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// The value a material draws a parameter with (a texture parameter gives the texture's index in `[0]`, -1 = white).
    pub fn material_param(&self, material: u32, name: &str) -> Option<[f32; 4]> {
        let h = self.host();
        let f = h.material_get_param.filter(|_| self.has_material_graph_api())?;
        let n = CString::new(name).ok()?;
        let mut v = [0.0f32; 4];
        if unsafe { f(h.user, material, n.as_ptr(), v.as_mut_ptr()) } == 0 { None } else { Some(v) }
    }
    /// Points a texture parameter of one material at an image file (`None`: back to the graph's default); loaded on first use.
    pub fn material_set_texture(&mut self, material: u32, name: &str, path: Option<&str>) -> Result<(), Error> {
        let h = self.host();
        let n = CString::new(name).map_err(|_| Error::InvalidArg)?;
        let p = CString::new(path.unwrap_or("")).map_err(|_| Error::InvalidArg)?;
        match h.material_set_texture {
            Some(f) if self.has_material_graph_api() => check(unsafe { f(h.user, material, n.as_ptr(), p.as_ptr()) }),
            _ => Err(Error::InvalidArg),
        }
    }
    /// A character's position, velocity and ground contact; `None` if `e` has no controller (or the host is older).
    pub fn character_info(&self, e: Entity) -> Option<CharacterInfo> {
        let h = self.host();
        let f = h.character_info.filter(|_| self.has_character_api())?;
        let mut i = CharacterInfo::default();
        if unsafe { f(h.user, e.into(), &mut i) } == 0 { None } else { Some(i) }
    }
    // ---- input actions and named keys (docs/PROJECTS.md, "Input actions") ----
    /// The state of an input action of the project's settings (`config/settings.json`, `"input": {"actions": ...}`); `None` when the project has no
    /// such action (or the host is older than input actions).
    pub fn action(&self, name: &str) -> Option<ButtonState> {
        let h = self.host();
        let f = h.input_action.filter(|_| self.has_input_api())?;
        let name = CString::new(name).ok()?;
        let mut flags = 0u32;
        if unsafe { f(h.user, name.as_ptr(), &mut flags) } == 0 { return None; }
        Some(ButtonState::from_flags(flags))
    }
    /// Whether the action is held now (false for an unknown action).
    pub fn action_held(&self, name: &str) -> bool { self.action(name).is_some_and(|s| s.held) }
    /// Whether the action went down this frame (false for an unknown action).
    pub fn action_pressed(&self, name: &str) -> bool { self.action(name).is_some_and(|s| s.pressed) }
    /// The state of one key by name ("Space", "W", "F5", "MouseLeft", ...); `None` for an unknown name.
    pub fn key(&self, name: &str) -> Option<ButtonState> {
        let h = self.host();
        let f = h.input_key.filter(|_| self.has_input_api())?;
        let name = CString::new(name).ok()?;
        let mut flags = 0u32;
        if unsafe { f(h.user, name.as_ptr(), &mut flags) } == 0 { return None; }
        Some(ButtonState::from_flags(flags))
    }
    // ---- terrain ground queries (docs/TERRAIN.md) ----
    /// Surface height (and unit normal) of the first terrain that covers world (x, z); `None` when there is none (or the host has no terrain).
    pub fn terrain_height(&self, x: f32, z: f32) -> Option<(f32, [f32; 3])> {
        let h = self.host();
        let f = h.terrain_height.filter(|_| self.has_terrain_api())?;
        let (mut y, mut n) = (0.0f32, [0.0f32; 3]);
        if unsafe { f(h.user, x, z, &mut y, n.as_mut_ptr()) } != 0 { Some((y, n)) } else { None }
    }
    /// Nearest terrain surface along the ray (direction need not be unit length); `entity` of the hit is the terrain entity.
    pub fn terrain_raycast(&self, origin: [f32; 3], dir: [f32; 3], max_distance: f32) -> Option<RayHit> {
        let h = self.host();
        let f = h.terrain_raycast.filter(|_| self.has_terrain_api())?;
        let mut r = RayHitRaw { entity: ffi::IgnisEntity { index: 0, generation: 0 }, distance: 0.0, point: [0.0; 3], normal: [0.0; 3] };
        if unsafe { f(h.user, origin.as_ptr(), dir.as_ptr(), max_distance, &mut r) } == 0 { return None; }
        Some(RayHit { entity: r.entity.into(), distance: r.distance, point: r.point, normal: r.normal })
    }
    /// Spawns `count` particles now from the named emitter (`None` = every emitter).
    pub fn burst_effect(&mut self, e: Effect, emitter: Option<&str>, count: u32) -> Result<(), Error> {
        let h = self.host();
        let c = match emitter { Some(n) => Some(CString::new(n).map_err(|_| Error::InvalidArg)?), None => None };
        let p = c.as_ref().map(|c| c.as_ptr()).unwrap_or(std::ptr::null());
        match h.vfx_burst { Some(f) if self.has_vfx_api() => check(unsafe { f(h.user, e.0, p, count) }), _ => Err(Error::InvalidArg) }
    }
    /// Stops the effect emitting; the particles already alive finish.
    pub fn stop_effect(&mut self, e: Effect) -> Result<(), Error> {
        let h = self.host();
        match h.vfx_stop { Some(f) if self.has_vfx_api() => check(unsafe { f(h.user, e.0) }), _ => Err(Error::InvalidArg) }
    }
    /// True until the effect has finished and its particles are gone.
    pub fn effect_alive(&self, e: Effect) -> bool {
        let h = self.host();
        match h.vfx_is_alive { Some(f) if self.has_vfx_api() => unsafe { f(h.user, e.0) != 0 }, _ => false }
    }
    // ---- runtime UI (docs/UI.md): `canvas` is the entity with the `UiCanvas` component (`None` = the first canvas), `node` a node's "name" in its `.ui` asset ----
    fn ui_target(canvas: Option<Entity>) -> ffi::IgnisEntity { canvas.unwrap_or(Entity::NONE).into() }
    /// UI events raised since the previous update (clicks, toggles, slider / text / list changes, focus, hover), at most 256.
    pub fn ui_events(&self) -> Vec<UiEvent> {
        let h = self.host();
        let f = match h.ui_events { Some(f) if self.has_ui_api() => f, _ => return Vec::new() };
        let mut buf: Vec<UiEventRaw> = (0..256).map(|_| unsafe { std::mem::zeroed() }).collect();
        let n = unsafe { f(h.user, buf.as_mut_ptr(), buf.len() as u32) } as usize;
        const KINDS: [UiEventKind; 13] = [UiEventKind::Click, UiEventKind::Toggled, UiEventKind::SliderChanged, UiEventKind::TextChanged, UiEventKind::TextSubmitted,
            UiEventKind::ListSelected, UiEventKind::ListActivated, UiEventKind::FocusGained, UiEventKind::FocusLost, UiEventKind::Cancel, UiEventKind::Hover,
            UiEventKind::Unhover, UiEventKind::AnimationDone];
        let s = |a: &[c_char]| unsafe { std::ffi::CStr::from_ptr(a.as_ptr()) }.to_string_lossy().into_owned();
        buf.iter().take(n).filter_map(|r| KINDS.get(r.kind as usize).map(|&kind| UiEvent { canvas: r.canvas.into(), kind, node: s(&r.node), value: r.value, index: r.index, text: s(&r.text) })).collect()
    }
    /// Sets the text of a label, button, toggle, list item or text field.
    pub fn set_ui_text(&mut self, canvas: Option<Entity>, node: &str, text: &str) -> Result<(), Error> {
        let h = self.host();
        let (n, t) = (CString::new(node).map_err(|_| Error::InvalidArg)?, CString::new(text).map_err(|_| Error::InvalidArg)?);
        match h.ui_set_text { Some(f) if self.has_ui_api() => check(unsafe { f(h.user, Self::ui_target(canvas), n.as_ptr(), t.as_ptr()) }), _ => Err(Error::InvalidArg) }
    }
    /// The text of a label, button, toggle, list item or text field.
    pub fn ui_text(&self, canvas: Option<Entity>, node: &str) -> Option<String> {
        let h = self.host();
        let f = h.ui_get_text.filter(|_| self.has_ui_api())?;
        let n = CString::new(node).ok()?;
        let mut buf = vec![0 as c_char; 1024];
        if unsafe { f(h.user, Self::ui_target(canvas), n.as_ptr(), buf.as_mut_ptr(), buf.len() as u32) } != 0 { return None; }
        Some(unsafe { std::ffi::CStr::from_ptr(buf.as_ptr()) }.to_string_lossy().into_owned())
    }
    /// Sets a slider value, a toggle (non-zero = checked) or a list's selected index. Raises no event.
    pub fn set_ui_value(&mut self, canvas: Option<Entity>, node: &str, value: f32) -> Result<(), Error> {
        let h = self.host();
        let n = CString::new(node).map_err(|_| Error::InvalidArg)?;
        match h.ui_set_value { Some(f) if self.has_ui_api() => check(unsafe { f(h.user, Self::ui_target(canvas), n.as_ptr(), value) }), _ => Err(Error::InvalidArg) }
    }
    /// A slider's value, a toggle's state (0 / 1) or a list's selected index.
    pub fn ui_value(&self, canvas: Option<Entity>, node: &str) -> Option<f32> {
        let h = self.host();
        let f = h.ui_get_value.filter(|_| self.has_ui_api())?;
        let n = CString::new(node).ok()?;
        let mut v = 0.0f32;
        if unsafe { f(h.user, Self::ui_target(canvas), n.as_ptr(), &mut v) } != 0 { return None; }
        Some(v)
    }
    /// Shows or hides a node (and its subtree).
    pub fn set_ui_visible(&mut self, canvas: Option<Entity>, node: &str, visible: bool) -> Result<(), Error> {
        let h = self.host();
        let n = CString::new(node).map_err(|_| Error::InvalidArg)?;
        match h.ui_set_visible { Some(f) if self.has_ui_api() => check(unsafe { f(h.user, Self::ui_target(canvas), n.as_ptr(), visible as u32) }), _ => Err(Error::InvalidArg) }
    }
    /// Enables or disables a widget.
    pub fn set_ui_enabled(&mut self, canvas: Option<Entity>, node: &str, enabled: bool) -> Result<(), Error> {
        let h = self.host();
        let n = CString::new(node).map_err(|_| Error::InvalidArg)?;
        match h.ui_set_enabled { Some(f) if self.has_ui_api() => check(unsafe { f(h.user, Self::ui_target(canvas), n.as_ptr(), enabled as u32) }), _ => Err(Error::InvalidArg) }
    }
    /// True while the pointer is over a UI widget (the game should ignore the click).
    pub fn ui_pointer_over(&self) -> bool {
        let h = self.host();
        match h.ui_pointer_over { Some(f) if self.has_ui_api() => unsafe { f(h.user) != 0 }, _ => false }
    }
    pub fn quit(&self) { let h = self.host(); unsafe { (h.quit)(h.user) } }
    pub fn log(&self, msg: &str) { if let Ok(c) = CString::new(msg) { let h = self.host(); unsafe { (h.log)(h.user, c.as_ptr()) } } }
    /// Spawns an entity with a transform and (optionally) a mesh renderer. Returns it.
    pub fn spawn_mesh(&mut self, t: Transform, mesh: u32, material: u32) -> Result<Entity, Error> {
        let e = self.world.spawn()?;
        self.world.add(e, self.core.transform, t)?;
        self.world.add(e, self.core.world_matrix, WorldMatrix { m: [0.0; 16] })?;
        self.world.add(e, self.core.mesh_renderer, MeshRenderer { mesh, material })?;
        Ok(e)
    }
    /// Spawns a light entity at `t` (lights shine along their -Z axis).
    pub fn spawn_light(&mut self, t: Transform, l: Light) -> Result<Entity, Error> {
        let e = self.world.spawn()?;
        self.world.add(e, self.core.transform, t)?;
        self.world.add(e, self.core.world_matrix, WorldMatrix { m: [0.0; 16] })?;
        self.world.add(e, self.core.light, l)?;
        Ok(e)
    }
}

/// A script: created in `start`, updated every frame. Hot reload drops it (via `Drop`) and starts a fresh one.
pub trait Script: Sized + 'static {
    fn start(ctx: &mut Context) -> Self;
    fn update(&mut self, ctx: &mut Context);
    /// Runs an `action` node of a behaviour tree that the engine does not implement (`{"type": "action", "name": "shoot", ...}`). Return `Running` while it takes time. The default fails.
    fn ai_action(&mut self, _ctx: &mut Context, _call: &AiCall) -> AiStatus { AiStatus::Failure }
    /// A call of an RPC registered with [`Context::net_rpc_on`]. `from` is the calling client's id on the server, 0 on a client.
    fn net_rpc(&mut self, _ctx: &mut Context, _name: &str, _from: u32, _data: &[u8]) {}
    /// Session events (clients joining and leaving, replicated entities appearing).
    fn net_event(&mut self, _ctx: &mut Context, _event: NetEvent) {}
    /// One predicted input command (see [`Context::net_enable_prediction`]). It has no `self` on purpose: it runs from inside `update` when you submit an input, and again when the
    /// client replays inputs after a correction, so it may only depend on replicated state, the input and `dt`.
    fn net_step(_ctx: &mut Context, _entity: Entity, _input: &[u8], _dt: f32) {}
    /// Lockstep: simulate one frame with the inputs of every player (indexed by slot). Runs in the same order on every peer; it must depend only on your state and `inputs`
    /// (random numbers from a [`DetRng`] seeded with [`P2PStats::seed`], no wall-clock time, no iteration over hash maps).
    fn p2p_step(&mut self, _ctx: &mut Context, _frame: u32, _inputs: &[P2PInput]) {}
    /// Lockstep: a checksum of your simulation state (see [`Context::p2p_world_checksum`]); peers compare them every few frames to catch divergence.
    fn p2p_checksum(&mut self, _ctx: &mut Context) -> u64 { 0 }
    /// Lockstep with rollback: the whole simulation state as canonical bytes (the same state always gives the same bytes).
    fn p2p_save(&mut self, _ctx: &mut Context) -> Vec<u8> { Vec::new() }
    /// Lockstep with rollback: restores a state written by [`Script::p2p_save`].
    fn p2p_load(&mut self, _ctx: &mut Context, _state: &[u8]) {}
    /// Match events (started, a player left, desync, ended).
    fn p2p_event(&mut self, _ctx: &mut Context, _event: P2PEvent) {}
}

#[doc(hidden)]
pub mod rt {
    use super::*;
    pub const ABI: u32 = 1;
    #[repr(C)] pub struct AiActionRaw { name: *const c_char, args: *const c_char, agent: ffi::IgnisEntity, phase: u32, first: u32, dt: f32, time: f64 }
    /// Builds the safe [`AiCall`] from the host's `IgnisAiAction`.
    pub unsafe fn ai_call(a: *const c_void) -> AiCall {
        let a = &*(a as *const AiActionRaw);
        let name = CStr::from_ptr(a.name).to_string_lossy().into_owned();
        let args = AiArgs::parse(&CStr::from_ptr(a.args).to_string_lossy());
        AiCall { name, args, agent: a.agent.into(), phase: if a.phase == 1 { AiPhase::Abort } else { AiPhase::Update }, first: a.first != 0, dt: a.dt, time: a.time }
    }
    pub type RawEntity = ffi::IgnisEntity;
    #[repr(C)] pub struct P2PInputRaw { active: u32, size: u32, data: *const u8 }
    /// Builds the safe inputs from the host's `IgnisP2PInput` array.
    pub unsafe fn p2p_inputs<'a>(raw: *const P2PInputRaw, count: u32) -> Vec<P2PInput<'a>> {
        if raw.is_null() || count == 0 { return Vec::new(); }
        std::slice::from_raw_parts(raw, count as usize).iter().map(|r| P2PInput { active: r.active != 0, data: if r.size == 0 || r.data.is_null() { &[] } else { std::slice::from_raw_parts(r.data, r.size as usize) } }).collect()
    }
    /// Maps the host's `ignis_script_p2p_event` arguments to a [`P2PEvent`].
    pub fn p2p_event(kind: u32, slot: u32, value: u32) -> Option<P2PEvent> {
        Some(match kind { 1 => P2PEvent::Started { slot, players: value }, 2 => P2PEvent::PlayerLeft { slot, frame: value }, 3 => P2PEvent::Desync { player: slot, frame: value },
                          4 => if value == 0 { P2PEvent::Ended } else { P2PEvent::Failed }, 5 => P2PEvent::PlayerJoined { slot, frame: value }, _ => return None })
    }
    /// Maps the host's `ignis_script_net_event` arguments to a [`NetEvent`].
    pub fn net_event(kind: u32, id: u32, e: ffi::IgnisEntity) -> Option<NetEvent> {
        Some(match kind { 1 => NetEvent::ClientConnected(id), 2 => NetEvent::ClientDisconnected(id), 3 => NetEvent::Joined(id), 4 => NetEvent::Left,
                          5 => NetEvent::EntitySpawned(e.into()), 6 => NetEvent::EntityDespawned(e.into()), _ => return None })
    }
    pub fn guard<R>(f: impl FnOnce() -> R, fallback: R) -> R {
        match std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)) { Ok(r) => r, Err(_) => fallback }
    }
    /// Builds the safe context from the host's, runs `f`, copies back what scripts may change.
    pub unsafe fn with_context<R>(p: *mut c_void, f: impl FnOnce(&mut Context) -> R) -> R {
        let raw = &mut *(p as *mut RawContext);
        ffi::set_api(raw.api);
        let c = raw.core;
        let mut ctx = Context {
            world: World::borrow_raw(raw.world),
            core: Core { transform: ComponentId(c.transform), parent: ComponentId(c.parent), world_matrix: ComponentId(c.world_matrix),
                         camera: ComponentId(c.camera), mesh_renderer: ComponentId(c.mesh_renderer), name: ComponentId(c.name), light: ComponentId(c.light) },
            camera: Entity(raw.camera), time: raw.time, dt: raw.dt, frame: raw.frame, input: raw.input,
            pointer: if raw.size as usize >= std::mem::offset_of!(RawContext, pointer) + std::mem::size_of::<Pointer>() { raw.pointer } else { Pointer::default() },
            post: if raw.size as usize >= std::mem::offset_of!(RawContext, post) + std::mem::size_of::<PostSettings>() { raw.post } else { PostSettings::default() },
            render: raw.render, raw,
        };
        let r = f(&mut ctx);
        ctx.raw.render = ctx.render;
        if ctx.raw.size as usize >= std::mem::offset_of!(RawContext, post) + std::mem::size_of::<PostSettings>() { ctx.raw.post = ctx.post; }
        r
    }
}

/// Exports the four `ignis_script_*` functions for a [`Script`] type. Panics in the script are caught (the frame is skipped
/// and the panic message is printed) instead of unwinding into the host.
#[macro_export]
macro_rules! export_script {
    ($ty:ty) => {
        static IGNIS_SCRIPT: ::std::sync::Mutex<Option<$ty>> = ::std::sync::Mutex::new(None);
        #[no_mangle] pub extern "C" fn ignis_script_abi() -> u32 { $crate::rt::ABI }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_start(c: *mut ::std::ffi::c_void) -> i32 {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                *IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()) = Some(<$ty as $crate::Script>::start(ctx));
                0
            }) }, 1)
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_update(c: *mut ::std::ffi::c_void) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                if let Some(s) = IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { <$ty as $crate::Script>::update(s, ctx) }
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_ai_action(c: *mut ::std::ffi::c_void, a: *const ::std::ffi::c_void) -> u32 {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                let call = $crate::rt::ai_call(a);
                match IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { Some(s) => <$ty as $crate::Script>::ai_action(s, ctx, &call) as u32, None => 0 }
            }) }, 0)
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_net_rpc(c: *mut ::std::ffi::c_void, name: *const ::std::os::raw::c_char, from: u32, data: *const u8, size: u32) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                let n = ::std::ffi::CStr::from_ptr(name).to_string_lossy().into_owned();
                let d: &[u8] = if size == 0 || data.is_null() { &[] } else { ::std::slice::from_raw_parts(data, size as usize) };
                if let Some(s) = IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { <$ty as $crate::Script>::net_rpc(s, ctx, &n, from, d) }
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_net_event(c: *mut ::std::ffi::c_void, kind: u32, id: u32, e: $crate::rt::RawEntity) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                if let Some(ev) = $crate::rt::net_event(kind, id, e) {
                    if let Some(s) = IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { <$ty as $crate::Script>::net_event(s, ctx, ev) }
                }
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_net_step(c: *mut ::std::ffi::c_void, e: $crate::rt::RawEntity, input: *const u8, size: u32, dt: f32) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                let d: &[u8] = if size == 0 || input.is_null() { &[] } else { ::std::slice::from_raw_parts(input, size as usize) };
                <$ty as $crate::Script>::net_step(ctx, e.into(), d, dt)
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_p2p_step(c: *mut ::std::ffi::c_void, frame: u32, inputs: *const $crate::rt::P2PInputRaw, count: u32) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                let v = $crate::rt::p2p_inputs(inputs, count);
                if let Some(s) = IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { <$ty as $crate::Script>::p2p_step(s, ctx, frame, &v) }
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_p2p_checksum(c: *mut ::std::ffi::c_void) -> u64 {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                match IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { Some(s) => <$ty as $crate::Script>::p2p_checksum(s, ctx), None => 0 }
            }) }, 0)
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_p2p_save(c: *mut ::std::ffi::c_void, out: *mut u8, capacity: u32) -> u32 {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                let bytes = match IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { Some(s) => <$ty as $crate::Script>::p2p_save(s, ctx), None => Vec::new() };
                if !out.is_null() && bytes.len() <= capacity as usize { ::std::ptr::copy_nonoverlapping(bytes.as_ptr(), out, bytes.len()); }
                bytes.len() as u32
            }) }, 0)
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_p2p_load(c: *mut ::std::ffi::c_void, data: *const u8, size: u32) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                let d: &[u8] = if size == 0 || data.is_null() { &[] } else { ::std::slice::from_raw_parts(data, size as usize) };
                if let Some(s) = IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { <$ty as $crate::Script>::p2p_load(s, ctx, d) }
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_p2p_event(c: *mut ::std::ffi::c_void, kind: u32, slot: u32, value: u32) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |ctx| {
                if let Some(ev) = $crate::rt::p2p_event(kind, slot, value) {
                    if let Some(s) = IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()).as_mut() { <$ty as $crate::Script>::p2p_event(s, ctx, ev) }
                }
            }) }, ())
        }
        #[no_mangle] pub unsafe extern "C" fn ignis_script_stop(c: *mut ::std::ffi::c_void) {
            $crate::rt::guard(|| unsafe { $crate::rt::with_context(c, |_| { *IGNIS_SCRIPT.lock().unwrap_or_else(|e| e.into_inner()) = None; }) }, ())
        }
    };
}
