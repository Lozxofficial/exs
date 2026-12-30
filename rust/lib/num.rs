// Integer and float methods. `impl __Int` applies to every integer type and
// `impl __Float` to f32 and f64; Self is the concrete type.
use crate::intrinsics;
use crate::option::Option::{self, None, Some};
use crate::result::Result::{self, Err, Ok};
use crate::sys;

impl __Int {
    pub const BITS: u32 = intrinsics::int_bits::<Self>();
    pub const MIN: Self = if intrinsics::is_signed::<Self>() { (1 as Self) << (intrinsics::int_bits::<Self>() - 1) } else { 0 };
    pub const MAX: Self = if intrinsics::is_signed::<Self>() { !((1 as Self) << (intrinsics::int_bits::<Self>() - 1)) } else { !(0 as Self) };

    fn __signed() -> bool { intrinsics::is_signed::<Self>() }
    fn __bits() -> u32 { intrinsics::int_bits::<Self>() }

    pub fn min_value() -> Self { Self::MIN }
    pub fn max_value() -> Self { Self::MAX }
    pub fn abs(self) -> Self { if Self::__signed() && self < (0 as Self) { (0 as Self) - self } else { self } }
    pub fn unsigned_abs(self) -> Self { self.abs() }
    pub fn abs_diff(self, other: Self) -> Self { if self > other { self - other } else { other - self } }
    pub fn signum(self) -> Self { if self > (0 as Self) { 1 as Self } else if self == (0 as Self) { 0 as Self } else { (0 as Self) - (1 as Self) } }
    pub fn is_positive(self) -> bool { self > (0 as Self) }
    pub fn is_negative(self) -> bool { self < (0 as Self) }
    pub fn pow(self, exp: u32) -> Self {
        let mut base = self;
        let mut e = exp;
        let mut acc = 1 as Self;
        while e > 0 {
            if e & 1 == 1 { acc = acc * base; }
            e >>= 1;
            if e > 0 { base = base * base; }
        }
        acc
    }
    pub fn isqrt(self) -> Self {
        if self < (2 as Self) { return self; }
        let mut x = (self as f64).sqrt() as Self;
        while x * x > self { x -= 1 as Self; }
        while (x + (1 as Self)) * (x + (1 as Self)) <= self { x += 1 as Self; }
        x
    }
    pub fn ilog2(self) -> u32 { Self::__bits() - 1 - self.leading_zeros() }
    pub fn ilog10(self) -> u32 { let mut n = 0; let mut v = self; while v >= (10 as Self) { v = v / (10 as Self); n += 1; } n }
    pub fn ilog(self, base: Self) -> u32 { let mut n = 0; let mut v = self; while v >= base { v = v / base; n += 1; } n }
    pub fn rem_euclid(self, rhs: Self) -> Self {
        let r = self % rhs;
        if r < (0 as Self) { if rhs < (0 as Self) { r - rhs } else { r + rhs } } else { r }
    }
    pub fn div_euclid(self, rhs: Self) -> Self {
        let q = self / rhs;
        if self % rhs < (0 as Self) { if rhs > (0 as Self) { q - (1 as Self) } else { q + (1 as Self) } } else { q }
    }
    pub fn div_ceil(self, rhs: Self) -> Self {
        let q = self / rhs;
        let r = self % rhs;
        if (r > (0 as Self) && rhs > (0 as Self)) || (r < (0 as Self) && rhs < (0 as Self)) { q + (1 as Self) } else { q }
    }
    pub fn is_power_of_two(self) -> bool { self > (0 as Self) && (self & (self - (1 as Self))) == (0 as Self) }
    pub fn next_power_of_two(self) -> Self { let mut p = 1 as Self; while p < self { p = p << 1; } p }
    pub fn count_ones(self) -> u32 {
        let mut n = 0;
        let mut i = 0;
        while i < Self::__bits() { if (self >> i) & (1 as Self) != (0 as Self) { n += 1; } i += 1; }
        n
    }
    pub fn count_zeros(self) -> u32 { Self::__bits() - self.count_ones() }
    pub fn leading_zeros(self) -> u32 {
        let mut n = 0;
        let mut i = Self::__bits();
        while i > 0 { i -= 1; if (self >> i) & (1 as Self) != (0 as Self) { break; } n += 1; }
        n
    }
    pub fn trailing_zeros(self) -> u32 {
        let mut n = 0;
        while n < Self::__bits() && (self >> n) & (1 as Self) == (0 as Self) { n += 1; }
        n
    }
    pub fn leading_ones(self) -> u32 { (!self).leading_zeros() }
    pub fn trailing_ones(self) -> u32 { (!self).trailing_zeros() }
    pub fn rotate_left(self, n: u32) -> Self {
        let b = Self::__bits();
        let n = n % b;
        if n == 0 { return self; }
        let mask = if b == 64 { !0u64 } else { (1u64 << b) - 1 };
        let u = (self as u64) & mask;
        (((u << n) | (u >> (b - n))) & mask) as Self
    }
    pub fn rotate_right(self, n: u32) -> Self { let b = Self::__bits(); self.rotate_left((b - n % b) % b) }
    pub fn swap_bytes(self) -> Self {
        let mut r = 0 as Self;
        let mut i = 0;
        let nb = Self::__bits() / 8;
        while i < nb { r = (r << 8) | ((self >> (i * 8)) & (0xff as Self)); i += 1; }
        r
    }
    pub fn reverse_bits(self) -> Self {
        let mut r = 0 as Self;
        let mut i = 0;
        while i < Self::__bits() { r = (r << 1) | ((self >> i) & (1 as Self)); i += 1; }
        r
    }
    pub fn to_be(self) -> Self { self.swap_bytes() }
    pub fn to_le(self) -> Self { self }
    pub fn from_be(x: Self) -> Self { x.swap_bytes() }
    pub fn from_le(x: Self) -> Self { x }

