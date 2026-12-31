// str: UTF-8 text slices, their methods, iterators and patterns.
use crate::intrinsics;
use crate::ops::{Index, IndexMut, Range, RangeFrom, RangeFull, RangeInclusive, RangeTo, RangeToInclusive};
use crate::option::Option::{self, None, Some};
use crate::result::Result::{self, Err, Ok};
use crate::string::String;
use crate::vec::Vec;

pub fn __str_eq(a: &str, b: &str) -> bool {
    let n = a.len();
    n == b.len() && unsafe { crate::sys::memcmp(a.as_ptr(), b.as_ptr(), n) == 0 }
}

pub unsafe fn from_utf8_unchecked(v: &[u8]) -> &str { intrinsics::make_str(v.as_ptr(), v.len()) }
pub unsafe fn from_utf8_unchecked_mut(v: &mut [u8]) -> &mut str {
    &mut *(intrinsics::make_str(v.as_ptr(), v.len()) as *const str as *mut str)
}
pub fn from_utf8(v: &[u8]) -> Result<&str, Utf8Error> {
    match utf8_check(v) { None => Ok(unsafe { from_utf8_unchecked(v) }), Some(e) => Err(e) }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Utf8Error { valid_up_to: usize, error_len: Option<u8> }
impl Utf8Error {
    pub fn valid_up_to(&self) -> usize { self.valid_up_to }
    pub fn error_len(&self) -> Option<usize> { match self.error_len { Some(n) => Some(n as usize), None => None } }
}
impl crate::fmt::Display for Utf8Error {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        match self.error_len {
            Some(n) => write!(f, "invalid utf-8 sequence of {} bytes from index {}", n, self.valid_up_to),
            None => write!(f, "incomplete utf-8 byte sequence from index {}", self.valid_up_to),
        }
    }
}

fn utf8_check(v: &[u8]) -> Option<Utf8Error> {
    let mut i = 0;
    let n = v.len();
    while i < n {
        let b = v[i];
        let (len, min) = if b < 0x80 { (1, 0) } else if b & 0xE0 == 0xC0 { (2, 0x80) }
            else if b & 0xF0 == 0xE0 { (3, 0x800) } else if b & 0xF8 == 0xF0 { (4, 0x10000) } else { (0, 0) };
        if len == 0 { return Some(Utf8Error { valid_up_to: i, error_len: Some(1) }); }
        if i + len > n {
            let mut k = 1;
            while i + k < n { if v[i + k] & 0xC0 != 0x80 { return Some(Utf8Error { valid_up_to: i, error_len: Some(k as u8) }); } k += 1; }
            return Some(Utf8Error { valid_up_to: i, error_len: None });
        }
        let mut c: u32 = if len == 1 { b as u32 } else { (b as u32) & (0x7F >> len) };
        let mut k = 1;
        while k < len {
            let x = v[i + k];
            if x & 0xC0 != 0x80 { return Some(Utf8Error { valid_up_to: i, error_len: Some(k as u8) }); }
            c = (c << 6) | (x as u32 & 0x3F);
            k += 1;
        }
        if c < min || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) { return Some(Utf8Error { valid_up_to: i, error_len: Some(1) }); }
        i += len;
    }
    None
}

// decode the char starting at byte i; returns (char, byte length)
pub fn __decode(s: &[u8], i: usize) -> (char, usize) {
    let b = s[i];
    if b < 0x80 { return (b as char, 1); }
    let len = if b & 0xE0 == 0xC0 { 2 } else if b & 0xF0 == 0xE0 { 3 } else { 4 };
    let mut c: u32 = (b as u32) & (0x7F >> len);
    let mut k = 1;
    while k < len { c = (c << 6) | (s[i + k] as u32 & 0x3F); k += 1; }
    (unsafe { intrinsics::transmute::<u32, char>(c) }, len)
}
// the char ending at byte j (exclusive)
fn decode_back(s: &[u8], j: usize) -> (char, usize) {
    let mut i = j - 1;
    while i > 0 && s[i] & 0xC0 == 0x80 { i -= 1; }
    let (c, _) = __decode(s, i);
    (c, j - i)
}

