//! Safe-ish Rust wrapper over the Ignis Core ABI (`include/ignis/ignis.h`).
use std::ffi::{c_char, c_void, CString};

#[allow(non_camel_case_types)]
mod ffi {
    use super::*;
    #[repr(C)] pub struct IgnisJobs { _p: [u8; 0] }
    #[repr(C)] pub struct IgnisWorld { _p: [u8; 0] }
    #[repr(C)] #[derive(Clone, Copy, Debug, PartialEq, Eq)]
    pub struct IgnisEntity { pub index: u32, pub generation: u32 }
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
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Error { InvalidArg, StaleEntity, Internal }
fn check(r: i32) -> Result<(), Error> {
    match r { 0 => Ok(()), 1 => Err(Error::InvalidArg), 2 => Err(Error::StaleEntity), _ => Err(Error::Internal) }
}

pub fn abi_version() -> (u16, u16) {
    let v = unsafe { ffi::ignis_abi_version() };
    ((v >> 16) as u16, (v & 0xffff) as u16)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Entity(ffi::IgnisEntity);
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ComponentId(u32);

/// Marker for plain-old-data components (memcpy-safe, align <= 16, size > 0).
///
/// # Safety
/// Implementors must be `#[repr(C)]`, contain no pointers/Drop types, and have size > 0.
pub unsafe trait Component: Copy + 'static {}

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
    fn version() { assert_eq!(abi_version(), (0, 1)); }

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

    #[test]
    fn jobs_parallel_for() {
        let j = Jobs::new(3);
        let total = AtomicUsize::new(0);
        j.parallel_for(10_000, 64, |b, e| { total.fetch_add(e - b, Ordering::Relaxed); }).unwrap();
        assert_eq!(total.load(Ordering::Relaxed), 10_000);
    }
}