    // overflow-aware arithmetic: in 64 bits for narrower types, by sign
    // checks for 64-bit ones
    fn __from_wide(neg: bool, raw: u64) -> Option<Self> {
        if <Self as crate::convert::__IntConv>::__fits(neg, raw) { Some(raw as Self) } else { None }
    }
    pub fn checked_add(self, rhs: Self) -> Option<Self> {
        if Self::__bits() < 64 {
            if Self::__signed() { let v = self as i64 + rhs as i64; Self::__from_wide(v < 0, v as u64) }
            else { let v = self as u64 + rhs as u64; Self::__from_wide(false, v) }
        } else {
            let r = self + rhs;
            if Self::__signed() { if (rhs >= (0 as Self)) == (r >= self) { Some(r) } else { None } } else if r >= self { Some(r) } else { None }
        }
    }
    pub fn checked_sub(self, rhs: Self) -> Option<Self> {
        if Self::__bits() < 64 {
            if Self::__signed() { let v = self as i64 - rhs as i64; Self::__from_wide(v < 0, v as u64) }
            else { if rhs > self { None } else { Some(self - rhs) } }
        } else {
            let r = self - rhs;
            if Self::__signed() { if (rhs >= (0 as Self)) == (r <= self) { Some(r) } else { None } } else if rhs <= self { Some(r) } else { None }
        }
    }
    pub fn checked_mul(self, rhs: Self) -> Option<Self> {
        if Self::__bits() < 64 {
            if Self::__signed() { let v = self as i64 * rhs as i64; Self::__from_wide(v < 0, v as u64) }
            else { let v = self as u64 * rhs as u64; Self::__from_wide(false, v) }
        } else {
            if self == (0 as Self) || rhs == (0 as Self) { return Some(0 as Self); }
            if Self::__signed() && ((self == Self::MIN && rhs == (0 as Self) - (1 as Self)) || (rhs == Self::MIN && self == (0 as Self) - (1 as Self))) { return None; }
            let r = self * rhs;
            if r / rhs == self { Some(r) } else { None }
        }
    }
    pub fn checked_div(self, rhs: Self) -> Option<Self> {
        if rhs == (0 as Self) { return None; }
        if Self::__signed() && self == Self::MIN && rhs == (0 as Self) - (1 as Self) { return None; }
        Some(self / rhs)
    }
    pub fn checked_rem(self, rhs: Self) -> Option<Self> {
        if rhs == (0 as Self) { return None; }
        if Self::__signed() && self == Self::MIN && rhs == (0 as Self) - (1 as Self) { return None; }
        Some(self % rhs)
    }
    pub fn checked_neg(self) -> Option<Self> { (0 as Self).checked_sub(self) }
    pub fn checked_abs(self) -> Option<Self> { if self < (0 as Self) { self.checked_neg() } else { Some(self) } }
    pub fn checked_pow(self, exp: u32) -> Option<Self> {
        let mut acc = 1 as Self;
        let mut i = 0;
        while i < exp { acc = acc.checked_mul(self)?; i += 1; }
        Some(acc)
    }
    pub fn checked_shl(self, n: u32) -> Option<Self> { if n < Self::__bits() { Some(self << n) } else { None } }
    pub fn checked_shr(self, n: u32) -> Option<Self> { if n < Self::__bits() { Some(self >> n) } else { None } }
    pub fn checked_rem_euclid(self, rhs: Self) -> Option<Self> { if rhs == (0 as Self) { None } else { Some(self.rem_euclid(rhs)) } }
    pub fn checked_div_euclid(self, rhs: Self) -> Option<Self> { if rhs == (0 as Self) { None } else { Some(self.div_euclid(rhs)) } }
    pub fn checked_ilog2(self) -> Option<u32> { if self <= (0 as Self) { None } else { Some(self.ilog2()) } }
    pub fn checked_ilog10(self) -> Option<u32> { if self <= (0 as Self) { None } else { Some(self.ilog10()) } }
    pub fn checked_next_power_of_two(self) -> Option<Self> {
        let mut p = 1 as Self;
        while p < self { p = p.checked_mul(2 as Self)?; }
        Some(p)
    }
    pub fn saturating_add(self, rhs: Self) -> Self {
        match self.checked_add(rhs) { Some(v) => v, None => if Self::__signed() && rhs < (0 as Self) { Self::MIN } else { Self::MAX } }
    }
    pub fn saturating_sub(self, rhs: Self) -> Self {
        match self.checked_sub(rhs) { Some(v) => v, None => if Self::__signed() && rhs < (0 as Self) { Self::MAX } else { Self::MIN } }
    }
    pub fn saturating_mul(self, rhs: Self) -> Self {
        match self.checked_mul(rhs) { Some(v) => v, None => if (self < (0 as Self)) != (rhs < (0 as Self)) { Self::MIN } else { Self::MAX } }
    }
    pub fn saturating_pow(self, exp: u32) -> Self {
        match self.checked_pow(exp) { Some(v) => v, None => if self < (0 as Self) && exp % 2 == 1 { Self::MIN } else { Self::MAX } }
    }
    pub fn saturating_div(self, rhs: Self) -> Self { match self.checked_div(rhs) { Some(v) => v, None => Self::MAX } }
    pub fn wrapping_add(self, rhs: Self) -> Self { self + rhs }
    pub fn wrapping_sub(self, rhs: Self) -> Self { self - rhs }
    pub fn wrapping_mul(self, rhs: Self) -> Self { self * rhs }
    pub fn wrapping_div(self, rhs: Self) -> Self { if Self::__signed() && self == Self::MIN && rhs == (0 as Self) - (1 as Self) { self } else { self / rhs } }
    pub fn wrapping_rem(self, rhs: Self) -> Self { if Self::__signed() && self == Self::MIN && rhs == (0 as Self) - (1 as Self) { 0 as Self } else { self % rhs } }
    pub fn wrapping_neg(self) -> Self { (0 as Self).wrapping_sub(self) }
    pub fn wrapping_abs(self) -> Self { if self < (0 as Self) { self.wrapping_neg() } else { self } }
    pub fn wrapping_shl(self, n: u32) -> Self { self << (n % Self::__bits()) }
    pub fn wrapping_shr(self, n: u32) -> Self { self >> (n % Self::__bits()) }
    pub fn wrapping_pow(self, exp: u32) -> Self {
        let mut acc = 1 as Self;
        let mut i = 0;
        while i < exp { acc = acc.wrapping_mul(self); i += 1; }
        acc
    }
    pub fn overflowing_add(self, rhs: Self) -> (Self, bool) { (self.wrapping_add(rhs), self.checked_add(rhs).is_none()) }
    pub fn overflowing_sub(self, rhs: Self) -> (Self, bool) { (self.wrapping_sub(rhs), self.checked_sub(rhs).is_none()) }
    pub fn overflowing_mul(self, rhs: Self) -> (Self, bool) { (self.wrapping_mul(rhs), self.checked_mul(rhs).is_none()) }
    pub fn overflowing_neg(self) -> (Self, bool) { (self.wrapping_neg(), self.checked_neg().is_none() || (!Self::__signed() && self != (0 as Self))) }
        pub fn from_str_radix(s: &str, radix: u32) -> Result<Self, ParseIntError> { parse_int::<Self>(s, radix) }
    }