fn slice_error(s: &str, a: usize, b: usize) -> ! {
    let msg = if a > s.len() || b > s.len() {
        let oob = if a > s.len() { a } else { b };
        format!("byte index {} is out of bounds of `{}`", oob, s)
    } else if a > b {
        format!("begin <= end ({} <= {}) when slicing `{}`", a, b, s)
    } else {
        let bad = if !s.is_char_boundary(a) { a } else { b };
        format!("byte index {} is not a char boundary; it is inside {:?} of `{}`", bad, s.__char_at_or_before(bad), s)
    };
    crate::panicking::panic_str(&msg)
}

impl str {
    pub fn len(&self) -> usize { intrinsics::fat_len(self) }
    pub fn is_empty(&self) -> bool { self.len() == 0 }
    pub fn as_ptr(&self) -> *const u8 { intrinsics::fat_ptr(self) }
    pub fn as_bytes(&self) -> &[u8] { intrinsics::make_slice(self.as_ptr(), self.len()) }
    pub unsafe fn as_bytes_mut(&mut self) -> &mut [u8] { intrinsics::make_slice_mut(self.as_ptr() as *mut u8, self.len()) }
    pub fn is_char_boundary(&self, i: usize) -> bool {
        if i == 0 || i == self.len() { return true; }
        if i > self.len() { return false; }
        (self.as_bytes()[i] & 0xC0) != 0x80
    }
    fn __char_at_or_before(&self, i: usize) -> char {
        let b = self.as_bytes();
        let mut k = i;
        while k > 0 && b[k] & 0xC0 == 0x80 { k -= 1; }
        __decode(b, k).0
    }
    unsafe fn __sub(&self, a: usize, b: usize) -> &str { intrinsics::make_str(self.as_ptr().add(a), b - a) }
    pub fn get<R: crate::ops::RangeBounds<usize>>(&self, r: R) -> Option<&str> {
        let (a, b) = r.__bounds(self.len());
        if a <= b && b <= self.len() && self.is_char_boundary(a) && self.is_char_boundary(b) { Some(unsafe { self.__sub(a, b) }) } else { None }
    }
    pub fn chars(&self) -> Chars { Chars { s: self.as_bytes(), i: 0, j: self.len() } }
    pub fn char_indices(&self) -> CharIndices { CharIndices { s: self.as_bytes(), i: 0, j: self.len() } }
    pub fn bytes(&self) -> crate::iter::Copied<crate::slice::Iter<u8>> { self.as_bytes().iter().copied() }
    pub fn lines(&self) -> Lines { Lines { s: self, done: false } }
    pub fn split_whitespace(&self) -> SplitWhitespace { SplitWhitespace { s: self } }
    pub fn split_ascii_whitespace(&self) -> SplitWhitespace { SplitWhitespace { s: self } }
    pub fn split<P: Pattern>(&self, pat: P) -> Split<P> { Split { s: self, pat: pat, done: false, allow_trailing_empty: true, n: 0 } }
    pub fn split_terminator<P: Pattern>(&self, pat: P) -> Split<P> { Split { s: self, pat: pat, done: false, allow_trailing_empty: false, n: 0 } }
    pub fn splitn<P: Pattern>(&self, n: usize, pat: P) -> Split<P> {
        Split { s: self, pat: pat, done: n == 0, allow_trailing_empty: true, n: if n == 0 { 0 } else { n } }
    }
    pub fn rsplit<P: Pattern>(&self, pat: P) -> crate::vec::IntoIter<&str> {
        let mut v: Vec<&str> = self.split(pat).collect();
        v.reverse();
        v.into_iter()
    }
    pub fn rsplitn<P: Pattern>(&self, n: usize, pat: P) -> crate::vec::IntoIter<&str> {
        let mut out: Vec<&str> = Vec::new();
        let mut rest = self;
        while out.len() + 1 < n {
            match rest.__rfind_pat(&pat) {
                Some((a, b)) => { out.push(unsafe { rest.__sub(b, rest.len()) }); rest = unsafe { rest.__sub(0, a) }; }
                None => break,
            }
        }
        if n > 0 { out.push(rest); }
        out.into_iter()
    }
    pub fn split_inclusive<P: Pattern>(&self, pat: P) -> crate::vec::IntoIter<&str> {
        let mut out: Vec<&str> = Vec::new();
        let mut start = 0;
        let mut from = 0;
        while let Some((a, b)) = pat.__find_in(self, from) {
            out.push(unsafe { self.__sub(start, b) });
            start = b;
            from = if b > a { b } else { b + 1 };
            if from > self.len() { break; }
        }
        if start < self.len() { out.push(unsafe { self.__sub(start, self.len()) }); }
        out.into_iter()
    }
    pub fn split_once<P: Pattern>(&self, pat: P) -> Option<(&str, &str)> {
        let (a, b) = pat.__find_in(self, 0)?;
        unsafe { Some((self.__sub(0, a), self.__sub(b, self.len()))) }
    }
    pub fn rsplit_once<P: Pattern>(&self, pat: P) -> Option<(&str, &str)> {
        let (a, b) = self.__rfind_pat(&pat)?;
        unsafe { Some((self.__sub(0, a), self.__sub(b, self.len()))) }
    }
    fn __rfind_pat<P: Pattern>(&self, pat: &P) -> Option<(usize, usize)> {
        let mut last = None;
        let mut from = 0;
        while let Some((a, b)) = pat.__find_in(self, from) {
            last = Some((a, b));
            from = if b > a { a + 1 } else { b + 1 };
            while from < self.len() && !self.is_char_boundary(from) { from += 1; }
            if from > self.len() { break; }
        }
        last
    }
    pub fn split_at(&self, mid: usize) -> (&str, &str) {
        if !self.is_char_boundary(mid) { slice_error(self, 0, mid); }
        unsafe { (self.__sub(0, mid), self.__sub(mid, self.len())) }
    }
    pub fn contains<P: Pattern>(&self, pat: P) -> bool { pat.__find_in(self, 0).is_some() }
    pub fn starts_with<P: Pattern>(&self, pat: P) -> bool { pat.__prefix_len(self).is_some() }
    pub fn ends_with<P: Pattern>(&self, pat: P) -> bool { pat.__suffix_len(self).is_some() }
    pub fn find<P: Pattern>(&self, pat: P) -> Option<usize> { match pat.__find_in(self, 0) { Some((a, _)) => Some(a), None => None } }
    pub fn rfind<P: Pattern>(&self, pat: P) -> Option<usize> { match self.__rfind_pat(&pat) { Some((a, _)) => Some(a), None => None } }
    pub fn matches<P: Pattern>(&self, pat: P) -> crate::vec::IntoIter<&str> {
        let mut out: Vec<&str> = Vec::new();
        let mut from = 0;
        while let Some((a, b)) = pat.__find_in(self, from) {
            out.push(unsafe { self.__sub(a, b) });
            from = if b > a { b } else { b + 1 };
            if from > self.len() { break; }
        }
        out.into_iter()
    }
    pub fn match_indices<P: Pattern>(&self, pat: P) -> crate::vec::IntoIter<(usize, &str)> {
        let mut out: Vec<(usize, &str)> = Vec::new();
        let mut from = 0;
        while let Some((a, b)) = pat.__find_in(self, from) {
            out.push((a, unsafe { self.__sub(a, b) }));
            from = if b > a { b } else { b + 1 };
            if from > self.len() { break; }
        }
        out.into_iter()
    }
    pub fn trim(&self) -> &str { self.trim_start().trim_end() }
    pub fn trim_start(&self) -> &str {
        let mut i = 0;
        let b = self.as_bytes();
        while i < self.len() {
            let (c, n) = __decode(b, i);
            if !c.is_whitespace() { break; }
            i += n;
        }
        unsafe { self.__sub(i, self.len()) }
    }
    pub fn trim_end(&self) -> &str {
        let mut j = self.len();
        let b = self.as_bytes();
        while j > 0 {
            let (c, n) = decode_back(b, j);
            if !c.is_whitespace() { break; }
            j -= n;
        }
        unsafe { self.__sub(0, j) }
    }
    pub fn trim_left(&self) -> &str { self.trim_start() }
    pub fn trim_right(&self) -> &str { self.trim_end() }
    pub fn trim_matches<P: Pattern>(&self, pat: P) -> &str {
        let mut s = self;
        while let Some(n) = pat.__prefix_len(s) { if n == 0 { break; } s = unsafe { s.__sub(n, s.len()) }; }
        while let Some(n) = pat.__suffix_len(s) { if n == 0 { break; } s = unsafe { s.__sub(0, s.len() - n) }; }
        s
    }
    pub fn trim_start_matches<P: Pattern>(&self, pat: P) -> &str {
        let mut s = self;
        while let Some(n) = pat.__prefix_len(s) { if n == 0 { break; } s = unsafe { s.__sub(n, s.len()) }; }
        s
    }
    pub fn trim_end_matches<P: Pattern>(&self, pat: P) -> &str {
        let mut s = self;
        while let Some(n) = pat.__suffix_len(s) { if n == 0 { break; } s = unsafe { s.__sub(0, s.len() - n) }; }
        s
    }
    pub fn strip_prefix<P: Pattern>(&self, pat: P) -> Option<&str> {
        let n = pat.__prefix_len(self)?;
        Some(unsafe { self.__sub(n, self.len()) })
    }
    pub fn strip_suffix<P: Pattern>(&self, pat: P) -> Option<&str> {
        let n = pat.__suffix_len(self)?;
        Some(unsafe { self.__sub(0, self.len() - n) })
    }
    pub fn replace<P: Pattern>(&self, from: P, to: &str) -> String {
        let mut out = String::new();
        let mut last = 0;
        let mut pos = 0;
        while let Some((a, b)) = from.__find_in(self, pos) {
            out.push_str(unsafe { self.__sub(last, a) });
            out.push_str(to);
            last = b;
            if b == a {
                if b >= self.len() { break; }
                let (_, n) = __decode(self.as_bytes(), b);
                out.push_str(unsafe { self.__sub(b, b + n) });
                last = b + n;
                pos = b + n;
            } else { pos = b; }
        }
        out.push_str(unsafe { self.__sub(last, self.len()) });
        out
    }
    pub fn replacen<P: Pattern>(&self, from: P, to: &str, count: usize) -> String {
        let mut out = String::new();
        let mut last = 0;
        let mut k = 0;
        while k < count {
            match from.__find_in(self, last) {
                Some((a, b)) => { out.push_str(unsafe { self.__sub(last, a) }); out.push_str(to); last = b; }
                None => break,
            }
            k += 1;
        }
        out.push_str(unsafe { self.__sub(last, self.len()) });
        out
    }
    pub fn to_string(&self) -> String { String::from(self) }
    pub fn to_owned(&self) -> String { String::from(self) }
    pub fn to_uppercase(&self) -> String {
        let mut s = String::with_capacity(self.len());
        for c in self.chars() { for u in c.to_uppercase() { s.push(u); } }
        s
    }
    pub fn to_lowercase(&self) -> String {
        let mut s = String::with_capacity(self.len());
        for c in self.chars() { for u in c.to_lowercase() { s.push(u); } }
        s
    }
    pub fn to_ascii_uppercase(&self) -> String {
        let mut s = String::with_capacity(self.len());
        for c in self.chars() { s.push(c.to_ascii_uppercase()); }
        s
    }
    pub fn to_ascii_lowercase(&self) -> String {
        let mut s = String::with_capacity(self.len());
        for c in self.chars() { s.push(c.to_ascii_lowercase()); }
        s
    }
    pub fn make_ascii_uppercase(&mut self) { unsafe { self.as_bytes_mut().make_ascii_uppercase() } }
    pub fn make_ascii_lowercase(&mut self) { unsafe { self.as_bytes_mut().make_ascii_lowercase() } }
    pub fn eq_ignore_ascii_case(&self, other: &str) -> bool { self.as_bytes().eq_ignore_ascii_case(other.as_bytes()) }
    pub fn is_ascii(&self) -> bool { self.as_bytes().is_ascii() }
    pub fn repeat(&self, n: usize) -> String {
        let mut s = String::with_capacity(self.len() * n);
        let mut k = 0;
        while k < n { s.push_str(self); k += 1; }
        s
    }
    pub fn parse<F: FromStr>(&self) -> Result<F, F::Err> { F::from_str(self) }
    pub fn into_string(self: Box<str>) -> String { String::from(&*self) }
    pub fn escape_debug(&self) -> String { let s = format!("{:?}", self); String::from(&s[1..s.len() - 1]) }
    pub fn escape_default(&self) -> String {
        let mut out = String::new();
        for c in self.chars() { for e in c.escape_default() { out.push(e); } }
        out
    }
    pub fn encode_utf16(&self) -> crate::vec::IntoIter<u16> {
        let mut v: Vec<u16> = Vec::new();
        for c in self.chars() {
            let mut buf = [0u16; 2];
            let n = c.encode_utf16(&mut buf).len();
            v.push(buf[0]);
            if n == 2 { v.push(buf[1]); }
        }
        v.into_iter()
    }
}

