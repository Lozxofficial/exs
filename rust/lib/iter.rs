// Iterators: the traits, the adapters (map, filter, zip...) and the
// iterators over ranges.
use crate::cmp::Ordering;
use crate::option::Option::{self, None, Some};
use crate::ops::{Add, Mul, Range, RangeFrom, RangeInclusive};
use crate::vec::Vec;

#[lang = "Iterator"]
pub trait Iterator {
    type Item;
    fn next(&mut self) -> Option<Self::Item>;

    fn size_hint(&self) -> (usize, Option<usize>) { (0, None) }
    fn count(self) -> usize where Self: Sized {
        let mut it = self;
        let mut n = 0;
        while let Some(_) = it.next() { n += 1; }
        n
    }
    fn last(self) -> Option<Self::Item> where Self: Sized {
        let mut it = self;
        let mut last = None;
        while let Some(x) = it.next() { last = Some(x); }
        last
    }
    fn nth(&mut self, n: usize) -> Option<Self::Item> {
        let mut i = 0;
        while i < n {
            if self.next().is_none() { return None; }
            i += 1;
        }
        self.next()
    }
    fn step_by(self, step: usize) -> StepBy<Self> where Self: Sized {
        if step == 0 { crate::panicking::panic_str("assertion failed: step != 0"); }
        StepBy { iter: self, step: step - 1, first: true }
    }
    fn chain<U: IntoIterator<Item = Self::Item>>(self, other: U) -> Chain<Self, U::IntoIter> where Self: Sized {
        Chain { a: Some(self), b: Some(other.into_iter()) }
    }
    fn zip<U: IntoIterator>(self, other: U) -> Zip<Self, U::IntoIter> where Self: Sized {
        Zip { a: self, b: other.into_iter() }
    }
    fn map<B, F: FnMut(Self::Item) -> B>(self, f: F) -> Map<Self, F> where Self: Sized { Map { iter: self, f: f } }
    fn for_each<F: FnMut(Self::Item)>(self, f: F) where Self: Sized {
        let mut it = self;
        let mut f = f;
        while let Some(x) = it.next() { f(x); }
    }
    fn filter<P: FnMut(&Self::Item) -> bool>(self, predicate: P) -> Filter<Self, P> where Self: Sized {
        Filter { iter: self, predicate: predicate }
    }
    fn filter_map<B, F: FnMut(Self::Item) -> Option<B>>(self, f: F) -> FilterMap<Self, F> where Self: Sized {
        FilterMap { iter: self, f: f }
    }
    fn enumerate(self) -> Enumerate<Self> where Self: Sized { Enumerate { iter: self, count: 0 } }
    fn peekable(self) -> Peekable<Self> where Self: Sized { Peekable { iter: self, peeked: None } }
    fn skip_while<P: FnMut(&Self::Item) -> bool>(self, predicate: P) -> SkipWhile<Self, P> where Self: Sized {
        SkipWhile { iter: self, flag: false, predicate: predicate }
    }
    fn take_while<P: FnMut(&Self::Item) -> bool>(self, predicate: P) -> TakeWhile<Self, P> where Self: Sized {
        TakeWhile { iter: self, flag: false, predicate: predicate }
    }
    fn map_while<B, P: FnMut(Self::Item) -> Option<B>>(self, predicate: P) -> MapWhile<Self, P> where Self: Sized {
        MapWhile { iter: self, predicate: predicate, done: false }
    }
    fn skip(self, n: usize) -> Skip<Self> where Self: Sized { Skip { iter: self, n: n } }
    fn take(self, n: usize) -> Take<Self> where Self: Sized { Take { iter: self, n: n } }
    fn scan<St, B, F: FnMut(&mut St, Self::Item) -> Option<B>>(self, initial_state: St, f: F) -> Scan<Self, St, F> where Self: Sized {
        Scan { iter: self, f: f, state: initial_state }
    }
    fn flat_map<U: IntoIterator, F: FnMut(Self::Item) -> U>(self, f: F) -> FlatMap<Self, U, F> where Self: Sized {
        FlatMap { iter: self, f: f, front: None, back: None }
    }
    fn flatten(self) -> Flatten<Self> where Self: Sized, Self::Item: IntoIterator {
        Flatten { iter: self, front: None, back: None }
    }
    fn fuse(self) -> Fuse<Self> where Self: Sized { Fuse { iter: Some(self) } }
    fn inspect<F: FnMut(&Self::Item)>(self, f: F) -> Inspect<Self, F> where Self: Sized { Inspect { iter: self, f: f } }
    fn by_ref(&mut self) -> &mut Self where Self: Sized { self }
    fn collect<B: FromIterator<Self::Item>>(self) -> B where Self: Sized { B::from_iter(self) }
    fn partition<B: Default + Extend<Self::Item>, F: FnMut(&Self::Item) -> bool>(self, f: F) -> (B, B) where Self: Sized {
        let mut left: B = Default::default();
        let mut right: B = Default::default();
        let mut f = f;
        let mut it = self;
        while let Some(x) = it.next() {
            if f(&x) { left.extend_one(x); } else { right.extend_one(x); }
        }
        (left, right)
    }
    fn fold<B, F: FnMut(B, Self::Item) -> B>(self, init: B, f: F) -> B where Self: Sized {
        let mut acc = init;
        let mut f = f;
        let mut it = self;
        while let Some(x) = it.next() { acc = f(acc, x); }
        acc
    }
    fn try_fold<B, E, F: FnMut(B, Self::Item) -> Result<B, E>>(&mut self, init: B, f: F) -> Result<B, E> where Self: Sized {
        let mut acc = init;
        let mut f = f;
        while let Some(x) = self.next() { acc = f(acc, x)?; }
        Ok(acc)
    }
    fn try_for_each<E, F: FnMut(Self::Item) -> Result<(), E>>(&mut self, f: F) -> Result<(), E> where Self: Sized {
        let mut f = f;
        while let Some(x) = self.next() { f(x)?; }
        Ok(())
    }
    fn reduce<F: FnMut(Self::Item, Self::Item) -> Self::Item>(self, f: F) -> Option<Self::Item> where Self: Sized {
        let mut it = self;
        let first = it.next()?;
        Some(it.fold(first, f))
    }
    fn all<F: FnMut(Self::Item) -> bool>(&mut self, f: F) -> bool where Self: Sized {
        let mut f = f;
        while let Some(x) = self.next() { if !f(x) { return false; } }
        true
    }
    fn any<F: FnMut(Self::Item) -> bool>(&mut self, f: F) -> bool where Self: Sized {
        let mut f = f;
        while let Some(x) = self.next() { if f(x) { return true; } }
        false
    }
    fn find<P: FnMut(&Self::Item) -> bool>(&mut self, predicate: P) -> Option<Self::Item> where Self: Sized {
        let mut p = predicate;
        while let Some(x) = self.next() { if p(&x) { return Some(x); } }
        None
    }
    fn find_map<B, F: FnMut(Self::Item) -> Option<B>>(&mut self, f: F) -> Option<B> where Self: Sized {
        let mut f = f;
        while let Some(x) = self.next() { if let Some(y) = f(x) { return Some(y); } }
        None
    }
    fn position<P: FnMut(Self::Item) -> bool>(&mut self, predicate: P) -> Option<usize> where Self: Sized {
        let mut p = predicate;
        let mut i = 0;
        while let Some(x) = self.next() {
            if p(x) { return Some(i); }
            i += 1;
        }
        None
    }
    fn rposition<P: FnMut(Self::Item) -> bool>(&mut self, predicate: P) -> Option<usize> where Self: Sized {
        let mut p = predicate;
        let mut i = 0;
        let mut found = None;
        while let Some(x) = self.next() {
            if p(x) { found = Some(i); }
            i += 1;
        }
        found
    }
    fn max(self) -> Option<Self::Item> where Self: Sized, Self::Item: Ord {
        self.reduce(|a, b| if b >= a { b } else { a })
    }
    fn min(self) -> Option<Self::Item> where Self: Sized, Self::Item: Ord {
        self.reduce(|a, b| if b < a { b } else { a })
    }
    fn max_by_key<B: Ord, F: FnMut(&Self::Item) -> B>(self, f: F) -> Option<Self::Item> where Self: Sized {
        let mut f = f;
        let mut it = self;
        let mut best = it.next()?;
        let mut bk = f(&best);
        while let Some(x) = it.next() {
            let k = f(&x);
            if k >= bk { best = x; bk = k; }
        }
        Some(best)
    }
    fn min_by_key<B: Ord, F: FnMut(&Self::Item) -> B>(self, f: F) -> Option<Self::Item> where Self: Sized {
        let mut f = f;
        let mut it = self;
        let mut best = it.next()?;
        let mut bk = f(&best);
        while let Some(x) = it.next() {
            let k = f(&x);
            if k < bk { best = x; bk = k; }
        }
        Some(best)
    }
    fn max_by<F: FnMut(&Self::Item, &Self::Item) -> Ordering>(self, compare: F) -> Option<Self::Item> where Self: Sized {
        let mut c = compare;
        self.reduce(|a, b| if c(&a, &b) == Ordering::Greater { a } else { b })
    }
    fn min_by<F: FnMut(&Self::Item, &Self::Item) -> Ordering>(self, compare: F) -> Option<Self::Item> where Self: Sized {
        let mut c = compare;
        self.reduce(|a, b| if c(&a, &b) == Ordering::Greater { b } else { a })
    }
    fn rev(self) -> Rev<Self> where Self: Sized + DoubleEndedIterator { Rev { iter: self } }
    fn unzip<A, B, FromA: Default + Extend<A>, FromB: Default + Extend<B>>(self) -> (FromA, FromB)
        where Self: Sized + Iterator<Item = (A, B)> {
        let mut a: FromA = Default::default();
        let mut b: FromB = Default::default();
        let mut it = self;
        while let Some((x, y)) = it.next() { a.extend_one(x); b.extend_one(y); }
        (a, b)
    }
    fn copied<'a, T: 'a + Copy>(self) -> Copied<Self> where Self: Sized + Iterator<Item = &'a T> { Copied { iter: self } }
    fn cloned<'a, T: 'a + Clone>(self) -> Cloned<Self> where Self: Sized + Iterator<Item = &'a T> { Cloned { iter: self } }
    fn cycle(self) -> Cycle<Self> where Self: Sized + Clone { Cycle { orig: self.clone(), iter: self } }
    fn sum<S: Sum<Self::Item>>(self) -> S where Self: Sized { S::sum(self) }
    fn product<P: Product<Self::Item>>(self) -> P where Self: Sized { P::product(self) }
    fn cmp<I: IntoIterator<Item = Self::Item>>(self, other: I) -> Ordering where Self::Item: Ord, Self: Sized {
        let mut a = self;
        let mut b = other.into_iter();
        loop {
            match (a.next(), b.next()) {
                (None, None) => return Ordering::Equal,
                (None, _) => return Ordering::Less,
                (_, None) => return Ordering::Greater,
                (Some(x), Some(y)) => match x.cmp(&y) { Ordering::Equal => {} c => return c },
            }
        }
    }
    fn eq<I: IntoIterator>(self, other: I) -> bool where Self::Item: PartialEq<I::Item>, Self: Sized {
        let mut a = self;
        let mut b = other.into_iter();
        loop {
            match (a.next(), b.next()) {
                (None, None) => return true,
                (Some(x), Some(y)) => if x != y { return false; },
                _ => return false,
            }
        }
    }
    fn is_sorted(self) -> bool where Self: Sized, Self::Item: PartialOrd {
        let mut it = self;
        let mut last = match it.next() { Some(x) => x, None => return true };
        while let Some(x) = it.next() {
            if x < last { return false; }
            last = x;
        }
        true
    }
}

