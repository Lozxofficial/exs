use crate::option::Option::{self, Some, None};

#[lang = "PartialEq"]
pub trait PartialEq<Rhs: ?Sized = Self> {
    fn eq(&self, other: &Rhs) -> bool;
    fn ne(&self, other: &Rhs) -> bool { !self.eq(other) }
}
pub trait Eq: PartialEq {}

#[derive(Clone, Copy, PartialEq, Eq, Debug, Hash)]
pub enum Ordering { Less = -1, Equal = 0, Greater = 1 }

impl Ordering {
    pub fn reverse(self) -> Ordering {
        match self { Ordering::Less => Ordering::Greater, Ordering::Equal => Ordering::Equal, Ordering::Greater => Ordering::Less }
    }
    pub fn then(self, other: Ordering) -> Ordering {
        match self { Ordering::Equal => other, _ => self }
    }
    pub fn then_with<F: FnOnce() -> Ordering>(self, f: F) -> Ordering {
        match self { Ordering::Equal => f(), _ => self }
    }
    pub fn is_eq(self) -> bool { self == Ordering::Equal }
    pub fn is_ne(self) -> bool { self != Ordering::Equal }
    pub fn is_lt(self) -> bool { self == Ordering::Less }
    pub fn is_gt(self) -> bool { self == Ordering::Greater }
    pub fn is_le(self) -> bool { self != Ordering::Greater }
    pub fn is_ge(self) -> bool { self != Ordering::Less }
}
impl PartialOrd for Ordering {
    fn partial_cmp(&self, other: &Ordering) -> Option<Ordering> { (*self as i32).partial_cmp(&(*other as i32)) }
}
impl Ord for Ordering {
    fn cmp(&self, other: &Ordering) -> Ordering { (*self as i32).cmp(&(*other as i32)) }
}

#[lang = "PartialOrd"]
pub trait PartialOrd<Rhs: ?Sized = Self>: PartialEq<Rhs> {
    fn partial_cmp(&self, other: &Rhs) -> Option<Ordering>;
    fn lt(&self, other: &Rhs) -> bool { match self.partial_cmp(other) { Some(Ordering::Less) => true, _ => false } }
    fn le(&self, other: &Rhs) -> bool { match self.partial_cmp(other) { Some(Ordering::Less) | Some(Ordering::Equal) => true, _ => false } }
    fn gt(&self, other: &Rhs) -> bool { match self.partial_cmp(other) { Some(Ordering::Greater) => true, _ => false } }
    fn ge(&self, other: &Rhs) -> bool { match self.partial_cmp(other) { Some(Ordering::Greater) | Some(Ordering::Equal) => true, _ => false } }
}

pub trait Ord: Eq + PartialOrd {
    fn cmp(&self, other: &Self) -> Ordering;
    fn max(self, other: Self) -> Self where Self: Sized { if other.cmp(&self) == Ordering::Less { self } else { other } }
    fn min(self, other: Self) -> Self where Self: Sized { if other.cmp(&self) == Ordering::Less { other } else { self } }
    fn clamp(self, min: Self, max: Self) -> Self where Self: Sized {
        if self.cmp(&min) == Ordering::Less { min } else if self.cmp(&max) == Ordering::Greater { max } else { self }
    }
}

pub fn max<T: Ord>(a: T, b: T) -> T { a.max(b) }
pub fn min<T: Ord>(a: T, b: T) -> T { a.min(b) }
pub fn max_by_key<T, K: Ord, F: FnMut(&T) -> K>(a: T, b: T, mut f: F) -> T { if f(&b) >= f(&a) { b } else { a } }
pub fn min_by_key<T, K: Ord, F: FnMut(&T) -> K>(a: T, b: T, mut f: F) -> T { if f(&b) < f(&a) { b } else { a } }
pub fn max_by<T, F: FnMut(&T, &T) -> Ordering>(a: T, b: T, mut f: F) -> T { if f(&a, &b) == Ordering::Greater { a } else { b } }
pub fn min_by<T, F: FnMut(&T, &T) -> Ordering>(a: T, b: T, mut f: F) -> T { if f(&a, &b) == Ordering::Greater { b } else { a } }

#[derive(Clone, Copy, PartialEq, Eq, Debug, Hash, Default)]
pub struct Reverse<T>(pub T);
impl<T: PartialOrd> PartialOrd for Reverse<T> {
    fn partial_cmp(&self, other: &Reverse<T>) -> Option<Ordering> { other.0.partial_cmp(&self.0) }
}
impl<T: Ord> Ord for Reverse<T> {
    fn cmp(&self, other: &Reverse<T>) -> Ordering { other.0.cmp(&self.0) }
}