pub trait FromStr: Sized {
    type Err;
    fn from_str(s: &str) -> Result<Self, Self::Err>;
}

// ---------- patterns ----------
// __find_in(s, from): the first match at or after byte `from`, as (start, end)

pub trait Pattern {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)>;
    fn __prefix_len(&self, s: &str) -> Option<usize>;
    fn __suffix_len(&self, s: &str) -> Option<usize>;
}
fn find_bytes(h: &[u8], n: &[u8], from: usize) -> Option<usize> {
    if n.len() == 0 { return if from <= h.len() { Some(from) } else { None }; }
    if n.len() > h.len() { return None; }
    let mut i = from;
    let last = h.len() - n.len();
    let first = n[0];
    while i <= last {
        if h[i] == first {
            let mut k = 1;
            while k < n.len() && h[i + k] == n[k] { k += 1; }
            if k == n.len() { return Some(i); }
        }
        i += 1;
    }
    None
}
impl<'b> Pattern for &'b str {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> {
        let i = find_bytes(s.as_bytes(), self.as_bytes(), from)?;
        Some((i, i + self.len()))
    }
    fn __prefix_len(&self, s: &str) -> Option<usize> { if s.as_bytes().starts_with(self.as_bytes()) { Some(self.len()) } else { None } }
    fn __suffix_len(&self, s: &str) -> Option<usize> { if s.as_bytes().ends_with(self.as_bytes()) { Some(self.len()) } else { None } }
}
impl<'b> Pattern for &'b String {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> { self.as_str().__find_in(s, from) }
    fn __prefix_len(&self, s: &str) -> Option<usize> { self.as_str().__prefix_len(s) }
    fn __suffix_len(&self, s: &str) -> Option<usize> { self.as_str().__suffix_len(s) }
}
impl<'b, 'c> Pattern for &'c &'b str {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> { (**self).__find_in(s, from) }
    fn __prefix_len(&self, s: &str) -> Option<usize> { (**self).__prefix_len(s) }
    fn __suffix_len(&self, s: &str) -> Option<usize> { (**self).__suffix_len(s) }
}
impl Pattern for char {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> {
        let mut buf = [0u8; 4];
        let n = self.encode_utf8(&mut buf).len();
        let i = find_bytes(s.as_bytes(), &buf[..n], from)?;
        Some((i, i + n))
    }
    fn __prefix_len(&self, s: &str) -> Option<usize> {
        if s.len() == 0 { return None; }
        let (c, n) = __decode(s.as_bytes(), 0);
        if c == *self { Some(n) } else { None }
    }
    fn __suffix_len(&self, s: &str) -> Option<usize> {
        if s.len() == 0 { return None; }
        let (c, n) = decode_back(s.as_bytes(), s.len());
        if c == *self { Some(n) } else { None }
    }
}
fn find_pred<F: Fn(char) -> bool>(s: &str, from: usize, f: F) -> Option<(usize, usize)> {
    let b = s.as_bytes();
    let mut i = from;
    while i < s.len() {
        let (c, n) = __decode(b, i);
        if f(c) { return Some((i, i + n)); }
        i += n;
    }
    None
}
fn prefix_pred<F: Fn(char) -> bool>(s: &str, f: F) -> Option<usize> {
    if s.len() == 0 { return None; }
    let (c, n) = __decode(s.as_bytes(), 0);
    if f(c) { Some(n) } else { None }
}
fn suffix_pred<F: Fn(char) -> bool>(s: &str, f: F) -> Option<usize> {
    if s.len() == 0 { return None; }
    let (c, n) = decode_back(s.as_bytes(), s.len());
    if f(c) { Some(n) } else { None }
}
impl<const N: usize> Pattern for [char; N] {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> { let cs: &[char] = self; find_pred(s, from, |c| cs.contains(&c)) }
    fn __prefix_len(&self, s: &str) -> Option<usize> { let cs: &[char] = self; prefix_pred(s, |c| cs.contains(&c)) }
    fn __suffix_len(&self, s: &str) -> Option<usize> { let cs: &[char] = self; suffix_pred(s, |c| cs.contains(&c)) }
}
impl<'b> Pattern for &'b [char] {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> { let cs: &[char] = *self; find_pred(s, from, |c| cs.contains(&c)) }
    fn __prefix_len(&self, s: &str) -> Option<usize> { let cs: &[char] = *self; prefix_pred(s, |c| cs.contains(&c)) }
    fn __suffix_len(&self, s: &str) -> Option<usize> { let cs: &[char] = *self; suffix_pred(s, |c| cs.contains(&c)) }
}
impl<F: Fn(char) -> bool> Pattern for F {
    fn __find_in(&self, s: &str, from: usize) -> Option<(usize, usize)> { find_pred(s, from, |c| self(c)) }
    fn __prefix_len(&self, s: &str) -> Option<usize> { prefix_pred(s, |c| self(c)) }
    fn __suffix_len(&self, s: &str) -> Option<usize> { suffix_pred(s, |c| self(c)) }
}

