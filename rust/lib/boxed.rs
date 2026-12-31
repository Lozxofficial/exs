use crate::fmt;
use crate::ops::{Deref, DerefMut};

#[lang = "Box"]
pub struct Box<T: ?Sized> { ptr: *mut T }

impl<T> Box<T> {
    pub fn new(x: T) -> Box<T> {
        unsafe {
            let p = crate::alloc::alloc_array::<T>(1);
            crate::ptr::write(p, x);
            Box { ptr: p }
        }
    }
    pub fn pin(x: T) -> Box<T> { Box::new(x) }
    pub fn into_inner(b: Box<T>) -> T { unsafe { crate::ptr::read(b.ptr as *const T) } }
    pub fn leak<'a>(b: Box<T>) -> &'a mut T { unsafe { &mut *b.ptr } }
    pub fn into_raw(b: Box<T>) -> *mut T { b.ptr }
    pub unsafe fn from_raw(p: *mut T) -> Box<T> { Box { ptr: p } }
}
impl<T: ?Sized> Box<T> {
    pub fn as_ref(&self) -> &T { unsafe { &*self.ptr } }
    pub fn as_mut(&mut self) -> &mut T { unsafe { &mut *self.ptr } }
}
impl<T: ?Sized> Deref for Box<T> { type Target = T; fn deref(&self) -> &T { unsafe { &*self.ptr } } }
impl<T: ?Sized> DerefMut for Box<T> { fn deref_mut(&mut self) -> &mut T { unsafe { &mut *self.ptr } } }
impl<T: Clone> Clone for Box<T> { fn clone(&self) -> Box<T> { Box::new((**self).clone()) } }
impl<T: Default> Default for Box<T> { fn default() -> Box<T> { Box::new(T::default()) } }
impl<T: ?Sized + PartialEq> PartialEq for Box<T> { fn eq(&self, other: &Box<T>) -> bool { PartialEq::eq(&**self, &**other) } }
impl<T: ?Sized + Eq> Eq for Box<T> {}
impl<T: ?Sized + PartialOrd> PartialOrd for Box<T> {
    fn partial_cmp(&self, other: &Box<T>) -> Option<crate::cmp::Ordering> { PartialOrd::partial_cmp(&**self, &**other) }
}
impl<T: ?Sized + Ord> Ord for Box<T> { fn cmp(&self, other: &Box<T>) -> crate::cmp::Ordering { Ord::cmp(&**self, &**other) } }
impl<T: ?Sized + fmt::Display> fmt::Display for Box<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Display::fmt(&**self, f) } }
impl<T: ?Sized + fmt::Debug> fmt::Debug for Box<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(&**self, f) } }
impl<T: ?Sized + crate::hash::Hash> crate::hash::Hash for Box<T> {
    fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { (**self).hash(state) }
}
impl<T> From<T> for Box<T> { fn from(t: T) -> Box<T> { Box::new(t) } }
impl<T: ?Sized> AsRef<T> for Box<T> { fn as_ref(&self) -> &T { unsafe { &*self.ptr } } }
impl<I: Iterator + ?Sized> Iterator for Box<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> { (**self).next() }
}
impl From<&str> for Box<str> {
    fn from(s: &str) -> Box<str> {
        unsafe {
            let p = crate::alloc::alloc_bytes(s.len());
            crate::sys::memcpy(p, s.as_ptr(), s.len());
            Box { ptr: crate::intrinsics::make_str(p, s.len()) as *const str as *mut str }
        }
    }
}
