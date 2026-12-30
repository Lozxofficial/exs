// Slices: [T] methods, their iterators and range indexing.
use crate::cmp::Ordering;
use crate::intrinsics;
use crate::ops::{Index, IndexMut, Range, RangeFrom, RangeFull, RangeInclusive, RangeTo, RangeToInclusive};
use crate::option::Option::{self, None, Some};
use crate::result::Result::{self, Err, Ok};
use crate::vec::Vec;

pub fn from_raw_parts<'a, T>(p: *const T, len: usize) -> &'a [T] { intrinsics::make_slice(p, len) }
pub fn from_raw_parts_mut<'a, T>(p: *mut T, len: usize) -> &'a mut [T] { intrinsics::make_slice_mut(p, len) }
pub fn from_ref<T>(r: &T) -> &[T] { intrinsics::make_slice(r as *const T, 1) }

fn oob(index: usize, len: usize) -> ! { crate::panicking::panic_bounds(index, len) }
fn range_check(start: usize, end: usize, len: usize) {
    if start > end {
        let s = format!("slice index starts at {} but ends at {}", start, end);
        crate::panicking::panic_str(&s);
    }
    if end > len {
        let s = format!("range end index {} out of range for slice of length {}", end, len);
        crate::panicking::panic_str(&s);
    }
}