// ---------- iterators ----------

#[derive(Clone)]
pub struct Chars<'a> { s: &'a [u8], i: usize, j: usize }
impl<'a> Iterator for Chars<'a> {
    type Item = char;
    fn next(&mut self) -> Option<char> {
        if self.i >= self.j { return None; }
        let (c, n) = __decode(self.s, self.i);
        self.i += n;
        Some(c)
    }
    fn count(self) -> usize {
        let mut n = 0;
        let mut i = self.i;
        while i < self.j { if self.s[i] & 0xC0 != 0x80 { n += 1; } i += 1; }
        n
    }
}
impl<'a> DoubleEndedIterator for Chars<'a> {
    fn next_back(&mut self) -> Option<char> {
        if self.i >= self.j { return None; }
        let (c, n) = decode_back(self.s, self.j);
        self.j -= n;
        Some(c)
    }
}
impl<'a> Chars<'a> {
    pub fn as_str(&self) -> &'a str { unsafe { intrinsics::make_str(self.s.as_ptr().add(self.i), self.j - self.i) } }
}

#[derive(Clone)]
pub struct CharIndices<'a> { s: &'a [u8], i: usize, j: usize }
impl<'a> Iterator for CharIndices<'a> {
    type Item = (usize, char);
    fn next(&mut self) -> Option<(usize, char)> {
        if self.i >= self.j { return None; }
        let (c, n) = __decode(self.s, self.i);
        let at = self.i;
        self.i += n;
        Some((at, c))
    }
}
impl<'a> DoubleEndedIterator for CharIndices<'a> {
    fn next_back(&mut self) -> Option<(usize, char)> {
        if self.i >= self.j { return None; }
        let (c, n) = decode_back(self.s, self.j);
        self.j -= n;
        Some((self.j, c))
    }
}