// primitives
impl PartialEq for __Int { fn eq(&self, other: &Self) -> bool { *self == *other } }
impl Eq for __Int {}
impl PartialOrd for __Int {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> { Some(self.cmp(other)) }
    fn lt(&self, other: &Self) -> bool { *self < *other }
    fn le(&self, other: &Self) -> bool { *self <= *other }
    fn gt(&self, other: &Self) -> bool { *self > *other }
    fn ge(&self, other: &Self) -> bool { *self >= *other }
}
impl Ord for __Int {
    fn cmp(&self, other: &Self) -> Ordering {
        if *self < *other { Ordering::Less } else if *self == *other { Ordering::Equal } else { Ordering::Greater }
    }
    fn max(self, other: Self) -> Self { if self > other { self } else { other } }
    fn min(self, other: Self) -> Self { if self < other { self } else { other } }
}
impl PartialEq for __Float { fn eq(&self, other: &Self) -> bool { *self == *other } }
impl PartialOrd for __Float {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> {
        if *self < *other { Some(Ordering::Less) } else if *self == *other { Some(Ordering::Equal) }
        else if *self > *other { Some(Ordering::Greater) } else { None }
    }
    fn lt(&self, other: &Self) -> bool { *self < *other }
    fn le(&self, other: &Self) -> bool { *self <= *other }
    fn gt(&self, other: &Self) -> bool { *self > *other }
    fn ge(&self, other: &Self) -> bool { *self >= *other }
}
impl PartialEq for bool { fn eq(&self, other: &bool) -> bool { *self == *other } }
impl Eq for bool {}
impl PartialOrd for bool { fn partial_cmp(&self, other: &bool) -> Option<Ordering> { Some(self.cmp(other)) } }
impl Ord for bool { fn cmp(&self, other: &bool) -> Ordering { (*self as u8).cmp(&(*other as u8)) } }
impl PartialEq for char { fn eq(&self, other: &char) -> bool { *self == *other } }
impl Eq for char {}
impl PartialOrd for char { fn partial_cmp(&self, other: &char) -> Option<Ordering> { Some(self.cmp(other)) } }
impl Ord for char { fn cmp(&self, other: &char) -> Ordering { (*self as u32).cmp(&(*other as u32)) } }
impl PartialEq for () { fn eq(&self, _other: &()) -> bool { true } }
impl Eq for () {}
impl PartialOrd for () { fn partial_cmp(&self, _other: &()) -> Option<Ordering> { Some(Ordering::Equal) } }
impl Ord for () { fn cmp(&self, _other: &()) -> Ordering { Ordering::Equal } }

impl PartialEq for str {
    fn eq(&self, other: &str) -> bool { crate::str::__str_eq(self, other) }
}
impl Eq for str {}
impl PartialOrd for str { fn partial_cmp(&self, other: &str) -> Option<Ordering> { Some(self.cmp(other)) } }
impl Ord for str { fn cmp(&self, other: &str) -> Ordering { self.as_bytes().cmp(other.as_bytes()) } }

impl<'a, 'b, A: ?Sized + PartialEq<B>, B: ?Sized> PartialEq<&'b B> for &'a A {
    fn eq(&self, other: &&'b B) -> bool { PartialEq::eq(*self, *other) }
}
impl<'a, A: ?Sized + Eq> Eq for &'a A {}
impl<'a, 'b, A: ?Sized + PartialOrd<B>, B: ?Sized> PartialOrd<&'b B> for &'a A {
    fn partial_cmp(&self, other: &&'b B) -> Option<Ordering> { PartialOrd::partial_cmp(*self, *other) }
}
impl<'a, A: ?Sized + Ord> Ord for &'a A { fn cmp(&self, other: &Self) -> Ordering { Ord::cmp(*self, *other) } }
impl<'a, 'b, A: ?Sized + PartialEq<B>, B: ?Sized> PartialEq<&'b mut B> for &'a mut A {
    fn eq(&self, other: &&'b mut B) -> bool { PartialEq::eq(*self, *other) }
}

impl<T: PartialEq> PartialEq for [T] {
    fn eq(&self, other: &[T]) -> bool {
        if self.len() != other.len() { return false; }
        let mut i = 0;
        while i < self.len() { if self[i] != other[i] { return false; } i += 1; }
        true
    }
}
impl<T: Eq> Eq for [T] {}
impl<T: PartialOrd> PartialOrd for [T] {
    fn partial_cmp(&self, other: &[T]) -> Option<Ordering> {
        let n = if self.len() < other.len() { self.len() } else { other.len() };
        let mut i = 0;
        while i < n {
            match self[i].partial_cmp(&other[i]) { Some(Ordering::Equal) => {}, c => return c }
            i += 1;
        }
        self.len().partial_cmp(&other.len())
    }
}
impl<T: Ord> Ord for [T] {
    fn cmp(&self, other: &[T]) -> Ordering {
        let n = if self.len() < other.len() { self.len() } else { other.len() };
        let mut i = 0;
        while i < n {
            match self[i].cmp(&other[i]) { Ordering::Equal => {}, c => return c }
            i += 1;
        }
        self.len().cmp(&other.len())
    }
}
impl<T: PartialEq, const N: usize> PartialEq for [T; N] {
    fn eq(&self, other: &Self) -> bool { let a: &[T] = self; let b: &[T] = other; a == b }
}
impl<T: Eq, const N: usize> Eq for [T; N] {}
impl<T: PartialOrd, const N: usize> PartialOrd for [T; N] {
    fn partial_cmp(&self, other: &Self) -> Option<Ordering> { let a: &[T] = self; let b: &[T] = other; a.partial_cmp(b) }
}
impl<T: Ord, const N: usize> Ord for [T; N] {
    fn cmp(&self, other: &Self) -> Ordering { let a: &[T] = self; let b: &[T] = other; a.cmp(b) }
}