impl<T> [T] {
    pub fn len(&self) -> usize { intrinsics::fat_len(self) }
    pub fn is_empty(&self) -> bool { self.len() == 0 }
    pub fn as_ptr(&self) -> *const T { intrinsics::fat_ptr(self) as *const T }
    pub fn as_mut_ptr(&mut self) -> *mut T { intrinsics::fat_ptr(self) as *mut T }
    pub fn iter(&self) -> Iter<T> { Iter { ptr: self.as_ptr(), i: 0, j: self.len(), _p: crate::marker::PhantomData } }
    pub fn iter_mut(&mut self) -> IterMut<T> { IterMut { ptr: self.as_mut_ptr(), i: 0, j: self.len(), _p: crate::marker::PhantomData } }
    pub fn first(&self) -> Option<&T> { if self.len() == 0 { None } else { Some(&self[0]) } }
    pub fn last(&self) -> Option<&T> { if self.len() == 0 { None } else { Some(&self[self.len() - 1]) } }
    pub fn first_mut(&mut self) -> Option<&mut T> { if self.len() == 0 { None } else { Some(&mut self[0]) } }
    pub fn last_mut(&mut self) -> Option<&mut T> { let n = self.len(); if n == 0 { None } else { Some(&mut self[n - 1]) } }
    pub fn split_first(&self) -> Option<(&T, &[T])> { if self.len() == 0 { None } else { Some((&self[0], &self[1..])) } }
    pub fn split_last(&self) -> Option<(&T, &[T])> {
        let n = self.len();
        if n == 0 { None } else { Some((&self[n - 1], &self[..n - 1])) }
    }
    pub fn get<I: SliceIndex<T>>(&self, index: I) -> Option<&I::Output> { index.get(self) }
    pub fn get_mut<I: SliceIndex<T>>(&mut self, index: I) -> Option<&mut I::Output> { index.get_mut(self) }
    pub unsafe fn get_unchecked(&self, index: usize) -> &T { &*self.as_ptr().add(index) }
    pub unsafe fn get_unchecked_mut(&mut self, index: usize) -> &mut T { &mut *self.as_mut_ptr().add(index) }
    pub fn contains(&self, x: &T) -> bool where T: PartialEq {
        let mut i = 0;
        while i < self.len() { if self[i] == *x { return true; } i += 1; }
        false
    }
    pub fn starts_with(&self, needle: &[T]) -> bool where T: PartialEq {
        needle.len() <= self.len() && &self[..needle.len()] == needle
    }
    pub fn ends_with(&self, needle: &[T]) -> bool where T: PartialEq {
        let n = self.len();
        needle.len() <= n && &self[n - needle.len()..] == needle
    }
    pub fn swap(&mut self, a: usize, b: usize) {
        let n = self.len();
        if a >= n { oob(a, n); }
        if b >= n { oob(b, n); }
        unsafe { crate::ptr::swap(self.as_mut_ptr().add(a), self.as_mut_ptr().add(b)); }
    }
    pub fn reverse(&mut self) {
        let n = self.len();
        let mut i = 0;
        while i < n / 2 { self.swap(i, n - 1 - i); i += 1; }
    }
    pub fn fill(&mut self, value: T) where T: Clone {
        let mut i = 0;
        while i < self.len() { self[i] = value.clone(); i += 1; }
    }
    pub fn fill_with<F: FnMut() -> T>(&mut self, f: F) {
        let mut f = f;
        let mut i = 0;
        while i < self.len() { self[i] = f(); i += 1; }
    }
    pub fn copy_from_slice(&mut self, src: &[T]) where T: Copy {
        if self.len() != src.len() { crate::panicking::panic_str("source slice length does not match destination slice length"); }
        unsafe { crate::ptr::copy(src.as_ptr(), self.as_mut_ptr(), src.len()); }
    }
    pub fn clone_from_slice(&mut self, src: &[T]) where T: Clone {
        if self.len() != src.len() { crate::panicking::panic_str("destination and source slices have different lengths"); }
        let mut i = 0;
        while i < src.len() { self[i] = src[i].clone(); i += 1; }
    }
    pub fn copy_within<R: crate::ops::RangeBounds<usize>>(&mut self, src: R, dest: usize) where T: Copy {
        let (a, b) = src.__bounds(self.len());
        range_check(a, b, self.len());
        range_check(dest, dest + (b - a), self.len());
        unsafe { crate::ptr::copy(self.as_ptr().add(a), self.as_mut_ptr().add(dest), b - a); }
    }
    pub fn rotate_left(&mut self, mid: usize) {
        let n = self.len();
        if mid > n { crate::panicking::panic_str("assertion failed: mid <= self.len()"); }
        self[..mid].reverse();
        self[mid..].reverse();
        self.reverse();
    }
    pub fn rotate_right(&mut self, k: usize) {
        let n = self.len();
        if k > n { crate::panicking::panic_str("assertion failed: k <= self.len()"); }
        self.rotate_left(n - k);
    }
    pub fn split_at(&self, mid: usize) -> (&[T], &[T]) {
        if mid > self.len() { crate::panicking::panic_str("mid > len"); }
        (&self[..mid], &self[mid..])
    }
    pub fn split_at_mut(&mut self, mid: usize) -> (&mut [T], &mut [T]) {
        let n = self.len();
        if mid > n { crate::panicking::panic_str("mid > len"); }
        let p = self.as_mut_ptr();
        unsafe { (from_raw_parts_mut(p, mid), from_raw_parts_mut(p.add(mid), n - mid)) }
    }
    pub fn windows(&self, size: usize) -> Windows<T> {
        if size == 0 { crate::panicking::panic_str("window size must be non-zero"); }
        Windows { v: self, size: size, i: 0 }
    }
    pub fn chunks(&self, size: usize) -> Chunks<T> {
        if size == 0 { crate::panicking::panic_str("chunk size must be non-zero"); }
        Chunks { v: self, size: size }
    }
    pub fn chunks_mut(&mut self, size: usize) -> ChunksMut<T> {
        if size == 0 { crate::panicking::panic_str("chunk size must be non-zero"); }
        ChunksMut { ptr: self.as_mut_ptr(), len: self.len(), size: size, _p: crate::marker::PhantomData }
    }
    pub fn chunks_exact(&self, size: usize) -> Chunks<T> {
        if size == 0 { crate::panicking::panic_str("chunk size must be non-zero"); }
        let n = self.len() / size * size;
        Chunks { v: &self[..n], size: size }
    }
    pub fn rchunks(&self, size: usize) -> RChunks<T> {
        if size == 0 { crate::panicking::panic_str("chunk size must be non-zero"); }
        RChunks { v: self, size: size }
    }
    pub fn split<F: FnMut(&T) -> bool>(&self, pred: F) -> Split<T, F> { Split { v: self, pred: pred, done: false } }
    pub fn to_vec(&self) -> Vec<T> where T: Clone {
        let mut v = Vec::with_capacity(self.len());
        let mut i = 0;
        while i < self.len() { v.push(self[i].clone()); i += 1; }
        v
    }
    pub fn into_vec(self: Box<[T]>) -> Vec<T> {
        let n = self.len();
        let mut v = Vec::with_capacity(n);
        unsafe {
            crate::ptr::copy_nonoverlapping(self.as_ptr(), v.as_mut_ptr(), n);
            v.set_len(n);
        }
        v
    }
    pub fn repeat(&self, n: usize) -> Vec<T> where T: Copy {
        let mut v = Vec::with_capacity(self.len() * n);
        let mut k = 0;
        while k < n { v.extend_from_slice(self); k += 1; }
        v
    }
    pub fn concat<U: Clone>(&self) -> Vec<U> where T: crate::borrow::Borrow<[U]> {
        let mut v = Vec::new();
        let mut i = 0;
        while i < self.len() { v.extend_from_slice(self[i].borrow()); i += 1; }
        v
    }

