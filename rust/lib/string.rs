// String: owned UTF-8 text.
use crate::fmt;
use crate::ops::{Add, AddAssign, Deref, DerefMut, Index, IndexMut, Range, RangeFrom, RangeFull, RangeInclusive, RangeTo, RangeToInclusive};
use crate::option::Option::{self, None, Some};
use crate::result::Result::{self, Err, Ok};
use crate::str::{FromStr, Utf8Error};
use crate::vec::Vec;

#[derive(PartialOrd, Ord)]
#[lang = "String"]
pub struct String { vec: Vec<u8> }

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FromUtf8Error { bytes: Vec<u8>, error: Utf8Error }
impl FromUtf8Error {
    pub fn utf8_error(&self) -> Utf8Error { self.error }
    pub fn into_bytes(self) -> Vec<u8> { self.bytes }
    pub fn as_bytes(&self) -> &[u8] { &self.bytes }
}
impl fmt::Display for FromUtf8Error { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Display::fmt(&self.error, f) } }

impl String {
    pub const fn new() -> String { String { vec: Vec::new() } }
    pub fn with_capacity(n: usize) -> String { String { vec: Vec::with_capacity(n) } }
    pub fn from_utf8(vec: Vec<u8>) -> Result<String, FromUtf8Error> {
        match crate::str::from_utf8(&vec) {
            Ok(_) => Ok(String { vec: vec }),
            Err(e) => Err(FromUtf8Error { bytes: vec, error: e }),
        }
    }
    pub fn from_utf8_lossy(v: &[u8]) -> String {
        let mut s = String::new();
        let mut rest = v;
        loop {
            match crate::str::from_utf8(rest) {
                Ok(t) => { s.push_str(t); return s; }
                Err(e) => {
                    let good = e.valid_up_to();
                    s.push_str(unsafe { crate::str::from_utf8_unchecked(&rest[..good]) });
                    s.push('\u{FFFD}');
                    let skip = match e.error_len() { Some(n) => n, None => rest.len() - good };
                    rest = &rest[good + skip..];
                }
            }
        }
    }
    pub unsafe fn from_utf8_unchecked(vec: Vec<u8>) -> String { String { vec: vec } }
    pub fn from_utf16(v: &[u16]) -> Result<String, FromUtf16Error> {
        let mut s = String::new();
        for c in crate::char::decode_utf16(v.iter().copied()) {
            match c { Ok(c) => s.push(c), Err(_) => return Err(FromUtf16Error(())) }
        }
        Ok(s)
    }
    pub fn as_str(&self) -> &str { unsafe { crate::str::from_utf8_unchecked(self.vec.as_slice()) } }
    pub fn as_mut_str(&mut self) -> &mut str { unsafe { crate::str::from_utf8_unchecked_mut(self.vec.as_mut_slice()) } }
    pub fn as_bytes(&self) -> &[u8] { self.vec.as_slice() }
    pub unsafe fn as_mut_vec(&mut self) -> &mut Vec<u8> { &mut self.vec }
    pub fn into_bytes(self) -> Vec<u8> { self.vec }
    pub fn into_boxed_str(self) -> Box<str> { Box::from(self.as_str()) }
    pub fn len(&self) -> usize { self.vec.len() }
    pub fn is_empty(&self) -> bool { self.vec.len() == 0 }
    pub fn capacity(&self) -> usize { self.vec.capacity() }
    pub fn reserve(&mut self, n: usize) { self.vec.reserve(n) }
    pub fn shrink_to_fit(&mut self) {}
    pub fn clear(&mut self) { self.vec.clear() }
    pub fn push_str(&mut self, s: &str) {
        let n = s.len();
        self.vec.reserve(n);
        unsafe {
            crate::ptr::copy_nonoverlapping(s.as_ptr(), self.vec.as_mut_ptr().add(self.vec.len()), n);
            self.vec.set_len(self.vec.len() + n);
        }
    }
    pub fn push(&mut self, c: char) {
        let mut buf = [0u8; 4];
        let n = c.encode_utf8(&mut buf).len();
        let mut i = 0;
        while i < n { self.vec.push(buf[i]); i += 1; }
    }
    pub fn pop(&mut self) -> Option<char> {
        let c = self.as_str().chars().next_back()?;
        let n = self.len() - c.len_utf8();
        self.vec.truncate(n);
        Some(c)
    }
    pub fn truncate(&mut self, n: usize) {
        if n <= self.len() {
            if !self.as_str().is_char_boundary(n) { crate::panicking::panic_str("assertion failed: self.is_char_boundary(new_len)"); }
            self.vec.truncate(n);
        }
    }
    pub fn insert(&mut self, idx: usize, c: char) {
        let mut buf = [0u8; 4];
        let s = c.encode_utf8(&mut buf);
        self.insert_str(idx, s);
    }
    pub fn insert_str(&mut self, idx: usize, s: &str) {
        if !self.as_str().is_char_boundary(idx) { crate::panicking::panic_str("assertion failed: self.is_char_boundary(idx)"); }
        let tail = self.vec.split_off(idx);
        self.push_str(s);
        self.vec.extend_from_slice(&tail);
    }
    pub fn remove(&mut self, idx: usize) -> char {
        let c = match self.as_str()[idx..].chars().next() { Some(c) => c, None => crate::panicking::panic_str("cannot remove a char from the end of a string") };
        let n = c.len_utf8();
        let mut i = 0;
        while i < n { self.vec.remove(idx); i += 1; }
        c
    }
    pub fn retain<F: FnMut(char) -> bool>(&mut self, f: F) {
        let mut f = f;
        let mut out = String::with_capacity(self.len());
        for c in self.as_str().chars() { if f(c) { out.push(c); } }
        *self = out;
    }
    pub fn split_off(&mut self, at: usize) -> String {
        if !self.as_str().is_char_boundary(at) { crate::panicking::panic_str("assertion failed: self.is_char_boundary(at)"); }
        String { vec: self.vec.split_off(at) }
    }
    pub fn drain<R: crate::ops::RangeBounds<usize>>(&mut self, range: R) -> crate::vec::IntoIter<char> {
        let (a, b) = range.__bounds(self.len());
        let removed: Vec<char> = self.as_str()[a..b].chars().collect();
        let tail = self.vec.split_off(b);
        self.vec.truncate(a);
        self.vec.extend_from_slice(&tail);
        removed.into_iter()
    }
    pub fn replace_range<R: crate::ops::RangeBounds<usize>>(&mut self, range: R, with: &str) {
        let (a, b) = range.__bounds(self.len());
        let tail = self.vec.split_off(b);
        self.vec.truncate(a);
        self.push_str(with);
        self.vec.extend_from_slice(&tail);
    }
    pub fn extend_from_within<R: crate::ops::RangeBounds<usize>>(&mut self, src: R) {
        let (a, b) = src.__bounds(self.len());
        let s = String::from(&self.as_str()[a..b]);
        self.push_str(&s);
    }
    pub fn leak<'a>(self) -> &'a mut str { let v = self.vec.leak(); unsafe { crate::str::from_utf8_unchecked_mut(v) } }
}

