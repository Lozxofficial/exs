use crate::result::Result::{self, Ok, Err};

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug, Hash)]
#[lang = "Option"]
pub enum Option<T> { None, Some(T) }
use Option::{None, Some};

impl<T> Default for Option<T> { fn default() -> Option<T> { None } }

impl<T> Option<T> {
    pub fn is_some(&self) -> bool { match self { Some(_) => true, None => false } }
    pub fn is_none(&self) -> bool { match self { Some(_) => false, None => true } }
    pub fn is_some_and<F: FnOnce(T) -> bool>(self, f: F) -> bool { match self { Some(x) => f(x), None => false } }
    pub fn is_none_or<F: FnOnce(T) -> bool>(self, f: F) -> bool { match self { Some(x) => f(x), None => true } }
    pub fn as_ref(&self) -> Option<&T> { match self { Some(x) => Some(x), None => None } }
    pub fn as_mut(&mut self) -> Option<&mut T> { match self { Some(x) => Some(x), None => None } }
    pub fn unwrap(self) -> T {
        match self { Some(x) => x, None => crate::panicking::panic_str("called `Option::unwrap()` on a `None` value") }
    }
    pub fn expect(self, msg: &str) -> T { match self { Some(x) => x, None => crate::panicking::panic_str(msg) } }
    pub fn unwrap_or(self, default: T) -> T { match self { Some(x) => x, None => default } }
    pub fn unwrap_or_else<F: FnOnce() -> T>(self, f: F) -> T { match self { Some(x) => x, None => f() } }
    pub fn unwrap_or_default(self) -> T where T: Default { match self { Some(x) => x, None => T::default() } }
    pub unsafe fn unwrap_unchecked(self) -> T { self.unwrap() }
    pub fn map<U, F: FnOnce(T) -> U>(self, f: F) -> Option<U> { match self { Some(x) => Some(f(x)), None => None } }
    pub fn map_or<U, F: FnOnce(T) -> U>(self, default: U, f: F) -> U { match self { Some(x) => f(x), None => default } }
    pub fn map_or_else<U, D: FnOnce() -> U, F: FnOnce(T) -> U>(self, default: D, f: F) -> U {
        match self { Some(x) => f(x), None => default() }
    }
    pub fn inspect<F: FnOnce(&T)>(self, f: F) -> Option<T> { if let Some(x) = &self { f(x); } self }
    pub fn ok_or<E>(self, err: E) -> Result<T, E> { match self { Some(x) => Ok(x), None => Err(err) } }
    pub fn ok_or_else<E, F: FnOnce() -> E>(self, f: F) -> Result<T, E> { match self { Some(x) => Ok(x), None => Err(f()) } }
    pub fn and<U>(self, other: Option<U>) -> Option<U> { match self { Some(_) => other, None => None } }
    pub fn and_then<U, F: FnOnce(T) -> Option<U>>(self, f: F) -> Option<U> { match self { Some(x) => f(x), None => None } }
    pub fn filter<P: FnOnce(&T) -> bool>(self, predicate: P) -> Option<T> {
        match self { Some(x) => if predicate(&x) { Some(x) } else { None }, None => None }
    }
    pub fn or(self, other: Option<T>) -> Option<T> { match self { Some(x) => Some(x), None => other } }
    pub fn or_else<F: FnOnce() -> Option<T>>(self, f: F) -> Option<T> { match self { Some(x) => Some(x), None => f() } }
    pub fn xor(self, other: Option<T>) -> Option<T> {
        match (self, other) { (Some(a), None) => Some(a), (None, Some(b)) => Some(b), _ => None }
    }
    pub fn insert(&mut self, value: T) -> &mut T { *self = Some(value); self.as_mut().unwrap() }
    pub fn get_or_insert(&mut self, value: T) -> &mut T {
        if self.is_none() { *self = Some(value); }
        self.as_mut().unwrap()
    }
    pub fn get_or_insert_with<F: FnOnce() -> T>(&mut self, f: F) -> &mut T {
        if self.is_none() { *self = Some(f()); }
        self.as_mut().unwrap()
    }
    pub fn take(&mut self) -> Option<T> { crate::mem::replace(self, None) }
    pub fn take_if<P: FnOnce(&mut T) -> bool>(&mut self, predicate: P) -> Option<T> {
        let t = match self.as_mut() { Some(x) => predicate(x), None => false };
        if t { self.take() } else { None }
    }
    pub fn replace(&mut self, value: T) -> Option<T> { crate::mem::replace(self, Some(value)) }
    pub fn zip<U>(self, other: Option<U>) -> Option<(T, U)> {
        match (self, other) { (Some(a), Some(b)) => Some((a, b)), _ => None }
    }
    pub fn iter(&self) -> IntoIter<&T> { IntoIter { inner: self.as_ref() } }
    pub fn iter_mut(&mut self) -> IntoIter<&mut T> { IntoIter { inner: self.as_mut() } }
    pub fn as_deref(&self) -> Option<&T::Target> where T: crate::ops::Deref {
        match self { Some(x) => Some(x.deref()), None => None }
    }
    pub fn as_deref_mut(&mut self) -> Option<&mut T::Target> where T: crate::ops::DerefMut {
        match self { Some(x) => Some(x.deref_mut()), None => None }
    }
}
impl<T: Clone> Option<&T> {
    pub fn cloned(self) -> Option<T> { match self { Some(x) => Some(x.clone()), None => None } }
}
impl<T: Copy> Option<&T> {
    pub fn copied(self) -> Option<T> { match self { Some(x) => Some(*x), None => None } }
}
impl<T: Clone> Option<&mut T> {
    pub fn cloned(self) -> Option<T> { match self { Some(x) => Some(x.clone()), None => None } }
}
impl<T> Option<Option<T>> {
    pub fn flatten(self) -> Option<T> { match self { Some(x) => x, None => None } }
}
impl<T, E> Option<Result<T, E>> {
    pub fn transpose(self) -> Result<Option<T>, E> {
        match self { Some(Ok(x)) => Ok(Some(x)), Some(Err(e)) => Err(e), None => Ok(None) }
    }
}
impl<T> From<T> for Option<T> { fn from(v: T) -> Option<T> { Some(v) } }

pub struct IntoIter<T> { inner: Option<T> }
impl<T> Iterator for IntoIter<T> {
    type Item = T;
    fn next(&mut self) -> Option<T> { self.inner.take() }
}
impl<T> IntoIterator for Option<T> {
    type Item = T;
    type IntoIter = IntoIter<T>;
    fn into_iter(self) -> IntoIter<T> { IntoIter { inner: self } }
}
impl<'a, T> IntoIterator for &'a Option<T> {
    type Item = &'a T;
    type IntoIter = IntoIter<&'a T>;
    fn into_iter(self) -> IntoIter<&'a T> { IntoIter { inner: self.as_ref() } }
}
impl<A, V: FromIterator<A>> FromIterator<Option<A>> for Option<V> {
    fn from_iter<I: IntoIterator<Item = Option<A>>>(iter: I) -> Option<V> {
        let mut failed = false;
        let v: V = crate::iter::__OptionShunt { iter: iter.into_iter(), failed: &mut failed }.collect();
        if failed { None } else { Some(v) }
    }
}