    // sorting: a stable merge sort
    pub fn sort(&mut self) where T: Ord { merge_sort(self, &mut |a: &T, b: &T| a.lt(b)); }
    pub fn sort_unstable(&mut self) where T: Ord { merge_sort(self, &mut |a: &T, b: &T| a.lt(b)); }
    pub fn sort_by<F: FnMut(&T, &T) -> Ordering>(&mut self, compare: F) {
        let mut compare = compare;
        merge_sort(self, &mut |a: &T, b: &T| compare(a, b) == Ordering::Less);
    }
    pub fn sort_unstable_by<F: FnMut(&T, &T) -> Ordering>(&mut self, compare: F) {
        let mut compare = compare;
        merge_sort(self, &mut |a: &T, b: &T| compare(a, b) == Ordering::Less);
    }
    pub fn sort_by_key<K: Ord, F: FnMut(&T) -> K>(&mut self, f: F) {
        let mut f = f;
        merge_sort(self, &mut |a: &T, b: &T| f(a).lt(&f(b)));
    }
    pub fn sort_unstable_by_key<K: Ord, F: FnMut(&T) -> K>(&mut self, f: F) {
        let mut f = f;
        merge_sort(self, &mut |a: &T, b: &T| f(a).lt(&f(b)));
    }
    pub fn sort_by_cached_key<K: Ord, F: FnMut(&T) -> K>(&mut self, f: F) {
        let mut f = f;
        merge_sort(self, &mut |a: &T, b: &T| f(a).lt(&f(b)));
    }
    pub fn is_sorted(&self) -> bool where T: PartialOrd {
        let mut i = 1;
        while i < self.len() { if self[i] < self[i - 1] { return false; } i += 1; }
        true
    }
    pub fn binary_search(&self, x: &T) -> Result<usize, usize> where T: Ord { self.binary_search_by(|p| p.cmp(x)) }
    pub fn binary_search_by<F: FnMut(&T) -> Ordering>(&self, f: F) -> Result<usize, usize> {
        let mut f = f;
        let mut lo = 0;
        let mut hi = self.len();
        while lo < hi {
            let mid = lo + (hi - lo) / 2;
            match f(&self[mid]) {
                Ordering::Less => lo = mid + 1,
                Ordering::Greater => hi = mid,
                Ordering::Equal => return Ok(mid),
            }
        }
        Err(lo)
    }
    pub fn binary_search_by_key<B: Ord, F: FnMut(&T) -> B>(&self, b: &B, f: F) -> Result<usize, usize> {
        let mut f = f;
        self.binary_search_by(|k| f(k).cmp(b))
    }
    pub fn partition_point<P: FnMut(&T) -> bool>(&self, pred: P) -> usize {
        let mut pred = pred;
        let mut lo = 0;
        let mut hi = self.len();
        while lo < hi {
            let mid = lo + (hi - lo) / 2;
            if pred(&self[mid]) { lo = mid + 1; } else { hi = mid; }
        }
        lo
    }
    pub fn select_nth_unstable(&mut self, index: usize) where T: Ord { self.sort(); let _ = index; }
}