pub trait DoubleEndedIterator: Iterator {
    fn next_back(&mut self) -> Option<Self::Item>;
    fn nth_back(&mut self, n: usize) -> Option<Self::Item> {
        let mut i = 0;
        while i < n {
            if self.next_back().is_none() { return None; }
            i += 1;
        }
        self.next_back()
    }
    fn rfind<P: FnMut(&Self::Item) -> bool>(&mut self, predicate: P) -> Option<Self::Item> where Self: Sized {
        let mut p = predicate;
        while let Some(x) = self.next_back() { if p(&x) { return Some(x); } }
        None
    }
    fn rfold<B, F: FnMut(B, Self::Item) -> B>(self, init: B, f: F) -> B where Self: Sized {
        let mut acc = init;
        let mut f = f;
        let mut it = self;
        while let Some(x) = it.next_back() { acc = f(acc, x); }
        acc
    }
}

pub trait ExactSizeIterator: Iterator {
    fn len(&self) -> usize { let (lo, _) = self.size_hint(); lo }
    fn is_empty(&self) -> bool { self.len() == 0 }
}

#[lang = "IntoIterator"]
pub trait IntoIterator {
    type Item;
    type IntoIter: Iterator<Item = Self::Item>;
    fn into_iter(self) -> Self::IntoIter;
}
impl<I: Iterator> IntoIterator for I {
    type Item = I::Item;
    type IntoIter = I;
    fn into_iter(self) -> I { self }
}

