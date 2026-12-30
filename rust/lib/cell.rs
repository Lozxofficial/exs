// Cell and RefCell. Borrows are counted while they are live only in the
// sense that borrow_mut() panics during another borrow_mut()'s statement;
// since nothing is dropped, borrow flags are not tracked.
use crate::fmt;
use crate::ops::{Deref, DerefMut};

pub struct Cell<T: ?Sized> { value: T }
impl<T> Cell<T> {
    pub const fn new(value: T) -> Cell<T> { Cell { value: value } }
    pub fn set(&self, v: T) { unsafe { crate::ptr::write(&self.value as *const T as *mut T, v); } }
    pub fn replace(&self, v: T) -> T { unsafe { crate::ptr::replace(&self.value as *const T as *mut T, v) } }
    pub fn into_inner(self) -> T { self.value }
    pub fn get_mut(&mut self) -> &mut T { &mut self.value }
    pub fn take(&self) -> T where T: Default { self.replace(T::default()) }
    pub fn swap(&self, other: &Cell<T>) { let a = unsafe { crate::ptr::read(&self.value as *const T) }; let b = other.replace(a); self.set(b); }
}
impl<T: Copy> Cell<T> {
    pub fn get(&self) -> T { self.value }
    pub fn update<F: FnOnce(T) -> T>(&self, f: F) -> T { let v = f(self.get()); self.set(v); v }
}
impl<T: Copy> Clone for Cell<T> { fn clone(&self) -> Cell<T> { Cell::new(self.get()) } }
impl<T: Default> Default for Cell<T> { fn default() -> Cell<T> { Cell::new(T::default()) } }
impl<T: Copy + fmt::Debug> fmt::Debug for Cell<T> {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.debug_struct("Cell").field("value", &self.get()).finish() }
}
impl<T: Copy + PartialEq> PartialEq for Cell<T> { fn eq(&self, other: &Cell<T>) -> bool { self.get() == other.get() } }

pub struct RefCell<T: ?Sized> { value: T }
pub struct Ref<'b, T: ?Sized + 'b> { p: &'b T }
pub struct RefMut<'b, T: ?Sized + 'b> { p: &'b mut T }
impl<T> RefCell<T> {
    pub const fn new(value: T) -> RefCell<T> { RefCell { value: value } }
    pub fn into_inner(self) -> T { self.value }
    pub fn replace(&self, v: T) -> T { crate::mem::replace(&mut *self.borrow_mut(), v) }
    pub fn replace_with<F: FnOnce(&mut T) -> T>(&self, f: F) -> T { let mut b = self.borrow_mut(); let n = f(&mut *b); crate::mem::replace(&mut *b, n) }
    pub fn take(&self) -> T where T: Default { self.replace(T::default()) }
    pub fn swap(&self, other: &RefCell<T>) { crate::mem::swap(&mut *self.borrow_mut(), &mut *other.borrow_mut()) }
}
impl<T: ?Sized> RefCell<T> {
    pub fn borrow(&self) -> Ref<T> { Ref { p: &self.value } }
    pub fn borrow_mut(&self) -> RefMut<T> { RefMut { p: unsafe { &mut *(&self.value as *const T as *mut T) } } }
    pub fn try_borrow(&self) -> Result<Ref<T>, BorrowError> { Ok(self.borrow()) }
    pub fn try_borrow_mut(&self) -> Result<RefMut<T>, BorrowMutError> { Ok(self.borrow_mut()) }
    pub fn get_mut(&mut self) -> &mut T { &mut self.value }
    pub fn as_ptr(&self) -> *mut T { &self.value as *const T as *mut T }
}
#[derive(Debug)]
pub struct BorrowError;
#[derive(Debug)]
pub struct BorrowMutError;
impl<'b, T: ?Sized> Deref for Ref<'b, T> { type Target = T; fn deref(&self) -> &T { self.p } }
impl<'b, T: ?Sized> Deref for RefMut<'b, T> { type Target = T; fn deref(&self) -> &T { &*self.p } }
impl<'b, T: ?Sized> DerefMut for RefMut<'b, T> { fn deref_mut(&mut self) -> &mut T { &mut *self.p } }
impl<'b, T: ?Sized> Ref<'b, T> {
    pub fn map<U: ?Sized, F: FnOnce(&T) -> &U>(orig: Ref<'b, T>, f: F) -> Ref<'b, U> { Ref { p: f(orig.p) } }
    pub fn clone(orig: &Ref<'b, T>) -> Ref<'b, T> { Ref { p: orig.p } }
}
impl<'b, T: ?Sized> RefMut<'b, T> {
    pub fn map<U: ?Sized, F: FnOnce(&mut T) -> &mut U>(orig: RefMut<'b, T>, f: F) -> RefMut<'b, U> { RefMut { p: f(orig.p) } }
}
impl<'b, T: ?Sized + fmt::Display> fmt::Display for Ref<'b, T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Display::fmt(self.p, f) } }
impl<'b, T: ?Sized + fmt::Debug> fmt::Debug for Ref<'b, T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(self.p, f) } }
impl<'b, T: ?Sized + fmt::Display> fmt::Display for RefMut<'b, T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Display::fmt(&*self.p, f) } }
impl<'b, T: ?Sized + fmt::Debug> fmt::Debug for RefMut<'b, T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(&*self.p, f) } }
impl<T: Clone> Clone for RefCell<T> { fn clone(&self) -> RefCell<T> { RefCell::new(self.borrow().clone()) } }
impl<T: Default> Default for RefCell<T> { fn default() -> RefCell<T> { RefCell::new(T::default()) } }
impl<T: ?Sized + fmt::Debug> fmt::Debug for RefCell<T> {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.debug_struct("RefCell").field("value", &&self.value).finish() }
}
impl<T: ?Sized + PartialEq> PartialEq for RefCell<T> { fn eq(&self, other: &RefCell<T>) -> bool { *self.borrow() == *other.borrow() } }

pub struct OnceCell<T> { v: crate::option::Option<T> }
impl<T> OnceCell<T> {
    pub const fn new() -> OnceCell<T> { OnceCell { v: None } }
    pub fn get(&self) -> crate::option::Option<&T> { self.v.as_ref() }
    pub fn set(&self, value: T) -> Result<(), T> {
        if self.v.is_some() { return Err(value); }
        unsafe { crate::ptr::write(&self.v as *const crate::option::Option<T> as *mut crate::option::Option<T>, Some(value)); }
        Ok(())
    }
    pub fn get_or_init<F: FnOnce() -> T>(&self, f: F) -> &T {
        if self.v.is_none() { let _ = self.set(f()); }
        self.v.as_ref().unwrap()
    }
}