impl<T: Clone> [T] {
    pub fn join<S: Clone>(&self, sep: &S) -> Vec<S> where T: crate::borrow::Borrow<[S]> {
        let mut v = Vec::new();
        let mut i = 0;
        while i < self.len() {
            if i > 0 { v.push(sep.clone()); }
            v.extend_from_slice(self[i].borrow());
            i += 1;
        }
        v
    }
}

impl [u8] {
    pub fn is_ascii(&self) -> bool { self.iter().all(|b| *b < 128) }
    pub fn to_ascii_uppercase(&self) -> Vec<u8> { self.iter().map(|b| b.to_ascii_uppercase()).collect() }
    pub fn to_ascii_lowercase(&self) -> Vec<u8> { self.iter().map(|b| b.to_ascii_lowercase()).collect() }
    pub fn make_ascii_uppercase(&mut self) { let mut i = 0; while i < self.len() { self[i] = self[i].to_ascii_uppercase(); i += 1; } }
    pub fn make_ascii_lowercase(&mut self) { let mut i = 0; while i < self.len() { self[i] = self[i].to_ascii_lowercase(); i += 1; } }
    pub fn eq_ignore_ascii_case(&self, other: &[u8]) -> bool {
        if self.len() != other.len() { return false; }
        let mut i = 0;
        while i < self.len() { if self[i].to_ascii_lowercase() != other[i].to_ascii_lowercase() { return false; } i += 1; }
        true
    }
}

fn merge_sort<T, F: FnMut(&T, &T) -> bool>(v: &mut [T], less: &mut F) {
    let n = v.len();
    if n < 2 { return; }
    if n <= 20 {
        // insertion sort
        let mut i = 1;
        while i < n {
            let mut j = i;
            while j > 0 && less(&v[j], &v[j - 1]) { v.swap(j, j - 1); j -= 1; }
            i += 1;
        }
        return;
    }
    let mid = n / 2;
    {
        let (a, b) = v.split_at_mut(mid);
        merge_sort(a, less);
        merge_sort(b, less);
    }
    if !less(&v[mid], &v[mid - 1]) { return; }
    unsafe {
        let sz = intrinsics::size_of::<T>();
        let buf = crate::alloc::alloc_bytes(n * sz) as *mut T;
        let p = v.as_mut_ptr();
        let (mut i, mut j, mut k) = (0, mid, 0);
        while i < mid && j < n {
            if less(&*p.add(j), &*p.add(i)) {
                crate::ptr::copy_nonoverlapping(p.add(j) as *const T, buf.add(k), 1);
                j += 1;
            } else {
                crate::ptr::copy_nonoverlapping(p.add(i) as *const T, buf.add(k), 1);
                i += 1;
            }
            k += 1;
        }
        if i < mid { crate::ptr::copy_nonoverlapping(p.add(i) as *const T, buf.add(k), mid - i); k += mid - i; }
        if j < n { crate::ptr::copy_nonoverlapping(p.add(j) as *const T, buf.add(k), n - j); }
        crate::ptr::copy_nonoverlapping(buf as *const T, p, n);
        crate::sys::free(buf as *mut u8);
    }
}

