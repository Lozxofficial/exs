// char methods. Classification beyond ASCII uses a few common Unicode
// ranges (Latin-1, Latin Extended, Greek, Cyrillic); case mapping covers
// those too.
use crate::option::Option::{self, None, Some};
use crate::result::Result::{self, Err, Ok};

pub const MAX: char = '\u{10FFFF}';
pub const REPLACEMENT_CHARACTER: char = '\u{FFFD}';

pub fn from_u32(i: u32) -> Option<char> {
    if i > 0x10FFFF || (i >= 0xD800 && i < 0xE000) { None } else { Some(unsafe { crate::mem::transmute::<u32, char>(i) }) }
}
pub unsafe fn from_u32_unchecked(i: u32) -> char { crate::mem::transmute::<u32, char>(i) }
pub fn from_digit(num: u32, radix: u32) -> Option<char> {
    if radix < 2 || radix > 36 { crate::panicking::panic_str("from_digit: radix is too high (maximum 36)"); }
    if num >= radix { return None; }
    if num < 10 { Some((b'0' + num as u8) as char) } else { Some((b'a' + (num - 10) as u8) as char) }
}

fn lower_of(c: u32) -> u32 {
    if c >= 0x41 && c <= 0x5A { return c + 32; }
    if c < 0x80 { return c; }
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) { return c + 32; }
    if c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F {
        // pairs: even upper / odd lower, except 0x139..0x148 and 0x179..0x17E which are odd upper
        if (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) { return if c % 2 == 1 { c + 1 } else { c }; }
        return if c % 2 == 0 { c + 1 } else { c };
    }
    if c >= 0x391 && c <= 0x3AB && c != 0x3A2 { return c + 32; }
    if c >= 0x410 && c <= 0x42F { return c + 32; }
    if c >= 0x400 && c <= 0x40F { return c + 80; }
    c
}
fn upper_of(c: u32) -> u32 {
    if c >= 0x61 && c <= 0x7A { return c - 32; }
    if c < 0x80 { return c; }
    if c == 0xB5 { return 0x39C; }
    if c == 0xFF { return 0x178; }
    if c >= 0xE0 && c <= 0xFE && c != 0xF7 { return c - 32; }
    if c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F {
        if (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) { return if c % 2 == 0 { c - 1 } else { c }; }
        return if c % 2 == 1 { c - 1 } else { c };
    }
    if c >= 0x3B1 && c <= 0x3CB && c != 0x3C2 { return c - 32; }
    if c == 0x3C2 { return 0x3A3; }
    if c >= 0x430 && c <= 0x44F { return c - 32; }
    if c >= 0x450 && c <= 0x45F { return c - 80; }
    c
}