impl u8 {
    pub fn is_ascii(&self) -> bool { *self < 128 }
    pub fn is_ascii_alphabetic(&self) -> bool { (*self >= b'a' && *self <= b'z') || (*self >= b'A' && *self <= b'Z') }
    pub fn is_ascii_uppercase(&self) -> bool { *self >= b'A' && *self <= b'Z' }
    pub fn is_ascii_lowercase(&self) -> bool { *self >= b'a' && *self <= b'z' }
    pub fn is_ascii_digit(&self) -> bool { *self >= b'0' && *self <= b'9' }
    pub fn is_ascii_hexdigit(&self) -> bool { (*self as char).is_ascii_hexdigit() }
    pub fn is_ascii_alphanumeric(&self) -> bool { self.is_ascii_alphabetic() || self.is_ascii_digit() }
    pub fn is_ascii_whitespace(&self) -> bool { *self == b' ' || *self == b'\t' || *self == b'\n' || *self == 12 || *self == b'\r' }
    pub fn is_ascii_punctuation(&self) -> bool { (*self as char).is_ascii_punctuation() }
    pub fn is_ascii_graphic(&self) -> bool { *self >= 0x21 && *self <= 0x7E }
    pub fn is_ascii_control(&self) -> bool { *self < 0x20 || *self == 0x7F }
    pub fn to_ascii_uppercase(&self) -> u8 { if self.is_ascii_lowercase() { *self - 32 } else { *self } }
    pub fn to_ascii_lowercase(&self) -> u8 { if self.is_ascii_uppercase() { *self + 32 } else { *self } }
    pub fn make_ascii_uppercase(&mut self) { *self = self.to_ascii_uppercase(); }
    pub fn make_ascii_lowercase(&mut self) { *self = self.to_ascii_lowercase(); }
    pub fn eq_ignore_ascii_case(&self, other: &u8) -> bool { self.to_ascii_lowercase() == other.to_ascii_lowercase() }
}