// ---------- indexing with ranges ----------

pub trait SliceIndex<T> {
    type Output: ?Sized;
    fn get(self, s: &[T]) -> Option<&Self::Output>;
    fn get_mut(self, s: &mut [T]) -> Option<&mut Self::Output>;
    fn index(self, s: &[T]) -> &Self::Output;
    fn index_mut(self, s: &mut [T]) -> &mut Self::Output;
}
impl<T> SliceIndex<T> for usize {
    type Output = T;
    fn get(self, s: &[T]) -> Option<&T> { if self < s.len() { Some(&s[self]) } else { None } }
    fn get_mut(self, s: &mut [T]) -> Option<&mut T> { if self < s.len() { Some(&mut s[self]) } else { None } }
    fn index(self, s: &[T]) -> &T { &s[self] }
    fn index_mut(self, s: &mut [T]) -> &mut T { &mut s[self] }
}
impl<T, R: crate::ops::RangeBounds<usize>> SliceIndex<T> for R {
    type Output = [T];
    fn get(self, s: &[T]) -> Option<&[T]> {
        let (a, b) = self.__bounds(s.len());
        if a > b || b > s.len() { return None; }
        unsafe { Some(from_raw_parts(s.as_ptr().add(a), b - a)) }
    }
    fn get_mut(self, s: &mut [T]) -> Option<&mut [T]> {
        let (a, b) = self.__bounds(s.len());
        if a > b || b > s.len() { return None; }
        unsafe { Some(from_raw_parts_mut(s.as_mut_ptr().add(a), b - a)) }
    }
    fn index(self, s: &[T]) -> &[T] {
        let (a, b) = self.__bounds(s.len());
        range_check(a, b, s.len());
        unsafe { from_raw_parts(s.as_ptr().add(a), b - a) }
    }
    fn index_mut(self, s: &mut [T]) -> &mut [T] {
        let (a, b) = self.__bounds(s.len());
        range_check(a, b, s.len());
        unsafe { from_raw_parts_mut(s.as_mut_ptr().add(a), b - a) }
    }
}
impl<T> Index<Range<usize>> for [T] { type Output = [T]; fn index(&self, r: Range<usize>) -> &[T] { SliceIndex::index(r, self) } }
impl<T> Index<RangeInclusive<usize>> for [T] { type Output = [T]; fn index(&self, r: RangeInclusive<usize>) -> &[T] { SliceIndex::index(r, self) } }
impl<T> Index<RangeFrom<usize>> for [T] { type Output = [T]; fn index(&self, r: RangeFrom<usize>) -> &[T] { SliceIndex::index(r, self) } }
impl<T> Index<RangeTo<usize>> for [T] { type Output = [T]; fn index(&self, r: RangeTo<usize>) -> &[T] { SliceIndex::index(r, self) } }
impl<T> Index<RangeToInclusive<usize>> for [T] { type Output = [T]; fn index(&self, r: RangeToInclusive<usize>) -> &[T] { SliceIndex::index(r, self) } }
impl<T> Index<RangeFull> for [T] { type Output = [T]; fn index(&self, r: RangeFull) -> &[T] { SliceIndex::index(r, self) } }
impl<T> IndexMut<Range<usize>> for [T] { fn index_mut(&mut self, r: Range<usize>) -> &mut [T] { SliceIndex::index_mut(r, self) } }
impl<T> IndexMut<RangeInclusive<usize>> for [T] { fn index_mut(&mut self, r: RangeInclusive<usize>) -> &mut [T] { SliceIndex::index_mut(r, self) } }
impl<T> IndexMut<RangeFrom<usize>> for [T] { fn index_mut(&mut self, r: RangeFrom<usize>) -> &mut [T] { SliceIndex::index_mut(r, self) } }
impl<T> IndexMut<RangeTo<usize>> for [T] { fn index_mut(&mut self, r: RangeTo<usize>) -> &mut [T] { SliceIndex::index_mut(r, self) } }
impl<T> IndexMut<RangeToInclusive<usize>> for [T] { fn index_mut(&mut self, r: RangeToInclusive<usize>) -> &mut [T] { SliceIndex::index_mut(r, self) } }
impl<T> IndexMut<RangeFull> for [T] { fn index_mut(&mut self, r: RangeFull) -> &mut [T] { SliceIndex::index_mut(r, self) } }

