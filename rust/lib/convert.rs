use crate::result::Result;
use crate::option::Option;

#[lang = "From"] pub trait From<T>: Sized { fn from(value: T) -> Self; }
pub trait Into<T>: Sized { fn into(self) -> T; }
impl<T, U: From<T>> Into<U> for T { fn into(self) -> U { U::from(self) } }
impl<T> From<T> for T { fn from(t: T) -> T { t } }

pub trait TryFrom<T>: Sized { type Error; fn try_from(value: T) -> Result<Self, Self::Error>; }
pub trait TryInto<T>: Sized { type Error; fn try_into(self) -> Result<T, Self::Error>; }
impl<T, U: TryFrom<T>> TryInto<U> for T {
    type Error = U::Error;
    fn try_into(self) -> Result<U, U::Error> { U::try_from(self) }
}

pub trait AsRef<T: ?Sized> { fn as_ref(&self) -> &T; }
pub trait AsMut<T: ?Sized> { fn as_mut(&mut self) -> &mut T; }

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Infallible {}

pub fn identity<T>(x: T) -> T { x }

// integer conversions that can't lose anything
impl From<u8> for u16 { fn from(v: u8) -> u16 { v as u16 } }
impl From<u8> for u32 { fn from(v: u8) -> u32 { v as u32 } }
impl From<u8> for u64 { fn from(v: u8) -> u64 { v as u64 } }
impl From<u8> for usize { fn from(v: u8) -> usize { v as usize } }
impl From<u8> for i16 { fn from(v: u8) -> i16 { v as i16 } }
impl From<u8> for i32 { fn from(v: u8) -> i32 { v as i32 } }
impl From<u8> for i64 { fn from(v: u8) -> i64 { v as i64 } }
impl From<u8> for isize { fn from(v: u8) -> isize { v as isize } }
impl From<u16> for u32 { fn from(v: u16) -> u32 { v as u32 } }
impl From<u16> for u64 { fn from(v: u16) -> u64 { v as u64 } }
impl From<u16> for usize { fn from(v: u16) -> usize { v as usize } }
impl From<u16> for i32 { fn from(v: u16) -> i32 { v as i32 } }
impl From<u16> for i64 { fn from(v: u16) -> i64 { v as i64 } }
impl From<u32> for u64 { fn from(v: u32) -> u64 { v as u64 } }
impl From<u32> for i64 { fn from(v: u32) -> i64 { v as i64 } }
impl From<i8> for i16 { fn from(v: i8) -> i16 { v as i16 } }
impl From<i8> for i32 { fn from(v: i8) -> i32 { v as i32 } }
impl From<i8> for i64 { fn from(v: i8) -> i64 { v as i64 } }
impl From<i8> for isize { fn from(v: i8) -> isize { v as isize } }
impl From<i16> for i32 { fn from(v: i16) -> i32 { v as i32 } }
impl From<i16> for i64 { fn from(v: i16) -> i64 { v as i64 } }
impl From<i16> for isize { fn from(v: i16) -> isize { v as isize } }
impl From<i32> for i64 { fn from(v: i32) -> i64 { v as i64 } }
impl From<bool> for i32 { fn from(v: bool) -> i32 { v as i32 } }
impl From<bool> for u8 { fn from(v: bool) -> u8 { v as u8 } }
impl From<bool> for u32 { fn from(v: bool) -> u32 { v as u32 } }
impl From<bool> for u64 { fn from(v: bool) -> u64 { v as u64 } }
impl From<bool> for usize { fn from(v: bool) -> usize { v as usize } }
impl From<bool> for i64 { fn from(v: bool) -> i64 { v as i64 } }
impl From<u8> for char { fn from(v: u8) -> char { v as char } }
impl From<char> for u32 { fn from(v: char) -> u32 { v as u32 } }
impl From<char> for u64 { fn from(v: char) -> u64 { v as u64 } }
impl From<f32> for f64 { fn from(v: f32) -> f64 { v as f64 } }
impl From<i8> for f64 { fn from(v: i8) -> f64 { v as f64 } }
impl From<i16> for f64 { fn from(v: i16) -> f64 { v as f64 } }
impl From<i32> for f64 { fn from(v: i32) -> f64 { v as f64 } }
impl From<u8> for f64 { fn from(v: u8) -> f64 { v as f64 } }
impl From<u16> for f64 { fn from(v: u16) -> f64 { v as f64 } }
impl From<u32> for f64 { fn from(v: u32) -> f64 { v as f64 } }
impl From<i8> for f32 { fn from(v: i8) -> f32 { v as f32 } }
impl From<i16> for f32 { fn from(v: i16) -> f32 { v as f32 } }
impl From<u8> for f32 { fn from(v: u8) -> f32 { v as f32 } }
impl From<u16> for f32 { fn from(v: u16) -> f32 { v as f32 } }

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TryFromIntError(());
impl crate::fmt::Display for TryFromIntError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("out of range integral type conversion attempted") }
}
// fallible integer conversions: every pair, checked by value. Values travel
// as 64 bits (sign-extended) plus a sign flag.
pub trait __IntConv: Copy {
    fn __raw(self) -> u64;
    fn __neg(self) -> bool;
    fn __from_raw(v: u64) -> Self;
    // does the value (neg, raw) fit in Self?
    fn __fits(neg: bool, raw: u64) -> bool;
}
impl __IntConv for __Int {
    fn __raw(self) -> u64 { self as u64 }
    fn __neg(self) -> bool { crate::intrinsics::is_signed::<Self>() && (self as i64) < 0 }
    fn __from_raw(v: u64) -> Self { v as Self }
    fn __fits(neg: bool, raw: u64) -> bool {
        let bits = crate::intrinsics::int_bits::<Self>();
        if crate::intrinsics::is_signed::<Self>() {
            if bits >= 64 { return if neg { true } else { raw <= 9223372036854775807 }; }
            let lim = 1i64 << (bits - 1);
            let v = raw as i64;
            if neg { v >= 0 - lim } else { raw < lim as u64 }
        } else {
            if neg { return false; }
            if bits >= 64 { return true; }
            raw < (1u64 << bits)
        }
    }
}
impl<T: __IntConv> TryFrom<T> for __Int {
    type Error = TryFromIntError;
    fn try_from(v: T) -> Result<Self, TryFromIntError> {
        if <Self as __IntConv>::__fits(v.__neg(), v.__raw()) { Result::Ok(<Self as __IntConv>::__from_raw(v.__raw())) } else { Result::Err(TryFromIntError(())) }
    }
}
