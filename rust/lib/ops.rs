// Operator traits. Arithmetic on primitive types is built into the
// compiler; these impls are what generic code (T: Add<Output = T>) uses.

#[lang = "Add"] pub trait Add<Rhs = Self> { type Output; fn add(self, rhs: Rhs) -> Self::Output; }
#[lang = "Sub"] pub trait Sub<Rhs = Self> { type Output; fn sub(self, rhs: Rhs) -> Self::Output; }
#[lang = "Mul"] pub trait Mul<Rhs = Self> { type Output; fn mul(self, rhs: Rhs) -> Self::Output; }
#[lang = "Div"] pub trait Div<Rhs = Self> { type Output; fn div(self, rhs: Rhs) -> Self::Output; }
#[lang = "Rem"] pub trait Rem<Rhs = Self> { type Output; fn rem(self, rhs: Rhs) -> Self::Output; }
#[lang = "BitAnd"] pub trait BitAnd<Rhs = Self> { type Output; fn bitand(self, rhs: Rhs) -> Self::Output; }
#[lang = "BitOr"] pub trait BitOr<Rhs = Self> { type Output; fn bitor(self, rhs: Rhs) -> Self::Output; }
#[lang = "BitXor"] pub trait BitXor<Rhs = Self> { type Output; fn bitxor(self, rhs: Rhs) -> Self::Output; }
#[lang = "Shl"] pub trait Shl<Rhs = Self> { type Output; fn shl(self, rhs: Rhs) -> Self::Output; }
#[lang = "Shr"] pub trait Shr<Rhs = Self> { type Output; fn shr(self, rhs: Rhs) -> Self::Output; }
#[lang = "Neg"] pub trait Neg { type Output; fn neg(self) -> Self::Output; }
#[lang = "Not"] pub trait Not { type Output; fn not(self) -> Self::Output; }
#[lang = "AddAssign"] pub trait AddAssign<Rhs = Self> { fn add_assign(&mut self, rhs: Rhs); }
#[lang = "SubAssign"] pub trait SubAssign<Rhs = Self> { fn sub_assign(&mut self, rhs: Rhs); }
#[lang = "MulAssign"] pub trait MulAssign<Rhs = Self> { fn mul_assign(&mut self, rhs: Rhs); }
#[lang = "DivAssign"] pub trait DivAssign<Rhs = Self> { fn div_assign(&mut self, rhs: Rhs); }
#[lang = "RemAssign"] pub trait RemAssign<Rhs = Self> { fn rem_assign(&mut self, rhs: Rhs); }
#[lang = "BitAndAssign"] pub trait BitAndAssign<Rhs = Self> { fn bitand_assign(&mut self, rhs: Rhs); }
#[lang = "BitOrAssign"] pub trait BitOrAssign<Rhs = Self> { fn bitor_assign(&mut self, rhs: Rhs); }
#[lang = "BitXorAssign"] pub trait BitXorAssign<Rhs = Self> { fn bitxor_assign(&mut self, rhs: Rhs); }
#[lang = "ShlAssign"] pub trait ShlAssign<Rhs = Self> { fn shl_assign(&mut self, rhs: Rhs); }
#[lang = "ShrAssign"] pub trait ShrAssign<Rhs = Self> { fn shr_assign(&mut self, rhs: Rhs); }

