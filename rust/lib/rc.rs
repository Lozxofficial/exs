// Rc: a shared pointer with a count. The count goes up on clone and never
// down (nothing is dropped), so strong_count reports clones made so far.
use crate::fmt;
use crate::ops::Deref;

struct RcBox<T: ?Sized> { strong: crate::cell::Cell<usize>, weak: crate::cell::Cell<usize>, value: T }
pub struct Rc<T: ?Sized> { ptr: *mut RcBox<T> }
pub struct Weak<T: ?Sized> { ptr: *mut RcBox<T> }

impl<T> Rc<T> {
    pub fn new(value: T) -> Rc<T> {
        let b = crate::boxed::Box::new(RcBox { strong: crate::cell::Cell::new(1), weak: crate::cell::Cell::new(0), value: value });
        Rc { ptr: crate::boxed::Box::into_raw(b) }
    }
    pub fn try_unwrap(this: Rc<T>) -> Result<T, Rc<T>> {
        if Rc::strong_count(&this) == 1 { Ok(unsafe { crate::ptr::read(&(*this.ptr).value as *const T) }) } else { Err(this) }
    }
    pub fn into_inner(this: Rc<T>) -> Option<T> { match Rc::try_unwrap(this) { Ok(v) => Some(v), Err(_) => None } }
    pub fn unwrap_or_clone(this: Rc<T>) -> T where T: Clone { (*this).clone() }
    pub fn new_cyclic<F: FnOnce(&Weak<T>) -> T>(f: F) -> Rc<T> {
        unsafe {
            let p = crate::alloc::alloc_array::<RcBox<T>>(1);
            crate::ptr::write(&mut (*p).strong as *mut crate::cell::Cell<usize>, crate::cell::Cell::new(1));
            crate::ptr::write(&mut (*p).weak as *mut crate::cell::Cell<usize>, crate::cell::Cell::new(1));
            let w = Weak { ptr: p };
            let v = f(&w);
            crate::ptr::write(&mut (*p).value as *mut T, v);
            Rc { ptr: p }
        }
    }
}
impl<T: ?Sized> Rc<T> {
    fn inner(&self) -> &RcBox<T> { unsafe { &*self.ptr } }
    pub fn strong_count(this: &Rc<T>) -> usize { this.inner().strong.get() }
    pub fn weak_count(this: &Rc<T>) -> usize { this.inner().weak.get() }
    pub fn ptr_eq(a: &Rc<T>, b: &Rc<T>) -> bool { (a.ptr as *const u8) == (b.ptr as *const u8) }
    pub fn downgrade(this: &Rc<T>) -> Weak<T> { let i = this.inner(); i.weak.set(i.weak.get() + 1); Weak { ptr: this.ptr } }
    pub fn get_mut(this: &mut Rc<T>) -> Option<&mut T> { if Rc::strong_count(this) == 1 { Some(unsafe { &mut (*this.ptr).value }) } else { None } }
    pub fn as_ptr(this: &Rc<T>) -> *const T { unsafe { &(*this.ptr).value as *const T } }
}
impl<T: Clone> Rc<T> {
    pub fn make_mut(this: &mut Rc<T>) -> &mut T {
        if Rc::strong_count(this) != 1 { *this = Rc::new((**this).clone()); }
        unsafe { &mut (*this.ptr).value }
    }
}
impl<T: ?Sized> Clone for Rc<T> {
    fn clone(&self) -> Rc<T> { let i = self.inner(); i.strong.set(i.strong.get() + 1); Rc { ptr: self.ptr } }
}
impl<T: ?Sized> Deref for Rc<T> { type Target = T; fn deref(&self) -> &T { &self.inner().value } }
impl<T: ?Sized> AsRef<T> for Rc<T> { fn as_ref(&self) -> &T { &self.inner().value } }
impl<T: ?Sized> crate::borrow::Borrow<T> for Rc<T> { fn borrow(&self) -> &T { &self.inner().value } }
impl<T: Default> Default for Rc<T> { fn default() -> Rc<T> { Rc::new(T::default()) } }
impl<T: ?Sized + fmt::Display> fmt::Display for Rc<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Display::fmt(&**self, f) } }
impl<T: ?Sized + fmt::Debug> fmt::Debug for Rc<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(&**self, f) } }
impl<T: ?Sized + PartialEq> PartialEq for Rc<T> { fn eq(&self, other: &Rc<T>) -> bool { **self == **other } }
impl<T: ?Sized + Eq> Eq for Rc<T> {}
impl<T: ?Sized + PartialOrd> PartialOrd for Rc<T> { fn partial_cmp(&self, other: &Rc<T>) -> Option<crate::cmp::Ordering> { (**self).partial_cmp(&**other) } }
impl<T: ?Sized + Ord> Ord for Rc<T> { fn cmp(&self, other: &Rc<T>) -> crate::cmp::Ordering { (**self).cmp(&**other) } }
impl<T: ?Sized + crate::hash::Hash> crate::hash::Hash for Rc<T> { fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { (**self).hash(state) } }
impl<T> From<T> for Rc<T> { fn from(v: T) -> Rc<T> { Rc::new(v) } }
impl<'a> From<&'a str> for Rc<str> {
    fn from(s: &'a str) -> Rc<str> {
        unsafe {
            let n = s.len();
            let p = crate::alloc::alloc_bytes(16 + n);
            crate::ptr::write(p as *mut usize, 1);
            crate::ptr::write((p as *mut usize).add(1), 0);
            crate::sys::memcpy(p.add(16), s.as_ptr(), n);
            Rc { ptr: crate::intrinsics::transmute::<(*mut u8, usize), *mut RcBox<str>>((p, n)) }
        }
    }
}

impl<T: ?Sized> Weak<T> {
    pub fn upgrade(&self) -> Option<Rc<T>> {
        if (self.ptr as *const u8).is_null() { return None; }
        let i = unsafe { &*self.ptr };
        if i.strong.get() == 0 { return None; }
        i.strong.set(i.strong.get() + 1);
        Some(Rc { ptr: self.ptr })
    }
    pub fn strong_count(&self) -> usize { if (self.ptr as *const u8).is_null() { 0 } else { unsafe { (*self.ptr).strong.get() } } }
}
impl<T> Weak<T> { pub fn new() -> Weak<T> { Weak { ptr: 0 as *mut RcBox<T> } } }
impl<T: ?Sized> Clone for Weak<T> { fn clone(&self) -> Weak<T> { Weak { ptr: self.ptr } } }
impl<T: ?Sized> fmt::Debug for Weak<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.write_str("(Weak)") } }