pub trait FromIterator<A>: Sized {
    fn from_iter<T: IntoIterator<Item = A>>(iter: T) -> Self;
}
pub trait Extend<A> {
    fn extend<T: IntoIterator<Item = A>>(&mut self, iter: T);
    fn extend_one(&mut self, item: A) { self.extend(Some(item)); }
}
pub trait Sum<A = Self>: Sized { fn sum<I: Iterator<Item = A>>(iter: I) -> Self; }
pub trait Product<A = Self>: Sized { fn product<I: Iterator<Item = A>>(iter: I) -> Self; }

impl Sum for __Int { fn sum<I: Iterator<Item = Self>>(iter: I) -> Self { iter.fold(0, |a, b| a + b) } }
impl<'a> Sum<&'a Self> for __Int { fn sum<I: Iterator<Item = &'a Self>>(iter: I) -> Self { iter.fold(0, |a, b| a + *b) } }
impl Product for __Int { fn product<I: Iterator<Item = Self>>(iter: I) -> Self { iter.fold(1, |a, b| a * b) } }
impl<'a> Product<&'a Self> for __Int { fn product<I: Iterator<Item = &'a Self>>(iter: I) -> Self { iter.fold(1, |a, b| a * *b) } }
impl Sum for __Float { fn sum<I: Iterator<Item = Self>>(iter: I) -> Self { iter.fold(-0.0, |a, b| a + b) } }
impl<'a> Sum<&'a Self> for __Float { fn sum<I: Iterator<Item = &'a Self>>(iter: I) -> Self { iter.fold(-0.0, |a, b| a + *b) } }
impl Product for __Float { fn product<I: Iterator<Item = Self>>(iter: I) -> Self { iter.fold(1.0, |a, b| a * b) } }
impl<'a> Product<&'a Self> for __Float { fn product<I: Iterator<Item = &'a Self>>(iter: I) -> Self { iter.fold(1.0, |a, b| a * *b) } }
impl<T, U: Sum<T>> Sum<Option<T>> for Option<U> {
    fn sum<I: Iterator<Item = Option<T>>>(iter: I) -> Option<U> {
        let mut failed = false;
        let s = U::sum(__OptionShunt { iter: iter, failed: &mut failed });
        if failed { None } else { Some(s) }
    }
}
impl<T, U: Sum<T>, E> Sum<Result<T, E>> for Result<U, E> {
    fn sum<I: Iterator<Item = Result<T, E>>>(iter: I) -> Result<U, E> {
        let mut err: Option<E> = None;
        let s = U::sum(__ResultShunt { iter: iter, err: &mut err });
        match err { Some(e) => Err(e), None => Ok(s) }
    }
}

pub struct __OptionShunt<'a, I> { pub iter: I, pub failed: &'a mut bool }
impl<'a, T, I: Iterator<Item = Option<T>>> Iterator for __OptionShunt<'a, I> {
    type Item = T;
    fn next(&mut self) -> Option<T> {
        if *self.failed { return None; }
        match self.iter.next() {
            Some(Some(x)) => Some(x),
            Some(None) => { *self.failed = true; None }
            None => None,
        }
    }
}
pub struct __ResultShunt<'a, I, E> { pub iter: I, pub err: &'a mut Option<E> }
impl<'a, T, E, I: Iterator<Item = Result<T, E>>> Iterator for __ResultShunt<'a, I, E> {
    type Item = T;
    fn next(&mut self) -> Option<T> {
        if self.err.is_some() { return None; }
        match self.iter.next() {
            Some(Ok(x)) => Some(x),
            Some(Err(e)) => { *self.err = Some(e); None }
            None => None,
        }
    }
}

impl<'a, I: Iterator + ?Sized> Iterator for &'a mut I {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> { (**self).next() }
}
impl<'a, I: DoubleEndedIterator + ?Sized> DoubleEndedIterator for &'a mut I {
    fn next_back(&mut self) -> Option<I::Item> { (**self).next_back() }
}

// ---------- adapters ----------

#[derive(Clone)]
pub struct Map<I, F> { iter: I, f: F }
impl<B, I: Iterator, F: FnMut(I::Item) -> B> Iterator for Map<I, F> {
    type Item = B;
    fn next(&mut self) -> Option<B> { match self.iter.next() { Some(x) => Some((self.f)(x)), None => None } }
    fn size_hint(&self) -> (usize, Option<usize>) { self.iter.size_hint() }
}
impl<B, I: DoubleEndedIterator, F: FnMut(I::Item) -> B> DoubleEndedIterator for Map<I, F> {
    fn next_back(&mut self) -> Option<B> { match self.iter.next_back() { Some(x) => Some((self.f)(x)), None => None } }
}
impl<B, I: ExactSizeIterator, F: FnMut(I::Item) -> B> ExactSizeIterator for Map<I, F> {}

#[derive(Clone)]
pub struct Filter<I, P> { iter: I, predicate: P }
impl<I: Iterator, P: FnMut(&I::Item) -> bool> Iterator for Filter<I, P> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        while let Some(x) = self.iter.next() { if (self.predicate)(&x) { return Some(x); } }
        None
    }
}
impl<I: DoubleEndedIterator, P: FnMut(&I::Item) -> bool> DoubleEndedIterator for Filter<I, P> {
    fn next_back(&mut self) -> Option<I::Item> {
        while let Some(x) = self.iter.next_back() { if (self.predicate)(&x) { return Some(x); } }
        None
    }
}