// ---------- iterators ----------

pub struct Iter<'a, T> { ptr: *const T, i: usize, j: usize, _p: crate::marker::PhantomData<&'a T> }
impl<'a, T> Clone for Iter<'a, T> { fn clone(&self) -> Self { Iter { ptr: self.ptr, i: self.i, j: self.j, _p: crate::marker::PhantomData } } }
impl<'a, T> Iterator for Iter<'a, T> {
    type Item = &'a T;
    fn next(&mut self) -> Option<&'a T> {
        if self.i < self.j { let r = unsafe { &*self.ptr.add(self.i) }; self.i += 1; Some(r) } else { None }
    }
    fn size_hint(&self) -> (usize, Option<usize>) { (self.j - self.i, Some(self.j - self.i)) }
    fn count(self) -> usize { self.j - self.i }
    fn nth(&mut self, n: usize) -> Option<&'a T> {
        if n < self.j - self.i { self.i += n; self.next() } else { self.i = self.j; None }
    }
    fn last(self) -> Option<&'a T> { if self.i < self.j { unsafe { Some(&*self.ptr.add(self.j - 1)) } } else { None } }
}
impl<'a, T> DoubleEndedIterator for Iter<'a, T> {
    fn next_back(&mut self) -> Option<&'a T> {
        if self.i < self.j { self.j -= 1; unsafe { Some(&*self.ptr.add(self.j)) } } else { None }
    }
}
impl<'a, T> ExactSizeIterator for Iter<'a, T> { fn len(&self) -> usize { self.j - self.i } }
impl<'a, T> Iter<'a, T> {
    pub fn as_slice(&self) -> &'a [T] { unsafe { from_raw_parts(self.ptr.add(self.i), self.j - self.i) } }
}

pub struct IterMut<'a, T> { ptr: *mut T, i: usize, j: usize, _p: crate::marker::PhantomData<&'a T> }
impl<'a, T> Iterator for IterMut<'a, T> {
    type Item = &'a mut T;
    fn next(&mut self) -> Option<&'a mut T> {
        if self.i < self.j { let r = unsafe { &mut *self.ptr.add(self.i) }; self.i += 1; Some(r) } else { None }
    }
    fn size_hint(&self) -> (usize, Option<usize>) { (self.j - self.i, Some(self.j - self.i)) }
}
impl<'a, T> DoubleEndedIterator for IterMut<'a, T> {
    fn next_back(&mut self) -> Option<&'a mut T> {
        if self.i < self.j { self.j -= 1; unsafe { Some(&mut *self.ptr.add(self.j)) } } else { None }
    }
}
impl<'a, T> ExactSizeIterator for IterMut<'a, T> { fn len(&self) -> usize { self.j - self.i } }

impl<'a, T> IntoIterator for &'a [T] {
    type Item = &'a T;
    type IntoIter = Iter<'a, T>;
    fn into_iter(self) -> Iter<'a, T> { self.iter() }
}
impl<'a, T> IntoIterator for &'a mut [T] {
    type Item = &'a mut T;
    type IntoIter = IterMut<'a, T>;
    fn into_iter(self) -> IterMut<'a, T> { self.iter_mut() }
}
impl<'a, T, const N: usize> IntoIterator for &'a [T; N] {
    type Item = &'a T;
    type IntoIter = Iter<'a, T>;
    fn into_iter(self) -> Iter<'a, T> { let s: &[T] = self; s.iter() }
}
impl<'a, T, const N: usize> IntoIterator for &'a mut [T; N] {
    type Item = &'a mut T;
    type IntoIter = IterMut<'a, T>;
    fn into_iter(self) -> IterMut<'a, T> { let s: &mut [T] = self; s.iter_mut() }
}