// ---------- parsing ----------

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum IntErrorKind { Empty, InvalidDigit, PosOverflow, NegOverflow, Zero }
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseIntError { kind: IntErrorKind }
impl ParseIntError { pub fn kind(&self) -> &IntErrorKind { &self.kind } }
impl crate::fmt::Display for ParseIntError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.write_str(match self.kind {
            IntErrorKind::Empty => "cannot parse integer from empty string",
            IntErrorKind::InvalidDigit => "invalid digit found in string",
            IntErrorKind::PosOverflow => "number too large to fit in target type",
            IntErrorKind::NegOverflow => "number too small to fit in target type",
            IntErrorKind::Zero => "number would be zero for non-zero type",
        })
    }
}

fn parse_int<T: Copy>(s: &str, radix: u32) -> Result<T, ParseIntError> where T: crate::convert::__IntConv {
    let b = s.as_bytes();
    if b.len() == 0 { return Err(ParseIntError { kind: IntErrorKind::Empty }); }
    let signed = crate::intrinsics::is_signed::<T>();
    let mut i = 0;
    let mut neg = false;
    if b[0] == b'+' || (b[0] == b'-' && signed) {
        neg = b[0] == b'-';
        i = 1;
        if b.len() == 1 { return Err(ParseIntError { kind: IntErrorKind::InvalidDigit }); }
    }
    let mut v: u64 = 0;
    let mut big = false;
    while i < b.len() {
        let d = match (b[i] as char).to_digit(radix) { Some(d) => d as u64, None => return Err(ParseIntError { kind: IntErrorKind::InvalidDigit }) };
        if !big {
            match v.checked_mul(radix as u64) {
                Some(m) => match m.checked_add(d) { Some(x) => v = x, None => big = true },
                None => big = true,
            }
        }
        i += 1;
    }
    let ovf = ParseIntError { kind: if neg { IntErrorKind::NegOverflow } else { IntErrorKind::PosOverflow } };
    if big { return Err(ovf); }
    if neg {
        if v > 9223372036854775808 { return Err(ovf); }
        let raw = 0u64.wrapping_sub(v);
        if v != 0 && !T::__fits(true, raw) { return Err(ovf); }
        return Ok(T::__from_raw(raw));
    }
    if !T::__fits(false, v) { return Err(ovf); }
    Ok(T::__from_raw(v))
}

