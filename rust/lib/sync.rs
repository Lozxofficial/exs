// Single-threaded stand-ins: Arc is Rc, Mutex and RwLock never block.
pub use crate::rc::Rc as Arc;
pub use crate::rc::Weak;
use crate::ops::{Deref, DerefMut};

pub struct Mutex<T: ?Sized> { v: T }
pub struct MutexGuard<'a, T: ?Sized + 'a> { p: &'a mut T }
impl<T> Mutex<T> {
    pub const fn new(v: T) -> Mutex<T> { Mutex { v: v } }
    pub fn into_inner(self) -> LockResult<T> { Ok(self.v) }
}
impl<T: ?Sized> Mutex<T> {
    pub fn lock(&self) -> LockResult<MutexGuard<T>> { Ok(MutexGuard { p: unsafe { &mut *(&self.v as *const T as *mut T) } }) }
    pub fn try_lock(&self) -> LockResult<MutexGuard<T>> { self.lock() }
    pub fn get_mut(&mut self) -> LockResult<&mut T> { Ok(&mut self.v) }
}
impl<'a, T: ?Sized> Deref for MutexGuard<'a, T> { type Target = T; fn deref(&self) -> &T { &*self.p } }
impl<'a, T: ?Sized> DerefMut for MutexGuard<'a, T> { fn deref_mut(&mut self) -> &mut T { &mut *self.p } }
impl<T: ?Sized + crate::fmt::Debug> crate::fmt::Debug for Mutex<T> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.debug_struct("Mutex").field("data", &&self.v).field("poisoned", &false).finish_non_exhaustive() }
}
impl<T: Default> Default for Mutex<T> { fn default() -> Mutex<T> { Mutex::new(T::default()) } }
pub type RwLock<T> = Mutex<T>;
impl<T: ?Sized> Mutex<T> {
    pub fn read(&self) -> LockResult<MutexGuard<T>> { self.lock() }
    pub fn write(&self) -> LockResult<MutexGuard<T>> { self.lock() }
}
#[derive(Debug)]
pub struct PoisonError<T> { guard: T }
impl<T> PoisonError<T> { pub fn into_inner(self) -> T { self.guard } }
pub type LockResult<T> = Result<T, PoisonError<T>>;

pub mod atomic {
    use crate::cell::Cell;
    #[derive(Clone, Copy, Debug, PartialEq, Eq)]
    pub enum Ordering { Relaxed, Release, Acquire, AcqRel, SeqCst }
    pub struct AtomicUsize { v: Cell<usize> }
    impl AtomicUsize {
        pub const fn new(v: usize) -> AtomicUsize { AtomicUsize { v: Cell::new(v) } }
        pub fn load(&self, _o: Ordering) -> usize { self.v.get() }
        pub fn store(&self, v: usize, _o: Ordering) { self.v.set(v) }
        pub fn fetch_add(&self, d: usize, _o: Ordering) -> usize { let x = self.v.get(); self.v.set(x + d); x }
        pub fn fetch_sub(&self, d: usize, _o: Ordering) -> usize { let x = self.v.get(); self.v.set(x - d); x }
        pub fn swap(&self, v: usize, _o: Ordering) -> usize { self.v.replace(v) }
    }
    pub struct AtomicI32 { v: Cell<i32> }
    impl AtomicI32 {
        pub const fn new(v: i32) -> AtomicI32 { AtomicI32 { v: Cell::new(v) } }
        pub fn load(&self, _o: Ordering) -> i32 { self.v.get() }
        pub fn store(&self, v: i32, _o: Ordering) { self.v.set(v) }
        pub fn fetch_add(&self, d: i32, _o: Ordering) -> i32 { let x = self.v.get(); self.v.set(x + d); x }
    }
    pub struct AtomicU64 { v: Cell<u64> }
    impl AtomicU64 {
        pub const fn new(v: u64) -> AtomicU64 { AtomicU64 { v: Cell::new(v) } }
        pub fn load(&self, _o: Ordering) -> u64 { self.v.get() }
        pub fn store(&self, v: u64, _o: Ordering) { self.v.set(v) }
        pub fn fetch_add(&self, d: u64, _o: Ordering) -> u64 { let x = self.v.get(); self.v.set(x + d); x }
    }
    pub struct AtomicBool { v: Cell<bool> }
    impl AtomicBool {
        pub const fn new(v: bool) -> AtomicBool { AtomicBool { v: Cell::new(v) } }
        pub fn load(&self, _o: Ordering) -> bool { self.v.get() }
        pub fn store(&self, v: bool, _o: Ordering) { self.v.set(v) }
        pub fn swap(&self, v: bool, _o: Ordering) -> bool { self.v.replace(v) }
    }
}
