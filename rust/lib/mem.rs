use crate::intrinsics;

pub fn size_of<T>() -> usize { intrinsics::size_of::<T>() }
pub fn align_of<T>() -> usize { intrinsics::align_of::<T>() }
pub fn size_of_val<T: ?Sized>(v: &T) -> usize { intrinsics::size_of_val(v) }
pub fn drop<T>(_x: T) {}
pub fn forget<T>(x: T) { intrinsics::forget(x) }
pub fn swap<T>(a: &mut T, b: &mut T) {
    unsafe {
        let t = crate::ptr::read(a as *const T);
        crate::ptr::write(a as *mut T, crate::ptr::read(b as *const T));
        crate::ptr::write(b as *mut T, t);
    }
}
pub fn replace<T>(dest: &mut T, src: T) -> T {
    unsafe {
        let old = crate::ptr::read(dest as *const T);
        crate::ptr::write(dest as *mut T, src);
        old
    }
}
pub fn take<T: Default>(dest: &mut T) -> T { replace(dest, T::default()) }
pub unsafe fn transmute<T, U>(v: T) -> U { intrinsics::transmute::<T, U>(v) }
pub unsafe fn zeroed<T>() -> T {
    let n = intrinsics::size_of::<T>();
    let p = crate::sys::calloc(1, if n == 0 { 1 } else { n }) as *const T;
    intrinsics::ptr_read(p)
}
pub unsafe fn uninitialized<T>() -> T { zeroed() }
pub fn discriminant<T>(v: &T) -> Discriminant<T> { Discriminant(intrinsics::discriminant(v), crate::marker::PhantomData) }

pub struct Discriminant<T>(i64, crate::marker::PhantomData<T>);
impl<T> PartialEq for Discriminant<T> { fn eq(&self, other: &Self) -> bool { self.0 == other.0 } }
impl<T> Eq for Discriminant<T> {}
impl<T> Clone for Discriminant<T> { fn clone(&self) -> Self { Discriminant(self.0, crate::marker::PhantomData) } }
impl<T> Copy for Discriminant<T> {}
impl<T> crate::hash::Hash for Discriminant<T> { fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { self.0.hash(state) } }
impl<T> crate::fmt::Debug for Discriminant<T> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { write!(f, "Discriminant({})", self.0) }
}

pub struct ManuallyDrop<T> { value: T }
impl<T> ManuallyDrop<T> {
    pub fn new(value: T) -> ManuallyDrop<T> { ManuallyDrop { value: value } }
    pub fn into_inner(slot: ManuallyDrop<T>) -> T { slot.value }
}
impl<T> crate::ops::Deref for ManuallyDrop<T> { type Target = T; fn deref(&self) -> &T { &self.value } }
impl<T> crate::ops::DerefMut for ManuallyDrop<T> { fn deref_mut(&mut self) -> &mut T { &mut self.value } }