impl crate::str::FromStr for __Int {
    type Err = ParseIntError;
    fn from_str(s: &str) -> Result<Self, ParseIntError> { parse_int::<Self>(s, 10) }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseFloatError { empty: bool }
impl crate::fmt::Display for ParseFloatError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        f.write_str(if self.empty { "cannot parse float from empty string" } else { "invalid float literal" })
    }
}
impl crate::str::FromStr for __Float {
    type Err = ParseFloatError;
    fn from_str(s: &str) -> Result<Self, ParseFloatError> {
        if s.len() == 0 { return Err(ParseFloatError { empty: true }); }
        let mut ok: i32 = 0;
        let v = unsafe { sys::rt_parse_float(s.as_ptr(), s.len(), &mut ok as *mut i32) };
        if ok != 0 { Ok(v as Self) } else { Err(ParseFloatError { empty: false }) }
    }
}
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseBoolError(());
impl crate::fmt::Display for ParseBoolError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("provided string was not `true` or `false`") }
}
impl crate::str::FromStr for bool {
    type Err = ParseBoolError;
    fn from_str(s: &str) -> Result<bool, ParseBoolError> {
        if s == "true" { Ok(true) } else if s == "false" { Ok(false) } else { Err(ParseBoolError(())) }
    }
}

// ---------- floats ----------

