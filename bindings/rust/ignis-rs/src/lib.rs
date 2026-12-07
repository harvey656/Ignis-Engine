//! Safe-ish Rust wrapper over the Ignis Core ABI (`include/ignis/ignis.h`).
use std::ffi::{c_char, c_void, CStr, CString};

#[allow(non_camel_case_types)]
mod ffi {
    use super::*;
    #[repr(C)] pub struct IgnisJobs { _p: [u8; 0] }
    #[repr(C)] pub struct IgnisWorld { _p: [u8; 0] }
    #[repr(C)] #[derive(Clone, Copy, Debug, PartialEq, Eq)]
    pub struct IgnisEntity { pub index: u32, pub generation: u32 }
    #[repr(C)] pub struct IgnisFieldDesc { pub name: *const c_char, pub ty: u32, pub offset: u32, pub count: u32 }
    pub type RangeFn = unsafe extern "C" fn(usize, usize, *mut c_void);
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
        pub fn ignis_last_error() -> *const c_char;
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

pub struct Jobs(*mut ffi::IgnisJobs);
unsafe impl Send for Jobs {}
unsafe impl Sync for Jobs {}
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
impl Drop for Jobs { fn drop(&mut self) { unsafe { ffi::ignis_jobs_destroy(self.0) } } }

pub struct World(*mut ffi::IgnisWorld);
unsafe impl Send for World {}
impl World {
    pub fn new() -> Self {
        let p = unsafe { ffi::ignis_world_create() };
        assert!(!p.is_null(), "ignis_world_create failed");
        World(p)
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
impl Default for World { fn default() -> Self { Self::new() } }
impl Drop for World { fn drop(&mut self) { unsafe { ffi::ignis_world_destroy(self.0) } } }

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[derive(Clone, Copy, Debug, PartialEq)]
    #[repr(C)]
    struct Health(f32, u32);
    unsafe impl Component for Health {}

    #[test]
    fn version() { assert_eq!(abi_version(), (0, 3)); }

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
    fn jobs_parallel_for() {
        let j = Jobs::new(3);
        let total = AtomicUsize::new(0);
        j.parallel_for(10_000, 64, |b, e| { total.fetch_add(e - b, Ordering::Relaxed); }).unwrap();
        assert_eq!(total.load(Ordering::Relaxed), 10_000);
    }
}
