//! Safe-ish Rust wrapper over the Ignis Core ABI (`include/ignis/ignis.h`).
use std::ffi::{c_char, c_void, CStr, CString};

#[allow(non_camel_case_types, dead_code)]
mod ffi {
    use super::*;
    #[repr(C)] pub struct IgnisJobs { _p: [u8; 0] }
    #[repr(C)] pub struct IgnisWorld { _p: [u8; 0] }
    #[repr(C)] #[derive(Clone, Copy, Debug, PartialEq, Eq)]
    pub struct IgnisEntity { pub index: u32, pub generation: u32 }
    #[repr(C)] pub struct IgnisFieldDesc { pub name: *const c_char, pub ty: u32, pub offset: u32, pub count: u32 }
    #[repr(C)] #[derive(Clone, Copy)] pub struct IgnisCore { pub transform: u32, pub parent: u32, pub world_matrix: u32, pub camera: u32, pub mesh_renderer: u32, pub name: u32, pub light: u32 }
    pub type RangeFn = unsafe extern "C" fn(usize, usize, *mut c_void);
    #[cfg(not(feature = "plugin"))]
    extern "C" {
        pub fn ignis_abi_version() -> u32;
        pub fn ignis_jobs_create(threads: u32) -> *mut IgnisJobs;
        pub fn ignis_jobs_destroy(j: *mut IgnisJobs);
        pub fn ignis_jobs_worker_count(j: *const IgnisJobs) -> u32;
        pub fn ignis_jobs_parallel_for(j: *mut IgnisJobs, count: usize, grain: usize, f: RangeFn, user: *mut c_void) -> i32;
        pub fn ignis_world_create() -> *mut IgnisWorld;
        pub fn ignis_world_destroy(w: *mut IgnisWorld);
        pub fn ignis_register_component(w: *mut IgnisWorld, name: *const c_char, size: u32, align: u32, out: *mut u32) -> i32;
        pub fn ignis_entity_create(w: *mut IgnisWorld, out: *mut IgnisEntity) -> i32;
        pub fn ignis_entity_destroy(w: *mut IgnisWorld, e: IgnisEntity) -> i32;
        pub fn ignis_entity_alive(w: *const IgnisWorld, e: IgnisEntity) -> i32;
        pub fn ignis_entity_count(w: *const IgnisWorld) -> usize;
        pub fn ignis_component_add(w: *mut IgnisWorld, e: IgnisEntity, c: u32, data: *const c_void) -> i32;
        pub fn ignis_component_remove(w: *mut IgnisWorld, e: IgnisEntity, c: u32) -> i32;
        pub fn ignis_component_get(w: *mut IgnisWorld, e: IgnisEntity, c: u32) -> *mut c_void;
        pub fn ignis_scene_register(w: *mut IgnisWorld, name: *const c_char, size: u32, align: u32, fields: *const IgnisFieldDesc, n: usize, out: *mut u32) -> i32;
        pub fn ignis_scene_to_json(w: *mut IgnisWorld, buf: *mut c_char, cap: usize, needed: *mut usize) -> i32;
        pub fn ignis_scene_from_json(w: *mut IgnisWorld, json: *const c_char, len: usize, out: *mut IgnisEntity, cap: usize, count: *mut usize) -> i32;
        pub fn ignis_scene_save_file(w: *mut IgnisWorld, path: *const c_char) -> i32;
        pub fn ignis_scene_load_file(w: *mut IgnisWorld, path: *const c_char, count: *mut usize) -> i32;
        pub fn ignis_scene_save_file_ex(w: *mut IgnisWorld, path: *const c_char, render: *const crate::RenderSettings) -> i32;
        pub fn ignis_scene_load_file_ex(w: *mut IgnisWorld, path: *const c_char, count: *mut usize, render: *mut crate::RenderSettings, found: *mut i32) -> i32;
        pub fn ignis_world_register_core(w: *mut IgnisWorld, out: *mut IgnisCore) -> i32;
        pub fn ignis_propagate_transforms(w: *mut IgnisWorld) -> i32;
        pub fn ignis_last_error() -> *const c_char;
    }
    // Plugin mode: a script library has no link-time dependency on the engine; the same functions go through the
    // `IgnisApi` table the host hands over in the script context (include/ignis/script.h). Must match that struct.
    #[cfg(feature = "plugin")]
    pub use plugin_api::*;
    #[cfg(feature = "plugin")]
    mod plugin_api {
        use super::*;
        use std::sync::atomic::{AtomicPtr, Ordering};
        #[repr(C)]
        pub struct Api {
            pub size: u32, pub abi_version: u32,
            pub register_component: unsafe extern "C" fn(*mut IgnisWorld, *const c_char, u32, u32, *mut u32) -> i32,
            pub entity_create: unsafe extern "C" fn(*mut IgnisWorld, *mut IgnisEntity) -> i32,
            pub entity_destroy: unsafe extern "C" fn(*mut IgnisWorld, IgnisEntity) -> i32,
            pub entity_alive: unsafe extern "C" fn(*const IgnisWorld, IgnisEntity) -> i32,
            pub entity_count: unsafe extern "C" fn(*const IgnisWorld) -> usize,
            pub component_add: unsafe extern "C" fn(*mut IgnisWorld, IgnisEntity, u32, *const c_void) -> i32,
            pub component_remove: unsafe extern "C" fn(*mut IgnisWorld, IgnisEntity, u32) -> i32,
            pub component_get: unsafe extern "C" fn(*mut IgnisWorld, IgnisEntity, u32) -> *mut c_void,
            pub scene_register: unsafe extern "C" fn(*mut IgnisWorld, *const c_char, u32, u32, *const IgnisFieldDesc, usize, *mut u32) -> i32,
            pub scene_to_json: unsafe extern "C" fn(*mut IgnisWorld, *mut c_char, usize, *mut usize) -> i32,
            pub scene_from_json: unsafe extern "C" fn(*mut IgnisWorld, *const c_char, usize, *mut IgnisEntity, usize, *mut usize) -> i32,
            pub scene_save_file: unsafe extern "C" fn(*mut IgnisWorld, *const c_char) -> i32,
            pub scene_load_file: unsafe extern "C" fn(*mut IgnisWorld, *const c_char, *mut usize) -> i32,
            pub world_register_core: unsafe extern "C" fn(*mut IgnisWorld, *mut IgnisCore) -> i32,
            pub propagate_transforms: unsafe extern "C" fn(*mut IgnisWorld) -> i32,
            pub last_error: unsafe extern "C" fn() -> *const c_char,
            // appended members: only read after checking `size`
            pub scene_save_file_ex: unsafe extern "C" fn(*mut IgnisWorld, *const c_char, *const crate::RenderSettings) -> i32,
            pub scene_load_file_ex: unsafe extern "C" fn(*mut IgnisWorld, *const c_char, *mut usize, *mut crate::RenderSettings, *mut i32) -> i32,
        }
        static API: AtomicPtr<Api> = AtomicPtr::new(std::ptr::null_mut());
        pub fn set_api(p: *const Api) { API.store(p as *mut Api, Ordering::Release); }
        fn api() -> &'static Api {
            let p = API.load(Ordering::Acquire);
            assert!(!p.is_null(), "ignis: the host API is only available inside a script (between start and stop)");
            unsafe { &*p }
        }
        pub unsafe fn ignis_abi_version() -> u32 { api().abi_version }
        pub unsafe fn ignis_register_component(w: *mut IgnisWorld, n: *const c_char, s: u32, a: u32, o: *mut u32) -> i32 { (api().register_component)(w, n, s, a, o) }
        pub unsafe fn ignis_entity_create(w: *mut IgnisWorld, o: *mut IgnisEntity) -> i32 { (api().entity_create)(w, o) }
        pub unsafe fn ignis_entity_destroy(w: *mut IgnisWorld, e: IgnisEntity) -> i32 { (api().entity_destroy)(w, e) }
        pub unsafe fn ignis_entity_alive(w: *const IgnisWorld, e: IgnisEntity) -> i32 { (api().entity_alive)(w, e) }
        pub unsafe fn ignis_entity_count(w: *const IgnisWorld) -> usize { (api().entity_count)(w) }
        pub unsafe fn ignis_component_add(w: *mut IgnisWorld, e: IgnisEntity, c: u32, d: *const c_void) -> i32 { (api().component_add)(w, e, c, d) }
        pub unsafe fn ignis_component_remove(w: *mut IgnisWorld, e: IgnisEntity, c: u32) -> i32 { (api().component_remove)(w, e, c) }
        pub unsafe fn ignis_component_get(w: *mut IgnisWorld, e: IgnisEntity, c: u32) -> *mut c_void { (api().component_get)(w, e, c) }
        pub unsafe fn ignis_scene_register(w: *mut IgnisWorld, n: *const c_char, s: u32, a: u32, f: *const IgnisFieldDesc, c: usize, o: *mut u32) -> i32 { (api().scene_register)(w, n, s, a, f, c, o) }
        pub unsafe fn ignis_scene_to_json(w: *mut IgnisWorld, b: *mut c_char, c: usize, n: *mut usize) -> i32 { (api().scene_to_json)(w, b, c, n) }
        pub unsafe fn ignis_scene_from_json(w: *mut IgnisWorld, j: *const c_char, l: usize, o: *mut IgnisEntity, c: usize, n: *mut usize) -> i32 { (api().scene_from_json)(w, j, l, o, c, n) }
        pub unsafe fn ignis_scene_save_file(w: *mut IgnisWorld, p: *const c_char) -> i32 { (api().scene_save_file)(w, p) }
        pub unsafe fn ignis_scene_load_file(w: *mut IgnisWorld, p: *const c_char, n: *mut usize) -> i32 { (api().scene_load_file)(w, p, n) }
        pub unsafe fn ignis_world_register_core(w: *mut IgnisWorld, o: *mut IgnisCore) -> i32 { (api().world_register_core)(w, o) }
        pub unsafe fn ignis_propagate_transforms(w: *mut IgnisWorld) -> i32 { (api().propagate_transforms)(w) }
        pub unsafe fn ignis_last_error() -> *const c_char { (api().last_error)() }
        fn has_render_files() -> bool { api().size as usize >= std::mem::size_of::<Api>() }
        /// Returns IGNIS_ERR_UNSUPPORTED-like -1 when the host predates these entry points.
        pub unsafe fn ignis_scene_save_file_ex(w: *mut IgnisWorld, p: *const c_char, r: *const crate::RenderSettings) -> i32 {
            if has_render_files() { (api().scene_save_file_ex)(w, p, r) } else { -1 }
        }
        pub unsafe fn ignis_scene_load_file_ex(w: *mut IgnisWorld, p: *const c_char, n: *mut usize, r: *mut crate::RenderSettings, f: *mut i32) -> i32 {
            if has_render_files() { (api().scene_load_file_ex)(w, p, n, r, f) } else { -1 }
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Error { InvalidArg, StaleEntity, Internal, Scene, BufferTooSmall }
fn check(r: i32) -> Result<(), Error> {
    match r {
        0 => Ok(()), 1 => Err(Error::InvalidArg), 2 => Err(Error::StaleEntity),
        4 => Err(Error::Scene), 5 => Err(Error::BufferTooSmall), _ => Err(Error::Internal),
    }
}

/// Error from a scene operation, carrying the engine's message (e.g. `scene: Transform.pos: expected a number`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SceneError { pub kind: Error, pub message: String }
impl std::fmt::Display for SceneError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result { write!(f, "{:?}: {}", self.kind, self.message) }
}
impl std::error::Error for SceneError {}
fn scene_check(r: i32) -> Result<(), SceneError> {
    check(r).map_err(|kind| {
        let message = unsafe { CStr::from_ptr(ffi::ignis_last_error()) }.to_string_lossy().into_owned();
        SceneError { kind, message }
    })
}

pub fn abi_version() -> (u16, u16) {
    let v = unsafe { ffi::ignis_abi_version() };
    ((v >> 16) as u16, (v & 0xffff) as u16)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(transparent)]
pub struct Entity(ffi::IgnisEntity);
impl Entity {
    /// An invalid entity (never alive). Use for "no reference" in components.
    pub const NONE: Entity = Entity(ffi::IgnisEntity { index: u32::MAX, generation: 0 });
}
impl From<Entity> for ffi::IgnisEntity { fn from(e: Entity) -> Self { e.0 } }
impl From<ffi::IgnisEntity> for Entity { fn from(e: ffi::IgnisEntity) -> Self { Entity(e) } }
// Entity is `#[repr(transparent)]` over the 8-byte C struct, so it can be stored inside components
// (declare such a field as `FieldType::Entity` in the scene schema).

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ComponentId(u32);

/// Marker for plain-old-data components (memcpy-safe, align <= 16, size > 0).
///
/// # Safety
/// Implementors must be `#[repr(C)]`, contain no pointers/Drop types, and have size > 0.
pub unsafe trait Component: Copy + 'static {}

unsafe impl Component for Entity {}

/// Scene field types (match `IgnisFieldType`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum FieldType { Bool, I8, U8, I16, U16, I32, U32, I64, U64, F32, F64, Entity, String }

/// One serialized field of a component: name, type, byte offset (use `std::mem::offset_of!`) and array length.
#[derive(Clone, Copy, Debug)]
pub struct Field { pub name: &'static str, pub ty: FieldType, pub offset: usize, pub count: u32 }
impl Field {
    pub const fn new(name: &'static str, ty: FieldType, offset: usize) -> Self { Field { name, ty, offset, count: 1 } }
    /// Makes this a fixed-size array field of `count` elements.
    pub const fn array(mut self, count: u32) -> Self { self.count = count; self }
}


/// Ids of the engine's core components (see [`World::register_core`]).
#[derive(Clone, Copy, Debug)]
pub struct Core { pub transform: ComponentId, pub parent: ComponentId, pub world_matrix: ComponentId, pub camera: ComponentId,
                  pub mesh_renderer: ComponentId, pub name: ComponentId, pub light: ComponentId }

/// Sentinel for "no mesh / no material" (`IGNIS_NO_ASSET`).
pub const NO_ASSET: u32 = 0xFFFF_FFFF;
/// Mirrors `IgnisTransform`: position, rotation quaternion (x, y, z, w), scale. Right-handed, +Y up.
#[derive(Clone, Copy, Debug, PartialEq)] #[repr(C)]
pub struct Transform { pub position: [f32; 3], pub rotation: [f32; 4], pub scale: [f32; 3] }
impl Transform {
    pub const IDENTITY: Transform = Transform { position: [0.0; 3], rotation: [0.0, 0.0, 0.0, 1.0], scale: [1.0; 3] };
    pub fn from_position(p: [f32; 3]) -> Self { Transform { position: p, ..Self::IDENTITY } }
    /// Rotation of `angle` radians around the Y axis.
    pub fn rotation_y(angle: f32) -> [f32; 4] { let h = angle * 0.5; [0.0, h.sin(), 0.0, h.cos()] }
}
unsafe impl Component for Transform {}
#[derive(Clone, Copy)] #[repr(C)] pub struct Name { pub text: [u8; 64] }
impl Name { pub fn new(s: &str) -> Self { let mut t = [0u8; 64]; let n = s.len().min(63); t[..n].copy_from_slice(&s.as_bytes()[..n]); Name { text: t } } }
unsafe impl Component for Name {}
#[derive(Clone, Copy, Debug, PartialEq, Eq)] #[repr(C)] pub struct Parent { pub entity: Entity }
unsafe impl Component for Parent {}
#[derive(Clone, Copy, Debug, PartialEq)] #[repr(C)] pub struct WorldMatrix { pub m: [f32; 16] }
unsafe impl Component for WorldMatrix {}
#[derive(Clone, Copy, Debug, PartialEq)] #[repr(C)]
pub struct Camera { pub projection: u32, pub fov_y: f32, pub ortho_height: f32, pub near_plane: f32, pub far_plane: f32 }
unsafe impl Component for Camera {}
#[derive(Clone, Copy, Debug, PartialEq, Eq)] #[repr(C)] pub struct MeshRenderer { pub mesh: u32, pub material: u32 }
unsafe impl Component for MeshRenderer {}
#[derive(Clone, Copy, Debug, PartialEq)] #[repr(C)]
pub struct Light { pub kind: u32, pub color: [f32; 3], pub intensity: f32, pub range: f32, pub inner_cone: f32, pub outer_cone: f32, pub cast_shadows: u32 }
unsafe impl Component for Light {}
impl Light { pub const DIRECTIONAL: u32 = 0; pub const POINT: u32 = 1; pub const SPOT: u32 = 2; }

/// Mirrors `IgnisRenderSettings` (also travels in scene files, see `World::save_file_with_render`); change fields freely, the host reads them every frame.
#[derive(Clone, Copy, Debug)] #[repr(C)]
pub struct RenderSettings {
    pub shadows: u32, pub shadow_softness: f32, pub ssao: u32, pub ssao_radius: f32, pub ssao_strength: f32,
    pub bloom: u32, pub bloom_threshold: f32, pub bloom_intensity: f32, pub taa: u32, pub taa_blend: f32,
    pub sky_top: [f32; 3], pub sky_horizon: [f32; 3], pub ground: [f32; 3], pub env_intensity: f32,
    pub implicit_sun: u32, pub draw_background: u32,
}

/// Mirrors `IgnisPostSettings`: tone-mapping controls and depth of field (`Context::post`). The defaults change nothing.
#[derive(Clone, Copy, Debug, PartialEq)] #[repr(C)]
pub struct PostSettings {
    /// Linear scale before tone mapping (1 = none).
    pub exposure: f32,
    /// 1 = none; above 1 steeper around mid grey.
    pub contrast: f32,
    /// 1 = none; 0 = greyscale.
    pub saturation: f32,
    /// 0 = none; 1 = corners fade to black.
    pub vignette: f32,
    /// Depth of field on (1) or off (0).
    pub dof: u32,
    /// Focus distance in metres.
    pub dof_focus: f32,
    /// Metres around the focus that stay sharp.
    pub dof_range: f32,
    /// Blur radius in pixels at full defocus.
    pub dof_blur: f32,
}
impl Default for PostSettings {
    fn default() -> Self { PostSettings { exposure: 1.0, contrast: 1.0, saturation: 1.0, vignette: 0.0, dof: 0, dof_focus: 10.0, dof_range: 2.0, dof_blur: 8.0 } }
}

mod ai_args;
pub use ai_args::AiArgs;
mod det_rng;
pub use det_rng::DetRng;
#[cfg(feature = "plugin")]
mod script;
#[cfg(feature = "plugin")]
pub use script::*;

#[cfg(not(feature = "plugin"))]
pub struct Jobs(*mut ffi::IgnisJobs);
#[cfg(not(feature = "plugin"))]
unsafe impl Send for Jobs {}
#[cfg(not(feature = "plugin"))]
unsafe impl Sync for Jobs {}
#[cfg(not(feature = "plugin"))]
impl Jobs {
    pub fn new(threads: u32) -> Self {
        let p = unsafe { ffi::ignis_jobs_create(threads) };
        assert!(!p.is_null(), "ignis_jobs_create failed");
        Jobs(p)
    }
    pub fn worker_count(&self) -> u32 { unsafe { ffi::ignis_jobs_worker_count(self.0) } }
    /// Runs `f(begin, end)` over `[0, count)` in parallel chunks; blocks until done.
    pub fn parallel_for<F: Fn(usize, usize) + Sync>(&self, count: usize, grain: usize, f: F) -> Result<(), Error> {
        unsafe extern "C" fn tramp<F: Fn(usize, usize) + Sync>(b: usize, e: usize, u: *mut c_void) {
            (*(u as *const F))(b, e)
        }
        check(unsafe { ffi::ignis_jobs_parallel_for(self.0, count, grain, tramp::<F>, &f as *const F as *mut c_void) })
    }
}
#[cfg(not(feature = "plugin"))]
impl Drop for Jobs { fn drop(&mut self) { unsafe { ffi::ignis_jobs_destroy(self.0) } } }

pub struct World(*mut ffi::IgnisWorld, #[cfg_attr(feature = "plugin", allow(dead_code))] bool);
unsafe impl Send for World {}
impl World {
    #[cfg(not(feature = "plugin"))]
    pub fn new() -> Self {
        let p = unsafe { ffi::ignis_world_create() };
        assert!(!p.is_null(), "ignis_world_create failed");
        World(p, true)
    }
    /// Wraps a world owned by someone else (the script host). It is never destroyed by this wrapper.
    ///
    /// # Safety
    /// `p` must be a valid `IgnisWorld*` that outlives the returned value, used from one thread only.
    pub unsafe fn borrow_raw(p: *mut std::ffi::c_void) -> Self { World(p as *mut ffi::IgnisWorld, false) }
    /// Registers the engine's core components (idempotent) and returns their ids.
    pub fn register_core(&mut self) -> Result<Core, Error> {
        let mut c = ffi::IgnisCore { transform: 0, parent: 0, world_matrix: 0, camera: 0, mesh_renderer: 0, name: 0, light: 0 };
        check(unsafe { ffi::ignis_world_register_core(self.0, &mut c) })?;
        Ok(Core { transform: ComponentId(c.transform), parent: ComponentId(c.parent), world_matrix: ComponentId(c.world_matrix),
                  camera: ComponentId(c.camera), mesh_renderer: ComponentId(c.mesh_renderer), name: ComponentId(c.name), light: ComponentId(c.light) })
    }
    /// Recomputes every `WorldMatrix` from `Transform` + `Parent`.
    pub fn propagate_transforms(&mut self) -> Result<(), Error> { check(unsafe { ffi::ignis_propagate_transforms(self.0) }) }
    /// Mutable access to a component in place. The reference is valid until the next structural change to the world.
    pub fn get_mut<T: Component>(&mut self, e: Entity, id: ComponentId) -> Option<&mut T> {
        let p = unsafe { ffi::ignis_component_get(self.0, e.0, id.0) } as *mut T;
        if p.is_null() { None } else { Some(unsafe { &mut *p }) }
    }
    pub fn register<T: Component>(&mut self, name: &str) -> Result<ComponentId, Error> {
        let n = CString::new(name).map_err(|_| Error::InvalidArg)?;
        let mut id = 0u32;
        check(unsafe { ffi::ignis_register_component(self.0, n.as_ptr(), std::mem::size_of::<T>() as u32, std::mem::align_of::<T>() as u32, &mut id) })?;
        Ok(ComponentId(id))
    }
    /// Registers `T` like [`World::register`] and declares its scene (JSON) schema.
    /// Fields must be in range, aligned and non-overlapping; re-registering replaces the field list.
    pub fn register_scene<T: Component>(&mut self, name: &str, fields: &[Field]) -> Result<ComponentId, SceneError> {
        let invalid = || SceneError { kind: Error::InvalidArg, message: "name contains NUL".into() };
        let n = CString::new(name).map_err(|_| invalid())?;
        let names: Vec<CString> = fields.iter().map(|f| CString::new(f.name)).collect::<Result<_, _>>().map_err(|_| invalid())?;
        let mut descs = Vec::with_capacity(fields.len());
        for (f, cn) in fields.iter().zip(&names) {
            let offset = u32::try_from(f.offset).map_err(|_| SceneError { kind: Error::InvalidArg, message: "field offset too large".into() })?;
            descs.push(ffi::IgnisFieldDesc { name: cn.as_ptr(), ty: f.ty as u32, offset, count: f.count });
        }
        let mut id = 0u32;
        scene_check(unsafe {
            ffi::ignis_scene_register(self.0, n.as_ptr(), std::mem::size_of::<T>() as u32, std::mem::align_of::<T>() as u32, descs.as_ptr(), descs.len(), &mut id)
        })?;
        Ok(ComponentId(id))
    }
    /// Serializes the world to a JSON scene. Every component present must have a schema.
    pub fn to_json(&mut self) -> Result<String, SceneError> {
        let mut need = 0usize;
        let mut buf: Vec<u8> = Vec::new();
        loop {
            let r = unsafe { ffi::ignis_scene_to_json(self.0, buf.as_mut_ptr() as *mut c_char, buf.len(), &mut need) };
            match check(r) {
                Ok(()) => { buf.truncate(need - 1); return String::from_utf8(buf).map_err(|_| SceneError { kind: Error::Internal, message: "non-UTF-8 output".into() }); }
                Err(Error::BufferTooSmall) => buf = vec![0u8; need],
                Err(_) => return Err(scene_check(r).unwrap_err()),
            }
        }
    }
    /// Instantiates a JSON scene additively; returns the new entities in file order. On error the world is unchanged.
    pub fn load_json(&mut self, json: &str) -> Result<Vec<Entity>, SceneError> {
        // Every entity needs at least "{}," in the file, so len/2+1 slots can never be too few.
        let mut out = vec![Entity::NONE; json.len() / 2 + 1];
        let mut count = 0usize;
        scene_check(unsafe {
            ffi::ignis_scene_from_json(self.0, json.as_ptr() as *const c_char, json.len(), out.as_mut_ptr() as *mut ffi::IgnisEntity, out.len(), &mut count)
        })?;
        out.truncate(count);
        Ok(out)
    }
    pub fn save_file(&mut self, path: &str) -> Result<(), SceneError> {
        let p = CString::new(path).map_err(|_| SceneError { kind: Error::InvalidArg, message: "path contains NUL".into() })?;
        scene_check(unsafe { ffi::ignis_scene_save_file(self.0, p.as_ptr()) })
    }
    pub fn load_file(&mut self, path: &str) -> Result<usize, SceneError> {
        let p = CString::new(path).map_err(|_| SceneError { kind: Error::InvalidArg, message: "path contains NUL".into() })?;
        let mut count = 0usize;
        scene_check(unsafe { ffi::ignis_scene_load_file(self.0, p.as_ptr(), &mut count) })?;
        Ok(count)
    }
    /// Like [`save_file`](Self::save_file), and also writes `render` as the scene's top-level `"render"` block.
    pub fn save_file_with_render(&mut self, path: &str, render: &RenderSettings) -> Result<(), SceneError> {
        let p = CString::new(path).map_err(|_| SceneError { kind: Error::InvalidArg, message: "path contains NUL".into() })?;
        scene_check(unsafe { ffi::ignis_scene_save_file_ex(self.0, p.as_ptr(), render) })
    }
    /// Like [`load_file`](Self::load_file); a `"render"` block in the file is applied on top of `render` (keys it omits keep
    /// their value). Returns the number of entities created and whether the file had a render block. Nothing changes on error.
    pub fn load_file_with_render(&mut self, path: &str, render: &mut RenderSettings) -> Result<(usize, bool), SceneError> {
        let p = CString::new(path).map_err(|_| SceneError { kind: Error::InvalidArg, message: "path contains NUL".into() })?;
        let (mut count, mut found) = (0usize, 0i32);
        scene_check(unsafe { ffi::ignis_scene_load_file_ex(self.0, p.as_ptr(), &mut count, render, &mut found) })?;
        Ok((count, found != 0))
    }
    pub fn spawn(&mut self) -> Result<Entity, Error> {
        let mut e = ffi::IgnisEntity { index: 0, generation: 0 };
        check(unsafe { ffi::ignis_entity_create(self.0, &mut e) })?;
        Ok(Entity(e))
    }
    pub fn despawn(&mut self, e: Entity) -> Result<(), Error> { check(unsafe { ffi::ignis_entity_destroy(self.0, e.0) }) }
    pub fn alive(&self, e: Entity) -> bool { unsafe { ffi::ignis_entity_alive(self.0, e.0) != 0 } }
    pub fn len(&self) -> usize { unsafe { ffi::ignis_entity_count(self.0) } }
    pub fn is_empty(&self) -> bool { self.len() == 0 }
    pub fn add<T: Component>(&mut self, e: Entity, id: ComponentId, v: T) -> Result<(), Error> {
        check(unsafe { ffi::ignis_component_add(self.0, e.0, id.0, &v as *const T as *const c_void) })
    }
    pub fn remove(&mut self, e: Entity, id: ComponentId) -> Result<(), Error> { check(unsafe { ffi::ignis_component_remove(self.0, e.0, id.0) }) }
    pub fn get<T: Component>(&self, e: Entity, id: ComponentId) -> Option<T> {
        let p = unsafe { ffi::ignis_component_get(self.0, e.0, id.0) } as *const T;
        if p.is_null() { None } else { Some(unsafe { std::ptr::read(p) }) }
    }
}
#[cfg(not(feature = "plugin"))]
impl Default for World { fn default() -> Self { Self::new() } }
#[cfg(not(feature = "plugin"))]
impl Drop for World { fn drop(&mut self) { if self.1 { unsafe { ffi::ignis_world_destroy(self.0) } } } }

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[derive(Clone, Copy, Debug, PartialEq)]
    #[repr(C)]
    struct Health(f32, u32);
    unsafe impl Component for Health {}

    #[test]
    fn version() { assert_eq!(abi_version(), (0, 4)); }

    #[test]
    fn render_settings_travel_in_scene_files() {
        let fields = [Field::new("hp", FieldType::F32, 0), Field::new("lvl", FieldType::U32, 4)];
        let mut w = World::new();
        let h = w.register_scene::<Health>("Health", &fields).unwrap();
        let e = w.spawn().unwrap();
        w.add(e, h, Health(1.0, 2)).unwrap();
        let rs = RenderSettings {
            shadows: 1, shadow_softness: 1.5, ssao: 1, ssao_radius: 0.6, ssao_strength: 1.0, bloom: 1, bloom_threshold: 2.5,
            bloom_intensity: 0.35, taa: 0, taa_blend: 0.1, sky_top: [0.1, 0.2, 0.3], sky_horizon: [0.7, 0.8, 0.9], ground: [0.2, 0.2, 0.2],
            env_intensity: 1.0, implicit_sun: 1, draw_background: 0,
        };
        let path = std::env::temp_dir().join(format!("ignis_rs_render_{}.json", std::process::id()));
        let path = path.to_str().unwrap();
        w.save_file_with_render(path, &rs).unwrap();
        let mut back = RenderSettings { ssao: 0, bloom: 0, bloom_threshold: 1.0, ..rs };
        let mut w2 = World::new();
        w2.register_scene::<Health>("Health", &fields).unwrap();
        let (n, found) = w2.load_file_with_render(path, &mut back).unwrap();
        assert_eq!((n, found), (1, true));
        assert_eq!((back.ssao, back.bloom, back.bloom_threshold, back.sky_top), (1, 1, 2.5, [0.1, 0.2, 0.3]));
        // a bad block is rejected and nothing is loaded
        std::fs::write(path, r#"{"version":1,"entities":[{}],"render":{"bloom":7}}"#).unwrap();
        let mut again = back;
        assert!(w2.load_file_with_render(path, &mut again).is_err() && w2.len() == 1);
        std::fs::remove_file(path).ok();
    }

    #[test]
    fn ecs_roundtrip() {
        let mut w = World::new();
        let h = w.register::<Health>("Health").unwrap();
        let e = w.spawn().unwrap();
        w.add(e, h, Health(99.5, 7)).unwrap();
        assert_eq!(w.get::<Health>(e, h), Some(Health(99.5, 7)));
        w.despawn(e).unwrap();
        assert!(!w.alive(e));
        assert_eq!(w.despawn(e), Err(Error::StaleEntity));
        assert!(w.is_empty());
    }

    #[derive(Clone, Copy, Debug, PartialEq)]
    #[repr(C)]
    struct Node { pos: [f32; 3], scale: f32, parent: Entity, active: bool, id: u64 }
    unsafe impl Component for Node {}

    fn node_fields() -> [Field; 5] {
        use std::mem::offset_of;
        [
            Field::new("pos", FieldType::F32, offset_of!(Node, pos)).array(3),
            Field::new("scale", FieldType::F32, offset_of!(Node, scale)),
            Field::new("parent", FieldType::Entity, offset_of!(Node, parent)),
            Field::new("active", FieldType::Bool, offset_of!(Node, active)),
            Field::new("id", FieldType::U64, offset_of!(Node, id)),
        ]
    }

    #[test]
    fn scene_roundtrip() {
        let mut a = World::new();
        let node = a.register_scene::<Node>("Node", &node_fields()).unwrap();
        let root = a.spawn().unwrap();
        let kid = a.spawn().unwrap();
        a.add(root, node, Node { pos: [1.0, 2.5, -3.0], scale: 0.1, parent: Entity::NONE, active: true, id: 42 }).unwrap();
        a.add(kid, node, Node { pos: [0.0; 3], scale: 2.0, parent: root, active: false, id: 7 }).unwrap();
        let json = a.to_json().unwrap();
        assert!(json.contains("\"scale\": 0.1"), "{json}");

        let mut b = World::new();
        let nb = b.register_scene::<Node>("Node", &node_fields()).unwrap();
        let ents = b.load_json(&json).unwrap();
        assert_eq!(ents.len(), 2);
        assert_eq!(b.to_json().unwrap(), json);
        let (n0, n1) = (b.get::<Node>(ents[0], nb).unwrap(), b.get::<Node>(ents[1], nb).unwrap());
        let (r, k) = if n0.parent == Entity::NONE || !b.alive(n0.parent) { (n0, n1) } else { (n1, n0) };
        assert_eq!(r.pos, [1.0, 2.5, -3.0]);
        assert_eq!((r.scale, r.id, r.active), (0.1, 42, true));
        assert!(b.alive(k.parent) && b.get::<Node>(k.parent, nb) == Some(r));
    }

    #[test]
    fn scene_errors() {
        let mut w = World::new();
        w.register_scene::<Node>("Node", &node_fields()).unwrap();
        let e = w.load_json(r#"{"version":1,"entities":[{"components":{"Node":{"scale":"x"}}}]}"#).unwrap_err();
        assert_eq!(e.kind, Error::Scene);
        assert!(e.message.contains("Node.scale"), "{e}");
        assert!(w.is_empty());
        let bad = [Field::new("a", FieldType::F64, 0), Field::new("b", FieldType::F32, 4)];
        #[derive(Clone, Copy)] #[repr(C)] struct Two(f64);
        unsafe impl Component for Two {}
        assert_eq!(w.register_scene::<Two>("Two", &bad).unwrap_err().kind, Error::Scene);
    }

    #[test]
    fn core_components() {
        let mut w = World::new();
        let c = w.register_core().unwrap();
        let a = w.spawn().unwrap();
        let b = w.spawn().unwrap();
        w.add(a, c.transform, Transform::from_position([1.0, 2.0, 3.0])).unwrap();
        w.add(b, c.transform, Transform::from_position([0.0, 1.0, 0.0])).unwrap();
        w.add(b, c.parent, Parent { entity: a }).unwrap();
        w.add(b, c.world_matrix, WorldMatrix { m: [0.0; 16] }).unwrap();
        w.add(a, c.world_matrix, WorldMatrix { m: [0.0; 16] }).unwrap();
        w.propagate_transforms().unwrap();
        let m = w.get::<WorldMatrix>(b, c.world_matrix).unwrap().m;
        assert_eq!((m[12], m[13], m[14]), (1.0, 3.0, 3.0));
        w.get_mut::<Transform>(a, c.transform).unwrap().position[0] = 5.0;
        w.propagate_transforms().unwrap();
        assert_eq!(w.get::<WorldMatrix>(b, c.world_matrix).unwrap().m[12], 5.0);
        assert!(w.to_json().unwrap().contains("Transform"));
    }

    #[test]
    fn jobs_parallel_for() {
        let j = Jobs::new(3);
        let total = AtomicUsize::new(0);
        j.parallel_for(10_000, 64, |b, e| { total.fetch_add(e - b, Ordering::Relaxed); }).unwrap();
        assert_eq!(total.load(Ordering::Relaxed), 10_000);
    }
}