#[derive(Clone)]
pub struct FilterMap<I, F> { iter: I, f: F }
impl<B, I: Iterator, F: FnMut(I::Item) -> Option<B>> Iterator for FilterMap<I, F> {
    type Item = B;
    fn next(&mut self) -> Option<B> {
        while let Some(x) = self.iter.next() { if let Some(y) = (self.f)(x) { return Some(y); } }
        None
    }
}
impl<B, I: DoubleEndedIterator, F: FnMut(I::Item) -> Option<B>> DoubleEndedIterator for FilterMap<I, F> {
    fn next_back(&mut self) -> Option<B> {
        while let Some(x) = self.iter.next_back() { if let Some(y) = (self.f)(x) { return Some(y); } }
        None
    }
}

#[derive(Clone)]
pub struct Enumerate<I> { iter: I, count: usize }
impl<I: Iterator> Iterator for Enumerate<I> {
    type Item = (usize, I::Item);
    fn next(&mut self) -> Option<(usize, I::Item)> {
        match self.iter.next() {
            Some(x) => { let i = self.count; self.count += 1; Some((i, x)) }
            None => None,
        }
    }
    fn size_hint(&self) -> (usize, Option<usize>) { self.iter.size_hint() }
}
impl<I: DoubleEndedIterator + ExactSizeIterator> DoubleEndedIterator for Enumerate<I> {
    fn next_back(&mut self) -> Option<(usize, I::Item)> {
        let len = self.iter.len();
        match self.iter.next_back() { Some(x) => Some((self.count + len - 1, x)), None => None }
    }
}
impl<I: ExactSizeIterator> ExactSizeIterator for Enumerate<I> {}