pub struct Lines<'a> { s: &'a str, done: bool }
impl<'a> Iterator for Lines<'a> {
    type Item = &'a str;
    fn next(&mut self) -> Option<&'a str> {
        if self.s.len() == 0 { return None; }
        let b = self.s.as_bytes();
        let mut i = 0;
        while i < b.len() && b[i] != b'\n' { i += 1; }
        let mut line = unsafe { self.s.__sub(0, i) };
        if line.len() > 0 && line.as_bytes()[line.len() - 1] == b'\r' { line = unsafe { line.__sub(0, line.len() - 1) }; }
        self.s = if i < b.len() { unsafe { self.s.__sub(i + 1, self.s.len()) } } else { unsafe { self.s.__sub(b.len(), b.len()) } };
        Some(line)
    }
}
impl<'a> DoubleEndedIterator for Lines<'a> {
    fn next_back(&mut self) -> Option<&'a str> {
        if self.s.len() == 0 { return None; }
        let b = self.s.as_bytes();
        let mut end = b.len();
        if b[end - 1] == b'\n' { end -= 1; }
        let mut i = end;
        while i > 0 && b[i - 1] != b'\n' { i -= 1; }
        let mut line = unsafe { self.s.__sub(i, end) };
        if line.len() > 0 && line.as_bytes()[line.len() - 1] == b'\r' { line = unsafe { line.__sub(0, line.len() - 1) }; }
        self.s = unsafe { self.s.__sub(0, i) };
        Some(line)
    }
}