pub struct Windows<'a, T> { v: &'a [T], size: usize, i: usize }
impl<'a, T> Iterator for Windows<'a, T> {
    type Item = &'a [T];
    fn next(&mut self) -> Option<&'a [T]> {
        if self.i + self.size > self.v.len() { return None; }
        let r = &self.v[self.i..self.i + self.size];
        self.i += 1;
        Some(r)
    }
}
impl<'a, T> DoubleEndedIterator for Windows<'a, T> {
    fn next_back(&mut self) -> Option<&'a [T]> {
        if self.i + self.size > self.v.len() { return None; }
        let n = self.v.len();
        let r = &self.v[n - self.size..];
        self.v = &self.v[..n - 1];
        Some(r)
    }
}
impl<'a, T> ExactSizeIterator for Windows<'a, T> {
    fn len(&self) -> usize { if self.i + self.size > self.v.len() { 0 } else { self.v.len() - self.size + 1 - self.i } }
}

pub struct Chunks<'a, T> { v: &'a [T], size: usize }
impl<'a, T> Iterator for Chunks<'a, T> {
    type Item = &'a [T];
    fn next(&mut self) -> Option<&'a [T]> {
        if self.v.len() == 0 { return None; }
        let n = if self.v.len() < self.size { self.v.len() } else { self.size };
        let r = &self.v[..n];
        self.v = &self.v[n..];
        Some(r)
    }
}
impl<'a, T> DoubleEndedIterator for Chunks<'a, T> {
    fn next_back(&mut self) -> Option<&'a [T]> {
        let len = self.v.len();
        if len == 0 { return None; }
        let rem = len % self.size;
        let n = if rem == 0 { self.size } else { rem };
        let r = &self.v[len - n..];
        self.v = &self.v[..len - n];
        Some(r)
    }
}
impl<'a, T> ExactSizeIterator for Chunks<'a, T> { fn len(&self) -> usize { (self.v.len() + self.size - 1) / self.size } }

pub struct RChunks<'a, T> { v: &'a [T], size: usize }
impl<'a, T> Iterator for RChunks<'a, T> {
    type Item = &'a [T];
    fn next(&mut self) -> Option<&'a [T]> {
        let len = self.v.len();
        if len == 0 { return None; }
        let n = if len < self.size { len } else { self.size };
        let r = &self.v[len - n..];
        self.v = &self.v[..len - n];
        Some(r)
    }
}

pub struct ChunksMut<'a, T> { ptr: *mut T, len: usize, size: usize, _p: crate::marker::PhantomData<&'a T> }
impl<'a, T> Iterator for ChunksMut<'a, T> {
    type Item = &'a mut [T];
    fn next(&mut self) -> Option<&'a mut [T]> {
        if self.len == 0 { return None; }
        let n = if self.len < self.size { self.len } else { self.size };
        let r = from_raw_parts_mut(self.ptr, n);
        self.ptr = unsafe { self.ptr.add(n) };
        self.len -= n;
        Some(r)
    }
}

pub struct Split<'a, T, F> { v: &'a [T], pred: F, done: bool }
impl<'a, T, F: FnMut(&T) -> bool> Iterator for Split<'a, T, F> {
    type Item = &'a [T];
    fn next(&mut self) -> Option<&'a [T]> {
        if self.done { return None; }
        let mut i = 0;
        while i < self.v.len() {
            if (self.pred)(&self.v[i]) {
                let r = &self.v[..i];
                self.v = &self.v[i + 1..];
                return Some(r);
            }
            i += 1;
        }
        self.done = true;
        Some(self.v)
    }
}
