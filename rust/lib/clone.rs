pub trait Clone {
    fn clone(&self) -> Self;
    fn clone_from(&mut self, source: &Self) where Self: Sized { *self = source.clone(); }
}
impl Clone for __Int { fn clone(&self) -> Self { *self } }
impl Clone for __Float { fn clone(&self) -> Self { *self } }
impl Clone for bool { fn clone(&self) -> bool { *self } }
impl Clone for char { fn clone(&self) -> char { *self } }
impl Clone for () { fn clone(&self) -> () { () } }
impl<'a, T: ?Sized> Clone for &'a T { fn clone(&self) -> &'a T { *self } }
impl<T: ?Sized> Clone for *const T { fn clone(&self) -> *const T { *self } }
impl<T: ?Sized> Clone for *mut T { fn clone(&self) -> *mut T { *self } }
impl<T: Clone, const N: usize> Clone for [T; N] {
    fn clone(&self) -> Self {
        unsafe {
            let mut out: Self = crate::mem::zeroed();
            let src: &[T] = self;
            let dst: &mut [T] = &mut out;
            let mut i = 0;
            while i < src.len() { crate::ptr::write(&mut dst[i] as *mut T, src[i].clone()); i += 1; }
            out
        }
    }
}