impl __Float {
    pub const NAN: Self = 0.0 / 0.0;
    pub const INFINITY: Self = 1.0 / 0.0;
    pub const NEG_INFINITY: Self = -1.0 / 0.0;
    pub fn is_nan(self) -> bool { self != self }
    pub fn is_infinite(self) -> bool { self == Self::INFINITY || self == Self::NEG_INFINITY }
    pub fn is_finite(self) -> bool { !self.is_nan() && !self.is_infinite() }
    pub fn is_sign_negative(self) -> bool { (self as f64).to_bits() >> 63 == 1 }
    pub fn is_sign_positive(self) -> bool { !self.is_sign_negative() }
    pub fn is_normal(self) -> bool { self.is_finite() && self != (0.0 as Self) && (self as f64).abs() >= 2.2250738585072014e-308 }
    pub fn abs(self) -> Self { if self.is_sign_negative() { -self } else { self } }
    pub fn signum(self) -> Self { if self.is_nan() { self } else if self.is_sign_negative() { -1.0 } else { 1.0 } }
    pub fn copysign(self, sign: Self) -> Self { if sign.is_sign_negative() == self.is_sign_negative() { self } else { -self } }
    pub fn sqrt(self) -> Self { unsafe { sys::sqrt(self as f64) as Self } }
    pub fn cbrt(self) -> Self { unsafe { sys::cbrt(self as f64) as Self } }
    pub fn floor(self) -> Self { unsafe { sys::floor(self as f64) as Self } }
    pub fn ceil(self) -> Self { unsafe { sys::ceil(self as f64) as Self } }
    pub fn round(self) -> Self { unsafe { sys::round(self as f64) as Self } }
    pub fn round_ties_even(self) -> Self {
        let r = self.round();
        if (self - self.trunc()).abs() == (0.5 as Self) { (2.0 as Self) * (self / (2.0 as Self)).round() } else { r }
    }
    pub fn trunc(self) -> Self { unsafe { sys::trunc(self as f64) as Self } }
    pub fn fract(self) -> Self { self - self.trunc() }
    pub fn powi(self, n: i32) -> Self { unsafe { sys::pow(self as f64, n as f64) as Self } }
    pub fn powf(self, n: Self) -> Self { unsafe { sys::pow(self as f64, n as f64) as Self } }
    pub fn exp(self) -> Self { unsafe { sys::exp(self as f64) as Self } }
    pub fn exp2(self) -> Self { unsafe { sys::pow(2.0, self as f64) as Self } }
    pub fn exp_m1(self) -> Self { unsafe { sys::expm1(self as f64) as Self } }
    pub fn ln(self) -> Self { unsafe { sys::log(self as f64) as Self } }
    pub fn ln_1p(self) -> Self { unsafe { sys::log1p(self as f64) as Self } }
    pub fn log(self, base: Self) -> Self { self.ln() / base.ln() }
    pub fn log2(self) -> Self { unsafe { sys::log2(self as f64) as Self } }
    pub fn log10(self) -> Self { unsafe { sys::log10(self as f64) as Self } }
    pub fn sin(self) -> Self { unsafe { sys::sin(self as f64) as Self } }
    pub fn cos(self) -> Self { unsafe { sys::cos(self as f64) as Self } }
    pub fn tan(self) -> Self { unsafe { sys::tan(self as f64) as Self } }
    pub fn asin(self) -> Self { unsafe { sys::asin(self as f64) as Self } }
    pub fn acos(self) -> Self { unsafe { sys::acos(self as f64) as Self } }
    pub fn atan(self) -> Self { unsafe { sys::atan(self as f64) as Self } }
    pub fn atan2(self, other: Self) -> Self { unsafe { sys::atan2(self as f64, other as f64) as Self } }
    pub fn sin_cos(self) -> (Self, Self) { (self.sin(), self.cos()) }
    pub fn sinh(self) -> Self { unsafe { sys::sinh(self as f64) as Self } }
    pub fn cosh(self) -> Self { unsafe { sys::cosh(self as f64) as Self } }
    pub fn tanh(self) -> Self { unsafe { sys::tanh(self as f64) as Self } }
    pub fn asinh(self) -> Self { (self + (self * self + (1.0 as Self)).sqrt()).ln() }
    pub fn acosh(self) -> Self { (self + (self * self - (1.0 as Self)).sqrt()).ln() }
    pub fn atanh(self) -> Self { (0.5 as Self) * (((1.0 as Self) + self) / ((1.0 as Self) - self)).ln() }
    pub fn hypot(self, other: Self) -> Self { unsafe { sys::hypot(self as f64, other as f64) as Self } }
    pub fn mul_add(self, a: Self, b: Self) -> Self { self * a + b }
    pub fn recip(self) -> Self { (1.0 as Self) / self }
    pub fn to_degrees(self) -> Self { ((self as f64) * (180.0 / 3.141592653589793)) as Self }
    pub fn to_radians(self) -> Self { ((self as f64) * (3.141592653589793 / 180.0)) as Self }
    pub fn max(self, other: Self) -> Self { if self.is_nan() { other } else if other.is_nan() { self } else if self > other { self } else { other } }
    pub fn min(self, other: Self) -> Self { if self.is_nan() { other } else if other.is_nan() { self } else if self < other { self } else { other } }
    pub fn clamp(self, min: Self, max: Self) -> Self { if self < min { min } else if self > max { max } else { self } }
    pub fn rem_euclid(self, rhs: Self) -> Self { let r = self % rhs; if r < (0.0 as Self) { r + rhs.abs() } else { r } }
    pub fn div_euclid(self, rhs: Self) -> Self {
        let q = (self / rhs).trunc();
        if self % rhs < (0.0 as Self) { if rhs > (0.0 as Self) { q - (1.0 as Self) } else { q + (1.0 as Self) } } else { q }
    }
    pub fn total_cmp(&self, other: &Self) -> crate::cmp::Ordering {
        let mut a = (*self as f64).to_bits() as i64;
        let mut b = (*other as f64).to_bits() as i64;
        a ^= (((a >> 63) as u64) >> 1) as i64;
        b ^= (((b >> 63) as u64) >> 1) as i64;
        a.cmp(&b)
    }
}
impl f64 {
    pub const EPSILON: f64 = 2.220446049250313e-16;
    pub const MIN: f64 = -1.7976931348623157e308;
    pub const MAX: f64 = 1.7976931348623157e308;
    pub const MIN_POSITIVE: f64 = 2.2250738585072014e-308;
    pub const DIGITS: u32 = 15;
    pub const MANTISSA_DIGITS: u32 = 53;
    pub fn to_bits(self) -> u64 { intrinsics::f64_to_bits(self) }
    pub fn from_bits(v: u64) -> f64 { intrinsics::f64_from_bits(v) }
}
impl f32 {
    pub const EPSILON: f32 = 1.1920929e-7;
    pub const MIN: f32 = -3.40282347e38;
    pub const MAX: f32 = 3.40282347e38;
    pub const MIN_POSITIVE: f32 = 1.17549435e-38;
    pub const DIGITS: u32 = 6;
    pub const MANTISSA_DIGITS: u32 = 24;
    pub fn to_bits(self) -> u32 { intrinsics::f32_to_bits(self) }
    pub fn from_bits(v: u32) -> f32 { intrinsics::f32_from_bits(v) }
}

pub struct Wrapping<T>(pub T);