impl Add for __Int { type Output = Self; fn add(self, rhs: Self) -> Self { self + rhs } }
impl Sub for __Int { type Output = Self; fn sub(self, rhs: Self) -> Self { self - rhs } }
impl Mul for __Int { type Output = Self; fn mul(self, rhs: Self) -> Self { self * rhs } }
impl Div for __Int { type Output = Self; fn div(self, rhs: Self) -> Self { self / rhs } }
impl Rem for __Int { type Output = Self; fn rem(self, rhs: Self) -> Self { self % rhs } }
impl BitAnd for __Int { type Output = Self; fn bitand(self, rhs: Self) -> Self { self & rhs } }
impl BitOr for __Int { type Output = Self; fn bitor(self, rhs: Self) -> Self { self | rhs } }
impl BitXor for __Int { type Output = Self; fn bitxor(self, rhs: Self) -> Self { self ^ rhs } }
impl Shl<u32> for __Int { type Output = Self; fn shl(self, rhs: u32) -> Self { self << rhs } }
impl Shr<u32> for __Int { type Output = Self; fn shr(self, rhs: u32) -> Self { self >> rhs } }
impl Neg for __Int { type Output = Self; fn neg(self) -> Self { 0 - self } }
impl Not for __Int { type Output = Self; fn not(self) -> Self { !self } }
impl AddAssign for __Int { fn add_assign(&mut self, rhs: Self) { *self = *self + rhs; } }
impl SubAssign for __Int { fn sub_assign(&mut self, rhs: Self) { *self = *self - rhs; } }
impl MulAssign for __Int { fn mul_assign(&mut self, rhs: Self) { *self = *self * rhs; } }
impl DivAssign for __Int { fn div_assign(&mut self, rhs: Self) { *self = *self / rhs; } }
impl RemAssign for __Int { fn rem_assign(&mut self, rhs: Self) { *self = *self % rhs; } }
impl BitAndAssign for __Int { fn bitand_assign(&mut self, rhs: Self) { *self = *self & rhs; } }
impl BitOrAssign for __Int { fn bitor_assign(&mut self, rhs: Self) { *self = *self | rhs; } }
impl BitXorAssign for __Int { fn bitxor_assign(&mut self, rhs: Self) { *self = *self ^ rhs; } }
impl Add for __Float { type Output = Self; fn add(self, rhs: Self) -> Self { self + rhs } }
impl Sub for __Float { type Output = Self; fn sub(self, rhs: Self) -> Self { self - rhs } }
impl Mul for __Float { type Output = Self; fn mul(self, rhs: Self) -> Self { self * rhs } }
impl Div for __Float { type Output = Self; fn div(self, rhs: Self) -> Self { self / rhs } }
impl Rem for __Float { type Output = Self; fn rem(self, rhs: Self) -> Self { self % rhs } }
impl Neg for __Float { type Output = Self; fn neg(self) -> Self { -self } }
impl AddAssign for __Float { fn add_assign(&mut self, rhs: Self) { *self = *self + rhs; } }
impl SubAssign for __Float { fn sub_assign(&mut self, rhs: Self) { *self = *self - rhs; } }
impl MulAssign for __Float { fn mul_assign(&mut self, rhs: Self) { *self = *self * rhs; } }
impl DivAssign for __Float { fn div_assign(&mut self, rhs: Self) { *self = *self / rhs; } }
impl Not for bool { type Output = bool; fn not(self) -> bool { !self } }
impl BitAnd for bool { type Output = bool; fn bitand(self, rhs: bool) -> bool { self & rhs } }
impl BitOr for bool { type Output = bool; fn bitor(self, rhs: bool) -> bool { self | rhs } }
impl BitXor for bool { type Output = bool; fn bitxor(self, rhs: bool) -> bool { self ^ rhs } }

#[lang = "Deref"] pub trait Deref { type Target: ?Sized; fn deref(&self) -> &Self::Target; }
#[lang = "DerefMut"] pub trait DerefMut: Deref { fn deref_mut(&mut self) -> &mut Self::Target; }
#[lang = "Index"] pub trait Index<Idx> { type Output: ?Sized; fn index(&self, index: Idx) -> &Self::Output; }
#[lang = "IndexMut"] pub trait IndexMut<Idx>: Index<Idx> { fn index_mut(&mut self, index: Idx) -> &mut Self::Output; }
#[lang = "Drop"] pub trait Drop { fn drop(&mut self); }

#[lang = "FnOnce"] pub trait FnOnce<Args> { type Output; }
#[lang = "FnMut"] pub trait FnMut<Args>: FnOnce<Args> {}
#[lang = "Fn"] pub trait Fn<Args>: FnMut<Args> {}

