// Vec<T>: a growable array on the C heap.
use crate::fmt;
use crate::intrinsics;
use crate::ops::{Deref, DerefMut, Index, IndexMut, Range, RangeFrom, RangeFull, RangeInclusive, RangeTo, RangeToInclusive};
use crate::option::Option::{self, None, Some};
use crate::slice;

#[lang = "Vec"]
pub struct Vec<T> { ptr: *mut T, cap: usize, len: usize }

// vec![x; n]
pub fn from_elem<T: Clone>(x: T, n: usize) -> Vec<T> {
    let mut v = Vec::with_capacity(n);
    let mut i = 0;
    while i < n { v.push(x.clone()); i += 1; }
    v
}

// vec![a, b, c]: the array literal lets an expected element type coerce each element
pub fn __from_array<T, const N: usize>(a: [T; N], n: usize) -> Vec<T> {
    let mut v: Vec<T> = Vec::with_capacity(n);
    unsafe {
        crate::ptr::copy_nonoverlapping(&a as *const [T; N] as *const T, v.as_mut_ptr(), n);
        v.set_len(n);
    }
    crate::mem::forget(a);
    v
}

impl<T> Vec<T> {
    pub const fn new() -> Vec<T> { Vec { ptr: 0 as *mut T, cap: 0, len: 0 } }
    pub fn with_capacity(cap: usize) -> Vec<T> {
        let mut v = Vec::new();
        if cap > 0 { v.grow_to(cap); }
        v
    }
    fn grow_to(&mut self, cap: usize) {
        let sz = intrinsics::size_of::<T>();
        unsafe {
            if self.ptr.is_null() { self.ptr = crate::alloc::alloc_bytes(cap * sz) as *mut T; }
            else { self.ptr = crate::alloc::realloc_bytes(self.ptr as *mut u8, cap * sz) as *mut T; }
        }
        self.cap = cap;
    }
    pub fn reserve(&mut self, extra: usize) {
        if self.len + extra > self.cap {
            let mut c = if self.cap == 0 { 4 } else { self.cap * 2 };
            if c < self.len + extra { c = self.len + extra; }
            self.grow_to(c);
        }
    }
    pub fn reserve_exact(&mut self, extra: usize) { if self.len + extra > self.cap { self.grow_to(self.len + extra); } }
    pub fn shrink_to_fit(&mut self) {}
    pub fn capacity(&self) -> usize { self.cap }
    pub fn len(&self) -> usize { self.len }
    pub fn is_empty(&self) -> bool { self.len == 0 }
    pub fn as_ptr(&self) -> *const T { self.ptr as *const T }
    pub fn as_mut_ptr(&mut self) -> *mut T { self.ptr }
    pub unsafe fn set_len(&mut self, len: usize) { self.len = len; }
    pub fn as_slice(&self) -> &[T] { slice::from_raw_parts(self.ptr as *const T, self.len) }
    pub fn as_mut_slice(&mut self) -> &mut [T] { slice::from_raw_parts_mut(self.ptr, self.len) }
    pub fn push(&mut self, value: T) {
        if self.len == self.cap { self.reserve(1); }
        unsafe { crate::ptr::write(self.ptr.add(self.len), value); }
        self.len += 1;
    }
    pub fn pop(&mut self) -> Option<T> {
        if self.len == 0 { return None; }
        self.len -= 1;
        unsafe { Some(crate::ptr::read(self.ptr.add(self.len) as *const T)) }
    }
    pub fn insert(&mut self, index: usize, element: T) {
        let len = self.len;
        if index > len {
            let s = format!("insertion index (is {}) should be <= len (is {})", index, len);
            crate::panicking::panic_str(&s);
        }
        if len == self.cap { self.reserve(1); }
        unsafe {
            let p = self.ptr.add(index);
            crate::ptr::copy(p as *const T, p.add(1), len - index);
            crate::ptr::write(p, element);
        }
        self.len = len + 1;
    }
    pub fn remove(&mut self, index: usize) -> T {
        let len = self.len;
        if index >= len {
            let s = format!("removal index (is {}) should be < len (is {})", index, len);
            crate::panicking::panic_str(&s);
        }
        unsafe {
            let p = self.ptr.add(index);
            let v = crate::ptr::read(p as *const T);
            crate::ptr::copy(p.add(1) as *const T, p, len - index - 1);
            self.len = len - 1;
            v
        }
    }
    pub fn swap_remove(&mut self, index: usize) -> T {
        let len = self.len;
        if index >= len {
            let s = format!("swap_remove index (is {}) should be < len (is {})", index, len);
            crate::panicking::panic_str(&s);
        }
        unsafe {
            let v = crate::ptr::read(self.ptr.add(index) as *const T);
            crate::ptr::copy(self.ptr.add(len - 1) as *const T, self.ptr.add(index), 1);
            self.len = len - 1;
            v
        }
    }
    pub fn truncate(&mut self, len: usize) { if len < self.len { self.len = len; } }
    pub fn clear(&mut self) { self.len = 0; }
    pub fn retain<F: FnMut(&T) -> bool>(&mut self, f: F) {
        let mut f = f;
        let len = self.len;
        let mut w = 0;
        let mut r = 0;
        unsafe {
            while r < len {
                let keep = f(&*self.ptr.add(r));
                if keep {
                    if r != w { crate::ptr::copy_nonoverlapping(self.ptr.add(r) as *const T, self.ptr.add(w), 1); }
                    w += 1;
                }
                r += 1;
            }
        }
        self.len = w;
    }
    pub fn retain_mut<F: FnMut(&mut T) -> bool>(&mut self, f: F) {
        let mut f = f;
        let len = self.len;
        let mut w = 0;
        let mut r = 0;
        unsafe {
            while r < len {
                let keep = f(&mut *self.ptr.add(r));
                if keep {
                    if r != w { crate::ptr::copy_nonoverlapping(self.ptr.add(r) as *const T, self.ptr.add(w), 1); }
                    w += 1;
                }
                r += 1;
            }
        }
        self.len = w;
    }
    pub fn dedup_by_key<K: PartialEq, F: FnMut(&mut T) -> K>(&mut self, key: F) {
        let mut key = key;
        self.dedup_by(|a, b| key(a) == key(b));
    }
    pub fn dedup_by<F: FnMut(&mut T, &mut T) -> bool>(&mut self, same: F) {
        let mut same = same;
        let len = self.len;
        if len < 2 { return; }
        let mut w = 1;
        let mut r = 1;
        unsafe {
            while r < len {
                if !same(&mut *self.ptr.add(r), &mut *self.ptr.add(w - 1)) {
                    if r != w { crate::ptr::copy_nonoverlapping(self.ptr.add(r) as *const T, self.ptr.add(w), 1); }
                    w += 1;
                }
                r += 1;
            }
        }
        self.len = w;
    }
    pub fn append(&mut self, other: &mut Vec<T>) {
        let n = other.len;
        self.reserve(n);
        unsafe { crate::ptr::copy_nonoverlapping(other.ptr as *const T, self.ptr.add(self.len), n); }
        self.len += n;
        other.len = 0;
    }
    pub fn split_off(&mut self, at: usize) -> Vec<T> {
        if at > self.len { crate::panicking::panic_str("`at` split index out of bounds"); }
        let n = self.len - at;
        let mut v = Vec::with_capacity(n);
        unsafe {
            crate::ptr::copy_nonoverlapping(self.ptr.add(at) as *const T, v.ptr, n);
            v.len = n;
        }
        self.len = at;
        v
    }
    pub fn drain<R: crate::ops::RangeBounds<usize>>(&mut self, range: R) -> Drain<T> {
        let (a, b) = range.__bounds(self.len);
        if a > b || b > self.len { crate::panicking::panic_str("drain range out of bounds"); }
        let mut out = Vec::with_capacity(b - a);
        unsafe {
            crate::ptr::copy_nonoverlapping(self.ptr.add(a) as *const T, out.ptr, b - a);
            out.len = b - a;
            crate::ptr::copy(self.ptr.add(b) as *const T, self.ptr.add(a), self.len - b);
        }
        self.len -= b - a;
        Drain { iter: out.into_iter(), _p: crate::marker::PhantomData }
    }
    pub fn splice<R: crate::ops::RangeBounds<usize>, I: IntoIterator<Item = T>>(&mut self, range: R, replace_with: I) -> IntoIter<T> {
        let (a, b) = range.__bounds(self.len);
        let tail = self.split_off(b);
        let removed = self.split_off(a);
        self.extend(replace_with);
        let mut tail = tail;
        self.append(&mut tail);
        removed.into_iter()
    }
    pub fn resize_with<F: FnMut() -> T>(&mut self, new_len: usize, f: F) {
        let mut f = f;
        if new_len <= self.len { self.len = new_len; return; }
        self.reserve(new_len - self.len);
        while self.len < new_len { self.push(f()); }
    }
    pub fn leak<'a>(self) -> &'a mut [T] { slice::from_raw_parts_mut(self.ptr, self.len) }
    pub fn into_boxed_slice(self) -> Box<[T]> {
        unsafe { crate::boxed::Box::from_raw(slice::from_raw_parts_mut(self.ptr, self.len) as *mut [T]) }
    }
    pub fn first(&self) -> Option<&T> { self.as_slice().first() }
    pub fn last(&self) -> Option<&T> { self.as_slice().last() }
}
impl<T: Clone> Vec<T> {
    pub fn resize(&mut self, new_len: usize, value: T) {
        if new_len <= self.len { self.len = new_len; return; }
        self.reserve(new_len - self.len);
        while self.len < new_len { self.push(value.clone()); }
    }
    pub fn extend_from_slice(&mut self, other: &[T]) {
        self.reserve(other.len());
        let mut i = 0;
        while i < other.len() { self.push(other[i].clone()); i += 1; }
    }
    pub fn extend_from_within<R: crate::ops::RangeBounds<usize>>(&mut self, src: R) {
        let (a, b) = src.__bounds(self.len);
        let mut i = a;
        while i < b { let x = self[i].clone(); self.push(x); i += 1; }
    }
}
impl<T: PartialEq> Vec<T> {
    pub fn dedup(&mut self) { self.dedup_by(|a, b| *a == *b); }
}