#[derive(Clone)]
pub struct Zip<A, B> { a: A, b: B }
impl<A: Iterator, B: Iterator> Iterator for Zip<A, B> {
    type Item = (A::Item, B::Item);
    fn next(&mut self) -> Option<(A::Item, B::Item)> {
        let x = self.a.next()?;
        let y = self.b.next()?;
        Some((x, y))
    }
}
impl<A: DoubleEndedIterator + ExactSizeIterator, B: DoubleEndedIterator + ExactSizeIterator> DoubleEndedIterator for Zip<A, B> {
    fn next_back(&mut self) -> Option<(A::Item, B::Item)> {
        let mut la = self.a.len();
        let mut lb = self.b.len();
        while la > lb { self.a.next_back(); la -= 1; }
        while lb > la { self.b.next_back(); lb -= 1; }
        let x = self.a.next_back()?;
        let y = self.b.next_back()?;
        Some((x, y))
    }
}
impl<A: ExactSizeIterator, B: ExactSizeIterator> ExactSizeIterator for Zip<A, B> {
    fn len(&self) -> usize { let a = self.a.len(); let b = self.b.len(); if a < b { a } else { b } }
}
pub fn zip<A: IntoIterator, B: IntoIterator>(a: A, b: B) -> Zip<A::IntoIter, B::IntoIter> {
    Zip { a: a.into_iter(), b: b.into_iter() }
}

#[derive(Clone)]
pub struct Chain<A, B> { a: Option<A>, b: Option<B> }
impl<A: Iterator, B: Iterator<Item = A::Item>> Iterator for Chain<A, B> {
    type Item = A::Item;
    fn next(&mut self) -> Option<A::Item> {
        if let Some(a) = &mut self.a {
            match a.next() { Some(x) => return Some(x), None => { self.a = None; } }
        }
        match &mut self.b { Some(b) => b.next(), None => None }
    }
}
impl<A: DoubleEndedIterator, B: DoubleEndedIterator<Item = A::Item>> DoubleEndedIterator for Chain<A, B> {
    fn next_back(&mut self) -> Option<A::Item> {
        if let Some(b) = &mut self.b {
            match b.next_back() { Some(x) => return Some(x), None => { self.b = None; } }
        }
        match &mut self.a { Some(a) => a.next_back(), None => None }
    }
}

#[derive(Clone)]
pub struct Rev<I> { iter: I }
impl<I: DoubleEndedIterator> Iterator for Rev<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> { self.iter.next_back() }
    fn size_hint(&self) -> (usize, Option<usize>) { self.iter.size_hint() }
}
impl<I: DoubleEndedIterator> DoubleEndedIterator for Rev<I> {
    fn next_back(&mut self) -> Option<I::Item> { self.iter.next() }
}
impl<I: DoubleEndedIterator + ExactSizeIterator> ExactSizeIterator for Rev<I> {}

#[derive(Clone)]
pub struct Skip<I> { iter: I, n: usize }
impl<I: Iterator> Iterator for Skip<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        while self.n > 0 { self.n -= 1; self.iter.next()?; }
        self.iter.next()
    }
}
impl<I: DoubleEndedIterator + ExactSizeIterator> DoubleEndedIterator for Skip<I> {
    fn next_back(&mut self) -> Option<I::Item> {
        if self.iter.len() > self.n { self.iter.next_back() } else { None }
    }
}
impl<I: ExactSizeIterator> ExactSizeIterator for Skip<I> {
    fn len(&self) -> usize { let l = self.iter.len(); if l > self.n { l - self.n } else { 0 } }
}

#[derive(Clone)]
pub struct Take<I> { iter: I, n: usize }
impl<I: Iterator> Iterator for Take<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        if self.n == 0 { return None; }
        self.n -= 1;
        self.iter.next()
    }
}
impl<I: DoubleEndedIterator + ExactSizeIterator> DoubleEndedIterator for Take<I> {
    fn next_back(&mut self) -> Option<I::Item> {
        if self.n == 0 { return None; }
        let mut l = self.iter.len();
        while l > self.n { self.iter.next_back(); l -= 1; }
        self.n -= 1;
        self.iter.next_back()
    }
}
impl<I: ExactSizeIterator> ExactSizeIterator for Take<I> {
    fn len(&self) -> usize { let l = self.iter.len(); if l < self.n { l } else { self.n } }
}