pub struct SplitWhitespace<'a> { s: &'a str }
impl<'a> Iterator for SplitWhitespace<'a> {
    type Item = &'a str;
    fn next(&mut self) -> Option<&'a str> {
        let s = self.s.trim_start();
        if s.len() == 0 { self.s = s; return None; }
        let b = s.as_bytes();
        let mut i = 0;
        while i < s.len() {
            let (c, n) = __decode(b, i);
            if c.is_whitespace() { break; }
            i += n;
        }
        self.s = unsafe { s.__sub(i, s.len()) };
        Some(unsafe { s.__sub(0, i) })
    }
}
impl<'a> DoubleEndedIterator for SplitWhitespace<'a> {
    fn next_back(&mut self) -> Option<&'a str> {
        let s = self.s.trim_end();
        if s.len() == 0 { self.s = s; return None; }
        let b = s.as_bytes();
        let mut j = s.len();
        while j > 0 {
            let (c, n) = decode_back(b, j);
            if c.is_whitespace() { break; }
            j -= n;
        }
        self.s = unsafe { s.__sub(0, j) };
        Some(unsafe { s.__sub(j, s.len()) })
    }
}

pub struct Split<'a, P> { s: &'a str, pat: P, done: bool, allow_trailing_empty: bool, n: usize }
impl<'a, P: Pattern> Iterator for Split<'a, P> {
    type Item = &'a str;
    fn next(&mut self) -> Option<&'a str> {
        if self.done { return None; }
        if self.n == 1 { self.done = true; return Some(self.s); }
        if self.n > 1 { self.n -= 1; }
        // an empty pattern matches between chars: skip the match at 0 once
        let m = match self.pat.__find_in(self.s, 0) {
            Some((0, 0)) => {
                if self.s.len() == 0 { None } else {
                    let (_, n) = __decode(self.s.as_bytes(), 0);
                    match self.pat.__find_in(self.s, n) { Some((a, b)) => Some((a, b)), None => None }
                }
            }
            m => m,
        };
        match m {
            Some((a, b)) => {
                let r = unsafe { self.s.__sub(0, a) };
                self.s = unsafe { self.s.__sub(b, self.s.len()) };
                Some(r)
            }
            None => {
                self.done = true;
                if !self.allow_trailing_empty && self.s.len() == 0 { None } else { Some(self.s) }
            }
        }
    }
}
impl<'a, P: Pattern> DoubleEndedIterator for Split<'a, P> {
    fn next_back(&mut self) -> Option<&'a str> {
        if self.done { return None; }
        match self.s.__rfind_pat(&self.pat) {
            Some((a, b)) => {
                let r = unsafe { self.s.__sub(b, self.s.len()) };
                self.s = unsafe { self.s.__sub(0, a) };
                Some(r)
            }
            None => { self.done = true; Some(self.s) }
        }
    }
}