impl char {
    pub const MAX: char = '\u{10FFFF}';
    pub const REPLACEMENT_CHARACTER: char = '\u{FFFD}';
    pub fn from_u32(i: u32) -> Option<char> { from_u32(i) }
    pub unsafe fn from_u32_unchecked(i: u32) -> char { crate::mem::transmute::<u32, char>(i) }
    pub fn from_digit(num: u32, radix: u32) -> Option<char> { from_digit(num, radix) }
    pub fn len_utf8(self) -> usize {
        let c = self as u32;
        if c < 0x80 { 1 } else if c < 0x800 { 2 } else if c < 0x10000 { 3 } else { 4 }
    }
    pub fn len_utf16(self) -> usize { if (self as u32) < 0x10000 { 1 } else { 2 } }
    pub fn encode_utf8(self, dst: &mut [u8]) -> &mut str {
        let c = self as u32;
        let n = self.len_utf8();
        if dst.len() < n { crate::panicking::panic_str("encode_utf8: buffer too small"); }
        if n == 1 { dst[0] = c as u8; }
        else if n == 2 { dst[0] = (0xC0 | (c >> 6)) as u8; dst[1] = (0x80 | (c & 0x3F)) as u8; }
        else if n == 3 { dst[0] = (0xE0 | (c >> 12)) as u8; dst[1] = (0x80 | ((c >> 6) & 0x3F)) as u8; dst[2] = (0x80 | (c & 0x3F)) as u8; }
        else {
            dst[0] = (0xF0 | (c >> 18)) as u8; dst[1] = (0x80 | ((c >> 12) & 0x3F)) as u8;
            dst[2] = (0x80 | ((c >> 6) & 0x3F)) as u8; dst[3] = (0x80 | (c & 0x3F)) as u8;
        }
        unsafe { crate::str::from_utf8_unchecked_mut(&mut dst[..n]) }
    }
    pub fn encode_utf16(self, dst: &mut [u16]) -> &mut [u16] {
        let c = self as u32;
        if c < 0x10000 { dst[0] = c as u16; &mut dst[..1] }
        else { let d = c - 0x10000; dst[0] = (0xD800 + (d >> 10)) as u16; dst[1] = (0xDC00 + (d & 0x3FF)) as u16; &mut dst[..2] }
    }
    pub fn is_digit(self, radix: u32) -> bool { self.to_digit(radix).is_some() }
    pub fn to_digit(self, radix: u32) -> Option<u32> {
        let c = self as u32;
        let d = if c >= 0x30 && c <= 0x39 { c - 0x30 }
            else if c >= 0x61 && c <= 0x7A { c - 0x61 + 10 }
            else if c >= 0x41 && c <= 0x5A { c - 0x41 + 10 }
            else { return None; };
        if d < radix { Some(d) } else { None }
    }
    pub fn is_ascii(&self) -> bool { (*self as u32) < 0x80 }
    pub fn is_ascii_alphabetic(&self) -> bool { let c = *self as u32; (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A) }
    pub fn is_ascii_uppercase(&self) -> bool { let c = *self as u32; c >= 0x41 && c <= 0x5A }
    pub fn is_ascii_lowercase(&self) -> bool { let c = *self as u32; c >= 0x61 && c <= 0x7A }
    pub fn is_ascii_digit(&self) -> bool { let c = *self as u32; c >= 0x30 && c <= 0x39 }
    pub fn is_ascii_hexdigit(&self) -> bool { self.is_digit(16) }
    pub fn is_ascii_alphanumeric(&self) -> bool { self.is_ascii_alphabetic() || self.is_ascii_digit() }
    pub fn is_ascii_whitespace(&self) -> bool { let c = *self as u32; c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0C || c == 0x0D }
    pub fn is_ascii_punctuation(&self) -> bool {
        let c = *self as u32;
        (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) || (c >= 0x7B && c <= 0x7E)
    }
    pub fn is_ascii_graphic(&self) -> bool { let c = *self as u32; c >= 0x21 && c <= 0x7E }
    pub fn is_ascii_control(&self) -> bool { let c = *self as u32; c < 0x20 || c == 0x7F }
    pub fn is_alphabetic(self) -> bool {
        let c = self as u32;
        if c < 0x80 { return self.is_ascii_alphabetic(); }
        c == 0xAA || c == 0xB5 || c == 0xBA || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2B0)
            || (c >= 0x370 && c < 0x530 && c != 0x37E && c != 0x387) || (c >= 0x5D0 && c < 0x600)
            || (c >= 0x620 && c < 0x64B) || (c >= 0x3040 && c < 0x3100) || (c >= 0x4E00 && c < 0xA000) || (c >= 0xAC00 && c < 0xD7A4)
    }
    pub fn is_lowercase(self) -> bool {
        let c = self as u32;
        if c < 0x80 { return self.is_ascii_lowercase(); }
        upper_of(c) != c || c == 0xDF
    }
    pub fn is_uppercase(self) -> bool {
        let c = self as u32;
        if c < 0x80 { return self.is_ascii_uppercase(); }
        lower_of(c) != c
    }
    pub fn is_whitespace(self) -> bool {
        let c = self as u32;
        (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A)
            || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000
    }
    pub fn is_numeric(self) -> bool {
        let c = self as u32;
        (c >= 0x30 && c <= 0x39) || c == 0xB2 || c == 0xB3 || c == 0xB9 || (c >= 0xBC && c <= 0xBE) || (c >= 0x660 && c <= 0x669)
    }
    pub fn is_alphanumeric(self) -> bool { self.is_alphabetic() || self.is_numeric() }
    pub fn is_control(self) -> bool { let c = self as u32; c < 0x20 || (c >= 0x7F && c < 0xA0) }
    pub fn to_ascii_uppercase(&self) -> char { if self.is_ascii_lowercase() { ((*self as u8) - 32) as char } else { *self } }
    pub fn to_ascii_lowercase(&self) -> char { if self.is_ascii_uppercase() { ((*self as u8) + 32) as char } else { *self } }
    pub fn make_ascii_uppercase(&mut self) { *self = self.to_ascii_uppercase(); }
    pub fn make_ascii_lowercase(&mut self) { *self = self.to_ascii_lowercase(); }
    pub fn eq_ignore_ascii_case(&self, other: &char) -> bool { self.to_ascii_lowercase() == other.to_ascii_lowercase() }
    pub fn to_uppercase(self) -> CaseIter {
        if self == '\u{DF}' { return CaseIter { c: ['S', 'S', '\0'], i: 0, n: 2 }; }
        CaseIter { c: [unsafe { crate::mem::transmute::<u32, char>(upper_of(self as u32)) }, '\0', '\0'], i: 0, n: 1 }
    }
    pub fn to_lowercase(self) -> CaseIter {
        CaseIter { c: [unsafe { crate::mem::transmute::<u32, char>(lower_of(self as u32)) }, '\0', '\0'], i: 0, n: 1 }
    }
    pub fn escape_default(self) -> crate::vec::IntoIter<char> {
        let mut v = crate::vec::Vec::new();
        match self {
            '\t' => { v.push('\\'); v.push('t'); }
            '\r' => { v.push('\\'); v.push('r'); }
            '\n' => { v.push('\\'); v.push('n'); }
            '\\' | '\'' | '"' => { v.push('\\'); v.push(self); }
            c if (c as u32) >= 0x20 && (c as u32) < 0x7F => v.push(c),
            c => { for x in format!("\\u{{{:x}}}", c as u32).chars() { v.push(x); } }
        }
        v.into_iter()
    }
    pub fn escape_unicode(self) -> crate::vec::IntoIter<char> {
        let v: crate::vec::Vec<char> = format!("\\u{{{:x}}}", self as u32).chars().collect();
        v.into_iter()
    }
    pub fn escape_debug(self) -> crate::vec::IntoIter<char> {
        let s = format!("{:?}", self);
        let v: crate::vec::Vec<char> = s[1..s.len() - 1].chars().collect();
        v.into_iter()
    }
}

