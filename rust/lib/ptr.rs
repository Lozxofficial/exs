use crate::intrinsics;

pub unsafe fn read<T>(p: *const T) -> T { intrinsics::ptr_read(p) }
pub unsafe fn write<T>(p: *mut T, v: T) { intrinsics::ptr_write(p, v) }
pub unsafe fn copy<T>(src: *const T, dst: *mut T, count: usize) {
    crate::sys::memmove(dst as *mut u8, src as *const u8, count * intrinsics::size_of::<T>());
}
pub unsafe fn copy_nonoverlapping<T>(src: *const T, dst: *mut T, count: usize) {
    crate::sys::memcpy(dst as *mut u8, src as *const u8, count * intrinsics::size_of::<T>());
}
pub fn null<T>() -> *const T { 0 as *const T }
pub fn null_mut<T>() -> *mut T { 0 as *mut T }
pub fn eq<T: ?Sized>(a: *const T, b: *const T) -> bool { (a as *const u8) == (b as *const u8) }
pub unsafe fn drop_in_place<T: ?Sized>(_p: *mut T) {}
pub unsafe fn swap<T>(a: *mut T, b: *mut T) { let t = read(a as *const T); write(a, read(b as *const T)); write(b, t); }
pub unsafe fn replace<T>(dst: *mut T, v: T) -> T { let old = read(dst as *const T); write(dst, v); old }

impl<T> *const T {
    pub fn is_null(self) -> bool { (self as *const u8 as usize) == 0 }
    pub unsafe fn add(self, n: usize) -> *const T { intrinsics::ptr_offset(self, n as isize) }
    pub unsafe fn sub(self, n: usize) -> *const T { intrinsics::ptr_offset(self, 0 - (n as isize)) }
    pub unsafe fn offset(self, n: isize) -> *const T { intrinsics::ptr_offset(self, n) }
    pub fn wrapping_add(self, n: usize) -> *const T { intrinsics::ptr_offset(self, n as isize) }
    pub unsafe fn read(self) -> T { intrinsics::ptr_read(self) }
    pub unsafe fn offset_from(self, origin: *const T) -> isize {
        ((self as usize as isize) - (origin as usize as isize)) / (intrinsics::size_of::<T>() as isize)
    }
    pub unsafe fn as_ref<'a>(self) -> crate::option::Option<&'a T> {
        if self.is_null() { crate::option::Option::None } else { crate::option::Option::Some(&*self) }
    }
    pub fn cast<U>(self) -> *const U { self as *const U }
}
impl<T> *mut T {
    pub fn is_null(self) -> bool { (self as *const u8 as usize) == 0 }
    pub unsafe fn add(self, n: usize) -> *mut T { intrinsics::ptr_offset(self as *const T, n as isize) as *mut T }
    pub unsafe fn sub(self, n: usize) -> *mut T { intrinsics::ptr_offset(self as *const T, 0 - (n as isize)) as *mut T }
    pub unsafe fn offset(self, n: isize) -> *mut T { intrinsics::ptr_offset(self as *const T, n) as *mut T }
    pub fn wrapping_add(self, n: usize) -> *mut T { intrinsics::ptr_offset(self as *const T, n as isize) as *mut T }
    pub unsafe fn read(self) -> T { intrinsics::ptr_read(self as *const T) }
    pub unsafe fn write(self, v: T) { intrinsics::ptr_write(self, v) }
    pub unsafe fn as_mut<'a>(self) -> crate::option::Option<&'a mut T> {
        if self.is_null() { crate::option::Option::None } else { crate::option::Option::Some(&mut *self) }
    }
    pub fn cast<U>(self) -> *mut U { self as *mut U }
}

pub struct NonNull<T: ?Sized> { pointer: *const T }