// ---------- indexing ----------

fn index_str<R: crate::ops::RangeBounds<usize>>(s: &str, r: R) -> &str {
    let (a, b) = r.__bounds(s.len());
    if a > b || b > s.len() || !s.is_char_boundary(a) || !s.is_char_boundary(b) { slice_error(s, a, b); }
    unsafe { s.__sub(a, b) }
}
fn index_str_mut<R: crate::ops::RangeBounds<usize>>(s: &mut str, r: R) -> &mut str {
    let (a, b) = r.__bounds(s.len());
    if a > b || b > s.len() || !s.is_char_boundary(a) || !s.is_char_boundary(b) { slice_error(s, a, b); }
    unsafe { &mut *(s.__sub(a, b) as *const str as *mut str) }
}
impl Index<Range<usize>> for str { type Output = str; fn index(&self, r: Range<usize>) -> &str { index_str(self, r) } }
impl Index<RangeInclusive<usize>> for str { type Output = str; fn index(&self, r: RangeInclusive<usize>) -> &str { index_str(self, r) } }
impl Index<RangeFrom<usize>> for str { type Output = str; fn index(&self, r: RangeFrom<usize>) -> &str { index_str(self, r) } }
impl Index<RangeTo<usize>> for str { type Output = str; fn index(&self, r: RangeTo<usize>) -> &str { index_str(self, r) } }
impl Index<RangeToInclusive<usize>> for str { type Output = str; fn index(&self, r: RangeToInclusive<usize>) -> &str { index_str(self, r) } }
impl Index<RangeFull> for str { type Output = str; fn index(&self, _r: RangeFull) -> &str { self } }
impl IndexMut<Range<usize>> for str { fn index_mut(&mut self, r: Range<usize>) -> &mut str { index_str_mut(self, r) } }
impl IndexMut<RangeFrom<usize>> for str { fn index_mut(&mut self, r: RangeFrom<usize>) -> &mut str { index_str_mut(self, r) } }
impl IndexMut<RangeTo<usize>> for str { fn index_mut(&mut self, r: RangeTo<usize>) -> &mut str { index_str_mut(self, r) } }
impl IndexMut<RangeFull> for str { fn index_mut(&mut self, _r: RangeFull) -> &mut str { self } }

impl AsRef<str> for str { fn as_ref(&self) -> &str { self } }
impl AsRef<[u8]> for str { fn as_ref(&self) -> &[u8] { self.as_bytes() } }