#[derive(Debug)]
pub struct FromUtf16Error(());
impl fmt::Display for FromUtf16Error { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.write_str("invalid utf-16: lone surrogate found") } }

impl Deref for String { type Target = str; fn deref(&self) -> &str { self.as_str() } }
impl DerefMut for String { fn deref_mut(&mut self) -> &mut str { self.as_mut_str() } }
impl Clone for String { fn clone(&self) -> String { String { vec: self.vec.clone() } } }
impl Default for String { fn default() -> String { String::new() } }
impl fmt::Display for String { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.pad(self.as_str()) } }
impl fmt::Debug for String { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { fmt::Debug::fmt(self.as_str(), f) } }
impl PartialEq for String { fn eq(&self, other: &String) -> bool { self.as_str() == other.as_str() } }
impl Eq for String {}
impl crate::hash::Hash for String { fn hash<H: crate::hash::Hasher>(&self, state: &mut H) { self.as_str().hash(state) } }
impl PartialEq<str> for String { fn eq(&self, other: &str) -> bool { self.as_str() == other } }
impl<'a> PartialEq<&'a str> for String { fn eq(&self, other: &&'a str) -> bool { self.as_str() == *other } }
impl PartialEq<String> for str { fn eq(&self, other: &String) -> bool { self == other.as_str() } }
impl<'a> PartialEq<String> for &'a str { fn eq(&self, other: &String) -> bool { *self == other.as_str() } }
impl<'a> From<&'a str> for String {
    fn from(s: &'a str) -> String { let mut r = String::with_capacity(s.len()); r.push_str(s); r }
}
impl<'a> From<&'a mut str> for String { fn from(s: &'a mut str) -> String { String::from(&*s) } }
impl<'a> From<&'a String> for String { fn from(s: &'a String) -> String { s.clone() } }
impl From<char> for String { fn from(c: char) -> String { let mut s = String::new(); s.push(c); s } }
impl From<Box<str>> for String { fn from(s: Box<str>) -> String { String::from(&*s) } }
impl From<String> for Vec<u8> { fn from(s: String) -> Vec<u8> { s.vec } }
impl<'a> From<crate::borrow::Cow<'a, str>> for String { fn from(s: crate::borrow::Cow<'a, str>) -> String { s.into_owned() } }
impl FromStr for String { type Err = crate::convert::Infallible; fn from_str(s: &str) -> Result<String, crate::convert::Infallible> { Ok(String::from(s)) } }
impl AsRef<str> for String { fn as_ref(&self) -> &str { self.as_str() } }
impl AsRef<[u8]> for String { fn as_ref(&self) -> &[u8] { self.as_bytes() } }
impl AsMut<str> for String { fn as_mut(&mut self) -> &mut str { self.as_mut_str() } }
impl crate::borrow::Borrow<str> for String { fn borrow(&self) -> &str { self.as_str() } }
impl<'a> Add<&'a str> for String { type Output = String; fn add(self, other: &str) -> String { let mut s = self; s.push_str(other); s } }
impl<'a> AddAssign<&'a str> for String { fn add_assign(&mut self, other: &str) { self.push_str(other); } }
impl fmt::Write for String {
    fn write_str(&mut self, s: &str) -> fmt::Result { self.push_str(s); Ok(()) }
    fn write_char(&mut self, c: char) -> fmt::Result { self.push(c); Ok(()) }
}

impl Index<Range<usize>> for String { type Output = str; fn index(&self, r: Range<usize>) -> &str { &self.as_str()[r] } }
impl Index<RangeInclusive<usize>> for String { type Output = str; fn index(&self, r: RangeInclusive<usize>) -> &str { &self.as_str()[r] } }
impl Index<RangeFrom<usize>> for String { type Output = str; fn index(&self, r: RangeFrom<usize>) -> &str { &self.as_str()[r] } }
impl Index<RangeTo<usize>> for String { type Output = str; fn index(&self, r: RangeTo<usize>) -> &str { &self.as_str()[r] } }
impl Index<RangeToInclusive<usize>> for String { type Output = str; fn index(&self, r: RangeToInclusive<usize>) -> &str { &self.as_str()[r] } }
impl Index<RangeFull> for String { type Output = str; fn index(&self, _r: RangeFull) -> &str { self.as_str() } }
impl IndexMut<Range<usize>> for String { fn index_mut(&mut self, r: Range<usize>) -> &mut str { &mut self.as_mut_str()[r] } }
impl IndexMut<RangeFull> for String { fn index_mut(&mut self, _r: RangeFull) -> &mut str { self.as_mut_str() } }

impl FromIterator<char> for String {
    fn from_iter<I: IntoIterator<Item = char>>(iter: I) -> String { let mut s = String::new(); s.extend(iter); s }
}
impl<'a> FromIterator<&'a char> for String {
    fn from_iter<I: IntoIterator<Item = &'a char>>(iter: I) -> String { let mut s = String::new(); for c in iter { s.push(*c); } s }
}
impl<'a> FromIterator<&'a str> for String {
    fn from_iter<I: IntoIterator<Item = &'a str>>(iter: I) -> String { let mut s = String::new(); for t in iter { s.push_str(t); } s }
}
impl FromIterator<String> for String {
    fn from_iter<I: IntoIterator<Item = String>>(iter: I) -> String { let mut s = String::new(); for t in iter { s.push_str(&t); } s }
}
impl<'a> FromIterator<&'a String> for String {
    fn from_iter<I: IntoIterator<Item = &'a String>>(iter: I) -> String { let mut s = String::new(); for t in iter { s.push_str(t); } s }
}
impl Extend<char> for String {
    fn extend<I: IntoIterator<Item = char>>(&mut self, iter: I) { for c in iter { self.push(c); } }
    fn extend_one(&mut self, c: char) { self.push(c); }
}
impl<'a> Extend<&'a char> for String {
    fn extend<I: IntoIterator<Item = &'a char>>(&mut self, iter: I) { for c in iter { self.push(*c); } }
}
impl<'a> Extend<&'a str> for String {
    fn extend<I: IntoIterator<Item = &'a str>>(&mut self, iter: I) { for s in iter { self.push_str(s); } }
}
impl Extend<String> for String {
    fn extend<I: IntoIterator<Item = String>>(&mut self, iter: I) { for s in iter { self.push_str(&s); } }
}

// joining [&str] / [String]
impl<S: crate::borrow::Borrow<str>> [S] {
    pub fn join(&self, sep: &str) -> String {
        let mut out = String::new();
        let mut i = 0;
        while i < self.len() {
            if i > 0 { out.push_str(sep); }
            out.push_str(self[i].borrow());
            i += 1;
        }
        out
    }
    pub fn concat(&self) -> String {
        let mut out = String::new();
        let mut i = 0;
        while i < self.len() { out.push_str(self[i].borrow()); i += 1; }
        out
    }
}

pub trait ToString { fn to_string(&self) -> String; }
impl<T: fmt::Display + ?Sized> ToString for T {
    fn to_string(&self) -> String {
        let mut s = String::new();
        let mut f = fmt::Formatter::__new(&mut s);
        fmt::Display::fmt(self, &mut f).expect("a Display implementation returned an error unexpectedly");
        s
    }
}