#[derive(Clone)]
pub struct CaseIter { c: [char; 3], i: usize, n: usize }
pub type ToUppercase = CaseIter;
pub type ToLowercase = CaseIter;
impl Iterator for CaseIter {
    type Item = char;
    fn next(&mut self) -> Option<char> { if self.i < self.n { let c = self.c[self.i]; self.i += 1; Some(c) } else { None } }
}
impl DoubleEndedIterator for CaseIter {
    fn next_back(&mut self) -> Option<char> { if self.i < self.n { self.n -= 1; Some(self.c[self.n]) } else { None } }
}
impl crate::fmt::Display for CaseIter {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        let mut i = self.i;
        while i < self.n { f.write_char(self.c[i])?; i += 1; }
        Ok(())
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DecodeUtf16Error { code: u16 }
impl DecodeUtf16Error { pub fn unpaired_surrogate(&self) -> u16 { self.code } }
pub struct DecodeUtf16<I> { iter: I, buf: Option<u16> }
pub fn decode_utf16<I: IntoIterator<Item = u16>>(iter: I) -> DecodeUtf16<I::IntoIter> { DecodeUtf16 { iter: iter.into_iter(), buf: None } }
impl<I: Iterator<Item = u16>> Iterator for DecodeUtf16<I> {
    type Item = Result<char, DecodeUtf16Error>;
    fn next(&mut self) -> Option<Result<char, DecodeUtf16Error>> {
        let u = match self.buf.take() { Some(u) => u, None => self.iter.next()? };
        if u < 0xD800 || u >= 0xE000 { return Some(Ok(unsafe { crate::mem::transmute::<u32, char>(u as u32) })); }
        if u >= 0xDC00 { return Some(Err(DecodeUtf16Error { code: u })); }
        match self.iter.next() {
            Some(u2) if u2 >= 0xDC00 && u2 < 0xE000 => {
                let c = 0x10000 + (((u as u32) - 0xD800) << 10) + ((u2 as u32) - 0xDC00);
                Some(Ok(unsafe { crate::mem::transmute::<u32, char>(c) }))
            }
            Some(u2) => { self.buf = Some(u2); Some(Err(DecodeUtf16Error { code: u })) }
            None => Some(Err(DecodeUtf16Error { code: u })),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParseCharError(());
impl crate::fmt::Display for ParseCharError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("too many characters in string") }
}
impl crate::str::FromStr for char {
    type Err = ParseCharError;
    fn from_str(s: &str) -> Result<char, ParseCharError> {
        let mut it = s.chars();
        match (it.next(), it.next()) { (Some(c), None) => Ok(c), _ => Err(ParseCharError(())) }
    }
}
impl TryFrom<u32> for char {
    type Error = CharTryFromError;
    fn try_from(i: u32) -> Result<char, CharTryFromError> { match from_u32(i) { Some(c) => Ok(c), None => Err(CharTryFromError(())) } }
}
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct CharTryFromError(());
impl crate::fmt::Display for CharTryFromError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result { f.write_str("converted integer out of range for `char`") }
}