#[derive(Clone)]
pub struct StepBy<I> { iter: I, step: usize, first: bool }
impl<I: Iterator> Iterator for StepBy<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        if self.first { self.first = false; self.iter.next() } else { self.iter.nth(self.step) }
    }
}

#[derive(Clone)]
pub struct SkipWhile<I, P> { iter: I, flag: bool, predicate: P }
impl<I: Iterator, P: FnMut(&I::Item) -> bool> Iterator for SkipWhile<I, P> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        loop {
            let x = self.iter.next()?;
            if self.flag || !(self.predicate)(&x) { self.flag = true; return Some(x); }
        }
    }
}

#[derive(Clone)]
pub struct TakeWhile<I, P> { iter: I, flag: bool, predicate: P }
impl<I: Iterator, P: FnMut(&I::Item) -> bool> Iterator for TakeWhile<I, P> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        if self.flag { return None; }
        let x = self.iter.next()?;
        if (self.predicate)(&x) { Some(x) } else { self.flag = true; None }
    }
}

pub struct MapWhile<I, P> { iter: I, predicate: P, done: bool }
impl<B, I: Iterator, P: FnMut(I::Item) -> Option<B>> Iterator for MapWhile<I, P> {
    type Item = B;
    fn next(&mut self) -> Option<B> {
        if self.done { return None; }
        let x = self.iter.next()?;
        let r = (self.predicate)(x);
        if r.is_none() { self.done = true; }
        r
    }
}

#[derive(Clone)]
pub struct Scan<I, St, F> { iter: I, f: F, state: St }
impl<B, I: Iterator, St, F: FnMut(&mut St, I::Item) -> Option<B>> Iterator for Scan<I, St, F> {
    type Item = B;
    fn next(&mut self) -> Option<B> {
        let x = self.iter.next()?;
        (self.f)(&mut self.state, x)
    }
}

pub struct FlatMap<I, U: IntoIterator, F> { iter: I, f: F, front: Option<U::IntoIter>, back: Option<U::IntoIter> }
impl<I: Iterator, U: IntoIterator, F: FnMut(I::Item) -> U> Iterator for FlatMap<I, U, F> {
    type Item = U::Item;
    fn next(&mut self) -> Option<U::Item> {
        loop {
            if let Some(inner) = &mut self.front {
                match inner.next() { Some(x) => return Some(x), None => { self.front = None; } }
            }
            match self.iter.next() {
                Some(x) => { self.front = Some((self.f)(x).into_iter()); }
                None => {
                    return match &mut self.back { Some(b) => b.next(), None => None };
                }
            }
        }
    }
}
impl<I: DoubleEndedIterator, U: IntoIterator, F: FnMut(I::Item) -> U> DoubleEndedIterator for FlatMap<I, U, F>
    where U::IntoIter: DoubleEndedIterator {
    fn next_back(&mut self) -> Option<U::Item> {
        loop {
            if let Some(inner) = &mut self.back {
                match inner.next_back() { Some(x) => return Some(x), None => { self.back = None; } }
            }
            match self.iter.next_back() {
                Some(x) => { self.back = Some((self.f)(x).into_iter()); }
                None => {
                    return match &mut self.front { Some(b) => b.next_back(), None => None };
                }
            }
        }
    }
}

pub struct Flatten<I: Iterator> where I::Item: IntoIterator { iter: I, front: Option<<I::Item as IntoIterator>::IntoIter>, back: Option<<I::Item as IntoIterator>::IntoIter> }
impl<I: Iterator> Iterator for Flatten<I> where I::Item: IntoIterator {
    type Item = <I::Item as IntoIterator>::Item;
    fn next(&mut self) -> Option<<I::Item as IntoIterator>::Item> {
        loop {
            if let Some(inner) = &mut self.front {
                match inner.next() { Some(x) => return Some(x), None => { self.front = None; } }
            }
            match self.iter.next() {
                Some(x) => { self.front = Some(x.into_iter()); }
                None => {
                    return match &mut self.back { Some(b) => b.next(), None => None };
                }
            }
        }
    }
}

#[derive(Clone)]
pub struct Fuse<I> { iter: Option<I> }
impl<I: Iterator> Iterator for Fuse<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        let r = match &mut self.iter { Some(it) => it.next(), None => return None };
        if r.is_none() { self.iter = None; }
        r
    }
}

#[derive(Clone)]
pub struct Inspect<I, F> { iter: I, f: F }
impl<I: Iterator, F: FnMut(&I::Item)> Iterator for Inspect<I, F> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        let x = self.iter.next()?;
        (self.f)(&x);
        Some(x)
    }
}