#[derive(Clone, Copy, PartialEq, Eq, Hash, Default)]
#[lang = "Range"] pub struct Range<Idx> { pub start: Idx, pub end: Idx }
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
#[lang = "RangeFrom"] pub struct RangeFrom<Idx> { pub start: Idx }
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
#[lang = "RangeTo"] pub struct RangeTo<Idx> { pub end: Idx }
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
#[lang = "RangeToInclusive"] pub struct RangeToInclusive<Idx> { pub end: Idx }
#[derive(Clone, Copy, PartialEq, Eq, Hash, Default)]
#[lang = "RangeFull"] pub struct RangeFull;
#[derive(Clone, PartialEq, Eq, Hash)]
#[lang = "RangeInclusive"] pub struct RangeInclusive<Idx> { pub start: Idx, pub end: Idx, pub exhausted: bool }

impl<Idx> RangeInclusive<Idx> {
    pub fn new(start: Idx, end: Idx) -> Self { RangeInclusive { start: start, end: end, exhausted: false } }
    pub fn start(&self) -> &Idx { &self.start }
    pub fn end(&self) -> &Idx { &self.end }
    pub fn into_inner(self) -> (Idx, Idx) { (self.start, self.end) }
}
impl<Idx: PartialOrd> Range<Idx> {
    pub fn contains(&self, item: &Idx) -> bool { *item >= self.start && *item < self.end }
    pub fn is_empty(&self) -> bool { !(self.start < self.end) }
}
impl<Idx: PartialOrd> RangeInclusive<Idx> {
    pub fn contains(&self, item: &Idx) -> bool { *item >= self.start && *item <= self.end }
    pub fn is_empty(&self) -> bool { self.exhausted || !(self.start <= self.end) }
}
impl<Idx: PartialOrd> RangeFrom<Idx> { pub fn contains(&self, item: &Idx) -> bool { *item >= self.start } }
impl<Idx: PartialOrd> RangeTo<Idx> { pub fn contains(&self, item: &Idx) -> bool { *item < self.end } }
impl<Idx: PartialOrd> RangeToInclusive<Idx> { pub fn contains(&self, item: &Idx) -> bool { *item <= self.end } }

impl<Idx: crate::fmt::Debug> crate::fmt::Debug for Range<Idx> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        self.start.fmt(f)?; f.write_str("..")?; self.end.fmt(f)
    }
}
impl<Idx: crate::fmt::Debug> crate::fmt::Debug for RangeInclusive<Idx> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        self.start.fmt(f)?; f.write_str("..=")?; self.end.fmt(f)
    }
}
impl<Idx: crate::fmt::Debug> crate::fmt::Debug for RangeFrom<Idx> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { self.start.fmt(f)?; f.write_str("..") }
}
impl<Idx: crate::fmt::Debug> crate::fmt::Debug for RangeTo<Idx> {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("..")?; self.end.fmt(f) }
}
impl crate::fmt::Debug for RangeFull {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("..") }
}

pub enum Bound<T> { Included(T), Excluded(T), Unbounded }

pub trait RangeBounds<T> {
    fn __bounds(&self, len: usize) -> (usize, usize);
}
impl RangeBounds<usize> for Range<usize> { fn __bounds(&self, _len: usize) -> (usize, usize) { (self.start, self.end) } }
impl RangeBounds<usize> for RangeInclusive<usize> { fn __bounds(&self, _len: usize) -> (usize, usize) { (self.start, self.end + 1) } }
impl RangeBounds<usize> for RangeFrom<usize> { fn __bounds(&self, len: usize) -> (usize, usize) { (self.start, len) } }
impl RangeBounds<usize> for RangeTo<usize> { fn __bounds(&self, _len: usize) -> (usize, usize) { (0, self.end) } }
impl RangeBounds<usize> for RangeToInclusive<usize> { fn __bounds(&self, _len: usize) -> (usize, usize) { (0, self.end + 1) } }
impl RangeBounds<usize> for RangeFull { fn __bounds(&self, len: usize) -> (usize, usize) { (0, len) } }

pub enum ControlFlow<B, C = ()> { Continue(C), Break(B) }
