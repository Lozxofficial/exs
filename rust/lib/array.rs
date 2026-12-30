// Array methods: arrays coerce to slices for everything else.
impl<T, const N: usize> [T; N] {
    pub fn as_slice(&self) -> &[T] { self }
    pub fn as_mut_slice(&mut self) -> &mut [T] { self }
}
impl<T, const N: usize> IntoIterator for [T; N] {
    type Item = T;
    type IntoIter = crate::vec::IntoIter<T>;
    fn into_iter(self) -> crate::vec::IntoIter<T> { crate::vec::Vec::from(self).into_iter() }
}
impl<T, const N: usize> AsRef<[T]> for [T; N] { fn as_ref(&self) -> &[T] { self } }
impl<T, const N: usize> crate::borrow::Borrow<[T]> for [T; N] { fn borrow(&self) -> &[T] { self } }

// range indexing of arrays goes through the slice
impl<T, const N: usize> crate::ops::Index<crate::ops::Range<usize>> for [T; N] { type Output = [T]; fn index(&self, r: crate::ops::Range<usize>) -> &[T] { let s: &[T] = self; &s[r] } }
impl<T, const N: usize> crate::ops::IndexMut<crate::ops::Range<usize>> for [T; N] { fn index_mut(&mut self, r: crate::ops::Range<usize>) -> &mut [T] { let s: &mut [T] = self; &mut s[r] } }
impl<T, const N: usize> crate::ops::Index<crate::ops::RangeInclusive<usize>> for [T; N] { type Output = [T]; fn index(&self, r: crate::ops::RangeInclusive<usize>) -> &[T] { let s: &[T] = self; &s[r] } }
impl<T, const N: usize> crate::ops::IndexMut<crate::ops::RangeInclusive<usize>> for [T; N] { fn index_mut(&mut self, r: crate::ops::RangeInclusive<usize>) -> &mut [T] { let s: &mut [T] = self; &mut s[r] } }
impl<T, const N: usize> crate::ops::Index<crate::ops::RangeFrom<usize>> for [T; N] { type Output = [T]; fn index(&self, r: crate::ops::RangeFrom<usize>) -> &[T] { let s: &[T] = self; &s[r] } }
impl<T, const N: usize> crate::ops::IndexMut<crate::ops::RangeFrom<usize>> for [T; N] { fn index_mut(&mut self, r: crate::ops::RangeFrom<usize>) -> &mut [T] { let s: &mut [T] = self; &mut s[r] } }
impl<T, const N: usize> crate::ops::Index<crate::ops::RangeTo<usize>> for [T; N] { type Output = [T]; fn index(&self, r: crate::ops::RangeTo<usize>) -> &[T] { let s: &[T] = self; &s[r] } }
impl<T, const N: usize> crate::ops::IndexMut<crate::ops::RangeTo<usize>> for [T; N] { fn index_mut(&mut self, r: crate::ops::RangeTo<usize>) -> &mut [T] { let s: &mut [T] = self; &mut s[r] } }
impl<T, const N: usize> crate::ops::Index<crate::ops::RangeToInclusive<usize>> for [T; N] { type Output = [T]; fn index(&self, r: crate::ops::RangeToInclusive<usize>) -> &[T] { let s: &[T] = self; &s[r] } }
impl<T, const N: usize> crate::ops::IndexMut<crate::ops::RangeToInclusive<usize>> for [T; N] { fn index_mut(&mut self, r: crate::ops::RangeToInclusive<usize>) -> &mut [T] { let s: &mut [T] = self; &mut s[r] } }
impl<T, const N: usize> crate::ops::Index<crate::ops::RangeFull> for [T; N] { type Output = [T]; fn index(&self, r: crate::ops::RangeFull) -> &[T] { let s: &[T] = self; &s[r] } }
impl<T, const N: usize> crate::ops::IndexMut<crate::ops::RangeFull> for [T; N] { fn index_mut(&mut self, r: crate::ops::RangeFull) -> &mut [T] { let s: &mut [T] = self; &mut s[r] } }