#[derive(Clone)]
pub struct Peekable<I: Iterator> { iter: I, peeked: Option<Option<I::Item>> }
impl<I: Iterator> Iterator for Peekable<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        match self.peeked.take() { Some(v) => v, None => self.iter.next() }
    }
    fn count(self) -> usize {
        let mut it = self;
        let mut n = 0;
        while let Some(_) = it.next() { n += 1; }
        n
    }
}
impl<I: Iterator> Peekable<I> {
    pub fn peek(&mut self) -> Option<&I::Item> {
        if self.peeked.is_none() { self.peeked = Some(self.iter.next()); }
        match &self.peeked { Some(Some(x)) => Some(x), _ => None }
    }
    pub fn peek_mut(&mut self) -> Option<&mut I::Item> {
        if self.peeked.is_none() { self.peeked = Some(self.iter.next()); }
        match &mut self.peeked { Some(Some(x)) => Some(x), _ => None }
    }
    pub fn next_if<F: FnOnce(&I::Item) -> bool>(&mut self, func: F) -> Option<I::Item> {
        let take = match self.peek() { Some(x) => func(x), None => false };
        if take { self.next() } else { None }
    }
    pub fn next_if_eq<T: ?Sized>(&mut self, expected: &T) -> Option<I::Item> where I::Item: PartialEq<T> {
        let take = match self.peek() { Some(x) => *x == *expected, None => false };
        if take { self.next() } else { None }
    }
}

#[derive(Clone)]
pub struct Copied<I> { iter: I }
impl<'a, T: 'a + Copy, I: Iterator<Item = &'a T>> Iterator for Copied<I> {
    type Item = T;
    fn next(&mut self) -> Option<T> { match self.iter.next() { Some(x) => Some(*x), None => None } }
    fn size_hint(&self) -> (usize, Option<usize>) { self.iter.size_hint() }
}
impl<'a, T: 'a + Copy, I: DoubleEndedIterator<Item = &'a T>> DoubleEndedIterator for Copied<I> {
    fn next_back(&mut self) -> Option<T> { match self.iter.next_back() { Some(x) => Some(*x), None => None } }
}
impl<'a, T: 'a + Copy, I: ExactSizeIterator<Item = &'a T>> ExactSizeIterator for Copied<I> {}

#[derive(Clone)]
pub struct Cloned<I> { iter: I }
impl<'a, T: 'a + Clone, I: Iterator<Item = &'a T>> Iterator for Cloned<I> {
    type Item = T;
    fn next(&mut self) -> Option<T> { match self.iter.next() { Some(x) => Some(x.clone()), None => None } }
    fn size_hint(&self) -> (usize, Option<usize>) { self.iter.size_hint() }
}
impl<'a, T: 'a + Clone, I: DoubleEndedIterator<Item = &'a T>> DoubleEndedIterator for Cloned<I> {
    fn next_back(&mut self) -> Option<T> { match self.iter.next_back() { Some(x) => Some(x.clone()), None => None } }
}
impl<'a, T: 'a + Clone, I: ExactSizeIterator<Item = &'a T>> ExactSizeIterator for Cloned<I> {}

#[derive(Clone)]
pub struct Cycle<I> { orig: I, iter: I }
impl<I: Clone + Iterator> Iterator for Cycle<I> {
    type Item = I::Item;
    fn next(&mut self) -> Option<I::Item> {
        match self.iter.next() {
            Some(x) => Some(x),
            None => { self.iter = self.orig.clone(); self.iter.next() }
        }
    }
}

// ---------- sources ----------

pub struct Empty<T> { _p: crate::marker::PhantomData<T> }
impl<T> Iterator for Empty<T> { type Item = T; fn next(&mut self) -> Option<T> { None } }
pub fn empty<T>() -> Empty<T> { Empty { _p: crate::marker::PhantomData } }

#[derive(Clone)]
pub struct Once<T> { v: Option<T> }
impl<T> Iterator for Once<T> { type Item = T; fn next(&mut self) -> Option<T> { self.v.take() } }
impl<T> DoubleEndedIterator for Once<T> { fn next_back(&mut self) -> Option<T> { self.v.take() } }
pub fn once<T>(value: T) -> Once<T> { Once { v: Some(value) } }

#[derive(Clone)]
pub struct Repeat<T> { v: T }
impl<T: Clone> Iterator for Repeat<T> { type Item = T; fn next(&mut self) -> Option<T> { Some(self.v.clone()) } }
pub fn repeat<T: Clone>(v: T) -> Repeat<T> { Repeat { v: v } }
pub fn repeat_n<T: Clone>(v: T, n: usize) -> Take<Repeat<T>> { Take { iter: Repeat { v: v }, n: n } }