impl<T> Deref for Vec<T> { type Target = [T]; fn deref(&self) -> &[T] { self.as_slice() } }
impl<T> DerefMut for Vec<T> { fn deref_mut(&mut self) -> &mut [T] { self.as_mut_slice() } }
impl<T> AsRef<[T]> for Vec<T> { fn as_ref(&self) -> &[T] { self.as_slice() } }
impl<T> AsMut<[T]> for Vec<T> { fn as_mut(&mut self) -> &mut [T] { self.as_mut_slice() } }
impl<T> AsRef<Vec<T>> for Vec<T> { fn as_ref(&self) -> &Vec<T> { self } }
impl<T> crate::borrow::Borrow<[T]> for Vec<T> { fn borrow(&self) -> &[T] { self.as_slice() } }
impl<T> Default for Vec<T> { fn default() -> Vec<T> { Vec::new() } }
impl<T: Clone> Clone for Vec<T> { fn clone(&self) -> Vec<T> { self.as_slice().to_vec() } }
impl<T: fmt::Debug> fmt::Debug for Vec<T> { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(self.as_slice(), f) } }
impl<T: crate::hash::Hash> crate::hash::Hash for Vec<T> {
    fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { self.as_slice().hash(state) }
}
impl<T: PartialEq<U>, U> PartialEq<Vec<U>> for Vec<T> {
    fn eq(&self, other: &Vec<U>) -> bool {
        if self.len != other.len { return false; }
        let mut i = 0;
        while i < self.len { if self[i] != other[i] { return false; } i += 1; }
        true
    }
}
impl<'a, T: PartialEq<U>, U> PartialEq<&'a [U]> for Vec<T> {
    fn eq(&self, other: &&'a [U]) -> bool {
        if self.len != other.len() { return false; }
        let mut i = 0;
        while i < self.len { if self[i] != other[i] { return false; } i += 1; }
        true
    }
}
impl<T: PartialEq<U>, U> PartialEq<[U]> for Vec<T> {
    fn eq(&self, other: &[U]) -> bool {
        if self.len != other.len() { return false; }
        let mut i = 0;
        while i < self.len { if self[i] != other[i] { return false; } i += 1; }
        true
    }
}
impl<T: PartialEq<U>, U, const N: usize> PartialEq<[U; N]> for Vec<T> {
    fn eq(&self, other: &[U; N]) -> bool { let o: &[U] = other; *self == *o }
}
impl<'a, T: PartialEq<U>, U, const N: usize> PartialEq<&'a [U; N]> for Vec<T> {
    fn eq(&self, other: &&'a [U; N]) -> bool { let o: &[U] = *other; *self == *o }
}
impl<T: Eq> Eq for Vec<T> {}
impl<T: PartialOrd> PartialOrd for Vec<T> {
    fn partial_cmp(&self, other: &Vec<T>) -> Option<crate::cmp::Ordering> { self.as_slice().partial_cmp(other.as_slice()) }
}
impl<T: Ord> Ord for Vec<T> { fn cmp(&self, other: &Vec<T>) -> crate::cmp::Ordering { self.as_slice().cmp(other.as_slice()) } }

impl<T> Index<usize> for Vec<T> {
    type Output = T;
    fn index(&self, i: usize) -> &T {
        if i >= self.len { crate::panicking::panic_bounds(i, self.len); }
        unsafe { &*self.ptr.add(i) }
    }
}
impl<T> IndexMut<usize> for Vec<T> {
    fn index_mut(&mut self, i: usize) -> &mut T {
        if i >= self.len { crate::panicking::panic_bounds(i, self.len); }
        unsafe { &mut *self.ptr.add(i) }
    }
}
impl<T> Index<Range<usize>> for Vec<T> { type Output = [T]; fn index(&self, r: Range<usize>) -> &[T] { &self.as_slice()[r] } }
impl<T> Index<RangeInclusive<usize>> for Vec<T> { type Output = [T]; fn index(&self, r: RangeInclusive<usize>) -> &[T] { &self.as_slice()[r] } }
impl<T> Index<RangeFrom<usize>> for Vec<T> { type Output = [T]; fn index(&self, r: RangeFrom<usize>) -> &[T] { &self.as_slice()[r] } }
impl<T> Index<RangeTo<usize>> for Vec<T> { type Output = [T]; fn index(&self, r: RangeTo<usize>) -> &[T] { &self.as_slice()[r] } }
impl<T> Index<RangeToInclusive<usize>> for Vec<T> { type Output = [T]; fn index(&self, r: RangeToInclusive<usize>) -> &[T] { &self.as_slice()[r] } }
impl<T> Index<RangeFull> for Vec<T> { type Output = [T]; fn index(&self, _r: RangeFull) -> &[T] { self.as_slice() } }
impl<T> IndexMut<Range<usize>> for Vec<T> { fn index_mut(&mut self, r: Range<usize>) -> &mut [T] { &mut self.as_mut_slice()[r] } }
impl<T> IndexMut<RangeInclusive<usize>> for Vec<T> { fn index_mut(&mut self, r: RangeInclusive<usize>) -> &mut [T] { &mut self.as_mut_slice()[r] } }
impl<T> IndexMut<RangeFrom<usize>> for Vec<T> { fn index_mut(&mut self, r: RangeFrom<usize>) -> &mut [T] { &mut self.as_mut_slice()[r] } }
impl<T> IndexMut<RangeTo<usize>> for Vec<T> { fn index_mut(&mut self, r: RangeTo<usize>) -> &mut [T] { &mut self.as_mut_slice()[r] } }
impl<T> IndexMut<RangeToInclusive<usize>> for Vec<T> { fn index_mut(&mut self, r: RangeToInclusive<usize>) -> &mut [T] { &mut self.as_mut_slice()[r] } }
impl<T> IndexMut<RangeFull> for Vec<T> { fn index_mut(&mut self, _r: RangeFull) -> &mut [T] { self.as_mut_slice() } }

impl<T> FromIterator<T> for Vec<T> {
    fn from_iter<I: IntoIterator<Item = T>>(iter: I) -> Vec<T> {
        let mut v = Vec::new();
        let mut it = iter.into_iter();
        while let Some(x) = it.next() { v.push(x); }
        v
    }
}
impl<T> Extend<T> for Vec<T> {
    fn extend<I: IntoIterator<Item = T>>(&mut self, iter: I) {
        let mut it = iter.into_iter();
        while let Some(x) = it.next() { self.push(x); }
    }
    fn extend_one(&mut self, item: T) { self.push(item); }
}
impl<'a, T: Copy + 'a> Extend<&'a T> for Vec<T> {
    fn extend<I: IntoIterator<Item = &'a T>>(&mut self, iter: I) {
        let mut it = iter.into_iter();
        while let Some(x) = it.next() { self.push(*x); }
    }
    fn extend_one(&mut self, item: &'a T) { self.push(*item); }
}
impl<'a, T: Clone> From<&'a [T]> for Vec<T> { fn from(s: &'a [T]) -> Vec<T> { s.to_vec() } }
impl<'a, T: Clone> From<&'a mut [T]> for Vec<T> { fn from(s: &'a mut [T]) -> Vec<T> { s.to_vec() } }
impl<T, const N: usize> From<[T; N]> for Vec<T> {
    fn from(a: [T; N]) -> Vec<T> {
        let s: &[T] = &a;
        let n = s.len();
        let mut v = Vec::with_capacity(n);
        unsafe {
            crate::ptr::copy_nonoverlapping(s.as_ptr(), v.ptr, n);
            v.len = n;
        }
        crate::mem::forget(a);
        v
    }
}
impl<'a> From<&'a str> for Vec<u8> { fn from(s: &'a str) -> Vec<u8> { s.as_bytes().to_vec() } }
impl<T> From<Box<[T]>> for Vec<T> { fn from(b: Box<[T]>) -> Vec<T> { b.into_vec() } }
impl<T> From<crate::collections::VecDeque<T>> for Vec<T> { fn from(d: crate::collections::VecDeque<T>) -> Vec<T> { d.into_iter().collect() } }

pub struct IntoIter<T> { v: Vec<T>, i: usize, j: usize }
impl<T> Iterator for IntoIter<T> {
    type Item = T;
    fn next(&mut self) -> Option<T> {
        if self.i < self.j { let x = unsafe { crate::ptr::read(self.v.ptr.add(self.i) as *const T) }; self.i += 1; Some(x) } else { None }
    }
    fn size_hint(&self) -> (usize, Option<usize>) { (self.j - self.i, Some(self.j - self.i)) }
}
impl<T> DoubleEndedIterator for IntoIter<T> {
    fn next_back(&mut self) -> Option<T> {
        if self.i < self.j { self.j -= 1; unsafe { Some(crate::ptr::read(self.v.ptr.add(self.j) as *const T)) } } else { None }
    }
}
impl<T> ExactSizeIterator for IntoIter<T> { fn len(&self) -> usize { self.j - self.i } }
impl<T: Clone> Clone for IntoIter<T> {
    fn clone(&self) -> IntoIter<T> {
        let v = self.as_slice().to_vec();
        let n = v.len();
        IntoIter { v: v, i: 0, j: n }
    }
}
impl<T> IntoIter<T> {
    pub fn as_slice(&self) -> &[T] { &self.v.as_slice()[self.i..self.j] }
}
impl<T> IntoIterator for Vec<T> {
    type Item = T;
    type IntoIter = IntoIter<T>;
    fn into_iter(self) -> IntoIter<T> { let n = self.len; IntoIter { v: self, i: 0, j: n } }
}
impl<'a, T> IntoIterator for &'a Vec<T> {
    type Item = &'a T;
    type IntoIter = slice::Iter<'a, T>;
    fn into_iter(self) -> slice::Iter<'a, T> { self.as_slice().iter() }
}
impl<'a, T> IntoIterator for &'a mut Vec<T> {
    type Item = &'a mut T;
    type IntoIter = slice::IterMut<'a, T>;
    fn into_iter(self) -> slice::IterMut<'a, T> { self.as_mut_slice().iter_mut() }
}

pub struct Drain<'a, T> { iter: IntoIter<T>, _p: crate::marker::PhantomData<&'a T> }
impl<'a, T> Iterator for Drain<'a, T> {
    type Item = T;
    fn next(&mut self) -> Option<T> { self.iter.next() }
    fn size_hint(&self) -> (usize, Option<usize>) { self.iter.size_hint() }
}
impl<'a, T> DoubleEndedIterator for Drain<'a, T> { fn next_back(&mut self) -> Option<T> { self.iter.next_back() } }
impl<'a, T> ExactSizeIterator for Drain<'a, T> {}