pub struct FromFn<F> { f: F }
impl<T, F: FnMut() -> Option<T>> Iterator for FromFn<F> { type Item = T; fn next(&mut self) -> Option<T> { (self.f)() } }
pub fn from_fn<T, F: FnMut() -> Option<T>>(f: F) -> FromFn<F> { FromFn { f: f } }

pub struct RepeatWith<F> { f: F }
impl<T, F: FnMut() -> T> Iterator for RepeatWith<F> { type Item = T; fn next(&mut self) -> Option<T> { Some((self.f)()) } }
pub fn repeat_with<T, F: FnMut() -> T>(f: F) -> RepeatWith<F> { RepeatWith { f: f } }

pub struct Successors<T, F> { next: Option<T>, f: F }
impl<T, F: FnMut(&T) -> Option<T>> Iterator for Successors<T, F> {
    type Item = T;
    fn next(&mut self) -> Option<T> {
        let item = self.next.take()?;
        self.next = (self.f)(&item);
        Some(item)
    }
}
pub fn successors<T, F: FnMut(&T) -> Option<T>>(first: Option<T>, succ: F) -> Successors<T, F> {
    Successors { next: first, f: succ }
}

// ---------- ranges ----------

pub trait Step: Copy + PartialOrd {
    fn __forward(self, n: usize) -> Self;
    fn __backward(self, n: usize) -> Self;
    fn __between(a: Self, b: Self) -> usize;
}
impl Step for __Int {
    fn __forward(self, n: usize) -> Self { self + (n as Self) }
    fn __backward(self, n: usize) -> Self { self - (n as Self) }
    fn __between(a: Self, b: Self) -> usize {
        if b <= a { 0 } else if crate::intrinsics::is_signed::<Self>() { ((b as i64) - (a as i64)) as usize } else { ((b as u64) - (a as u64)) as usize }
    }
}
impl Step for char {
    fn __forward(self, n: usize) -> char {
        let mut c = self as u32 + n as u32;
        if (self as u32) < 0xD800 && c >= 0xD800 { c += 0x800; }
        unsafe { crate::mem::transmute::<u32, char>(c) }
    }
    fn __backward(self, n: usize) -> char {
        let mut c = self as u32 - n as u32;
        if (self as u32) >= 0xE000 && c < 0xE000 { c -= 0x800; }
        unsafe { crate::mem::transmute::<u32, char>(c) }
    }
    fn __between(a: char, b: char) -> usize {
        let (x, y) = (a as u32, b as u32);
        if y <= x { return 0; }
        let mut d = (y - x) as usize;
        if x < 0xD800 && y >= 0xE000 { d -= 0x800; }
        d
    }
}

impl<A: Step> Iterator for Range<A> {
    type Item = A;
    fn next(&mut self) -> Option<A> {
        if self.start < self.end {
            let v = self.start;
            self.start = v.__forward(1);
            Some(v)
        } else { None }
    }
    fn size_hint(&self) -> (usize, Option<usize>) { let n = A::__between(self.start, self.end); (n, Some(n)) }
    fn nth(&mut self, n: usize) -> Option<A> {
        let len = A::__between(self.start, self.end);
        if n < len {
            let v = self.start.__forward(n);
            self.start = v.__forward(1);
            Some(v)
        } else { self.start = self.end; None }
    }
    fn count(self) -> usize { A::__between(self.start, self.end) }
    fn last(self) -> Option<A> { if self.start < self.end { Some(self.end.__backward(1)) } else { None } }
}
impl<A: Step> DoubleEndedIterator for Range<A> {
    fn next_back(&mut self) -> Option<A> {
        if self.start < self.end { self.end = self.end.__backward(1); Some(self.end) } else { None }
    }
}
impl<A: Step> ExactSizeIterator for Range<A> {}

impl<A: Step> Iterator for RangeInclusive<A> {
    type Item = A;
    fn next(&mut self) -> Option<A> {
        if self.exhausted || !(self.start <= self.end) { return None; }
        let v = self.start;
        if self.start < self.end { self.start = v.__forward(1); } else { self.exhausted = true; }
        Some(v)
    }
    fn size_hint(&self) -> (usize, Option<usize>) {
        if self.exhausted || !(self.start <= self.end) { return (0, Some(0)); }
        let n = A::__between(self.start, self.end) + 1;
        (n, Some(n))
    }
    fn count(self) -> usize { self.size_hint().0 }
}
impl<A: Step> DoubleEndedIterator for RangeInclusive<A> {
    fn next_back(&mut self) -> Option<A> {
        if self.exhausted || !(self.start <= self.end) { return None; }
        let v = self.end;
        if self.start < self.end { self.end = v.__backward(1); } else { self.exhausted = true; }
        Some(v)
    }
}
impl<A: Step> ExactSizeIterator for RangeInclusive<A> {}

impl<A: Step> Iterator for RangeFrom<A> {
    type Item = A;
    fn next(&mut self) -> Option<A> { let v = self.start; self.start = v.__forward(1); Some(v) }
}
