// Formatting. format!/println!/write! are expanded by the compiler into
// calls of the __fmt_* helpers below, one per {} argument, which set up a
// Formatter for the spec ({:>8.3} etc.) and call the trait method.
use crate::option::Option::{self, None, Some};
use crate::result::Result::{Err, Ok};
use crate::string::String;
use crate::vec::Vec;

pub type Result = crate::result::Result<(), Error>;

#[derive(Clone, Copy, Debug, Default, Eq, Hash, Ord, PartialEq, PartialOrd)]
pub struct Error;
impl Display for Error { fn fmt(&self, f: &mut Formatter) -> Result { f.pad("an error occurred when formatting an argument") } }

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Alignment { Left, Right, Center }

const F_PLUS: u32 = 1;
const F_ALT: u32 = 2;
const F_ZERO: u32 = 4;
const F_MINUS: u32 = 8;
const F_WIDTH: u32 = 16;
const F_PREC: u32 = 32;

pub struct Formatter<'a> {
    buf: *mut String,
    fill: char,
    align: u8,
    flags: u32,
    width: usize,
    prec: usize,
    _p: crate::marker::PhantomData<&'a u8>,
}

pub trait Display { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait Debug { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait LowerHex { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait UpperHex { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait Binary { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait Octal { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait LowerExp { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait UpperExp { fn fmt(&self, f: &mut Formatter) -> Result; }
pub trait Pointer { fn fmt(&self, f: &mut Formatter) -> Result; }

pub trait Write {
    fn write_str(&mut self, s: &str) -> Result;
    fn write_char(&mut self, c: char) -> Result {
        let mut b = [0u8; 4];
        self.write_str(c.encode_utf8(&mut b))
    }
    // write!(w, ...) on anything that implements fmt::Write
    fn write_fmt_string(&mut self, s: &String) -> Result { self.write_str(s.as_str()) }
}

// ---------- what the compiler calls ----------

pub fn __new_string() -> String { String::new() }
pub fn __push_lit(buf: &mut String, s: &str) { buf.push_str(s); }
pub fn __print(s: &String, newline: bool, stderr: bool) {
    let fd = if stderr { 2 } else { 1 };
    unsafe {
        crate::sys::rt_write(fd, s.as_ptr(), s.len());
        if newline { crate::sys::rt_write(fd, "\n".as_ptr(), 1); }
    }
}
fn spec<'a>(buf: &'a mut String, fill: char, align: u8, flags: u32, width: usize, prec: usize) -> Formatter<'a> {
    Formatter { buf: buf as *mut String, fill: fill, align: align, flags: flags, width: width, prec: prec, _p: crate::marker::PhantomData }
}
pub fn __fmt_display<T: Display + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = Display::fmt(v, &mut f);
}
pub fn __fmt_debug<T: Debug + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = Debug::fmt(v, &mut f);
}
pub fn __fmt_lower_hex<T: LowerHex + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = LowerHex::fmt(v, &mut f);
}
pub fn __fmt_upper_hex<T: UpperHex + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = UpperHex::fmt(v, &mut f);
}
pub fn __fmt_binary<T: Binary + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = Binary::fmt(v, &mut f);
}
pub fn __fmt_octal<T: Octal + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = Octal::fmt(v, &mut f);
}
pub fn __fmt_lower_exp<T: LowerExp + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = LowerExp::fmt(v, &mut f);
}
pub fn __fmt_upper_exp<T: UpperExp + ?Sized>(buf: &mut String, v: &T, fill: char, align: u8, flags: u32, width: usize, prec: usize) {
    let mut f = spec(buf, fill, align, flags, width, prec);
    let _ = UpperExp::fmt(v, &mut f);
}

pub fn format(s: String) -> String { s }

// ---------- Formatter ----------

impl<'a> Formatter<'a> {
    pub fn __new(buf: &'a mut String) -> Formatter<'a> { spec(buf, ' ', 0, 0, 0, 0) }
    fn out(&mut self) -> &mut String { unsafe { &mut *self.buf } }
    pub fn write_str(&mut self, s: &str) -> Result { self.out().push_str(s); Ok(()) }
    pub fn write_char(&mut self, c: char) -> Result { self.out().push(c); Ok(()) }
    pub fn write_fmt_string(&mut self, s: &String) -> Result { self.out().push_str(s.as_str()); Ok(()) }
    pub fn alternate(&self) -> bool { self.flags & F_ALT != 0 }
    pub fn sign_plus(&self) -> bool { self.flags & F_PLUS != 0 }
    pub fn sign_minus(&self) -> bool { self.flags & F_MINUS != 0 }
    pub fn sign_aware_zero_pad(&self) -> bool { self.flags & F_ZERO != 0 }
    pub fn width(&self) -> Option<usize> { if self.flags & F_WIDTH != 0 { Some(self.width) } else { None } }
    pub fn precision(&self) -> Option<usize> { if self.flags & F_PREC != 0 { Some(self.prec) } else { None } }
    pub fn fill(&self) -> char { self.fill }
    pub fn align(&self) -> Option<Alignment> {
        match self.align { 1 => Some(Alignment::Left), 2 => Some(Alignment::Right), 3 => Some(Alignment::Center), _ => None }
    }
    fn padding(&mut self, len: usize, default_align: u8, body: &str) -> Result {
        let w = if self.flags & F_WIDTH != 0 { self.width } else { 0 };
        if len >= w { return self.write_str(body); }
        let pad = w - len;
        let al = if self.align == 0 { default_align } else { self.align };
        let (pre, post) = match al { 1 => (0, pad), 2 => (pad, 0), _ => (pad / 2, pad - pad / 2) };
        let fill = self.fill;
        let mut i = 0;
        while i < pre { self.out().push(fill); i += 1; }
        self.out().push_str(body);
        i = 0;
        while i < post { self.out().push(fill); i += 1; }
        Ok(())
    }
    // strings: precision truncates, width pads (left-aligned by default)
    pub fn pad(&mut self, s: &str) -> Result {
        if self.flags & (F_WIDTH | F_PREC) == 0 { return self.write_str(s); }
        let mut t = s;
        if self.flags & F_PREC != 0 {
            let mut n = 0;
            let mut end = s.len();
            for (i, _) in s.char_indices() {
                if n == self.prec { end = i; break; }
                n += 1;
            }
            t = &s[..end];
        }
        let len = t.chars().count();
        self.padding(len, 1, t)
    }
    // numbers: sign, '#' prefix, '0' padding after the sign, right-aligned
    pub fn pad_integral(&mut self, is_nonnegative: bool, prefix: &str, digits: &str) -> Result {
        let mut sign = "";
        if !is_nonnegative { sign = "-"; } else if self.flags & F_PLUS != 0 { sign = "+"; }
        let pre = if self.flags & F_ALT != 0 { prefix } else { "" };
        let len = sign.len() + pre.len() + digits.chars().count();
        let w = if self.flags & F_WIDTH != 0 { self.width } else { 0 };
        if self.flags & F_ZERO != 0 && len < w {
            self.write_str(sign)?;
            self.write_str(pre)?;
            let mut i = 0;
            while i < w - len { self.out().push('0'); i += 1; }
            return self.write_str(digits);
        }
        if len >= w {
            self.write_str(sign)?;
            self.write_str(pre)?;
            return self.write_str(digits);
        }
        let mut body = String::with_capacity(len);
        body.push_str(sign);
        body.push_str(pre);
        body.push_str(digits);
        self.padding(len, 2, body.as_str())
    }
    // formatted numbers that already carry their sign (floats)
    fn pad_number(&mut self, s: &str) -> Result {
        let (neg, digits) = if s.starts_with("-") { (true, &s[1..]) } else { (false, s) };
        let nan = digits == "NaN";
        if nan {
            let saved = self.flags;
            self.flags = self.flags & !(F_ZERO | F_PLUS);
            let r = self.pad_integral(true, "", digits);
            self.flags = saved;
            return r;
        }
        let saved = self.flags;
        self.flags = self.flags | F_ALT;
        let r = self.pad_integral(!neg, "", digits);
        self.flags = saved;
        r
    }
    pub fn debug_struct<'b>(&'b mut self, name: &str) -> DebugStruct<'b, 'a> {
        let _ = self.write_str(name);
        DebugStruct { f: self, has_fields: false }
    }
    pub fn debug_tuple<'b>(&'b mut self, name: &str) -> DebugTuple<'b, 'a> {
        let _ = self.write_str(name);
        DebugTuple { f: self, fields: 0, empty_name: name.len() == 0 }
    }
    pub fn debug_list<'b>(&'b mut self) -> DebugList<'b, 'a> {
        let _ = self.write_str("[");
        DebugList { f: self, has_fields: false, close: "]" }
    }
    pub fn debug_set<'b>(&'b mut self) -> DebugList<'b, 'a> {
        let _ = self.write_str("{");
        DebugList { f: self, has_fields: false, close: "}" }
    }
    pub fn debug_map<'b>(&'b mut self) -> DebugMap<'b, 'a> {
        let _ = self.write_str("{");
        DebugMap { f: self, has_fields: false }
    }
    // format v with this formatter's flags into a string; for {:#?}, indent it
    fn nested<T: Debug + ?Sized>(&mut self, v: &T) -> String {
        let mut s = String::new();
        {
            let mut g = spec(&mut s, self.fill, self.align, self.flags, self.width, self.prec);
            let _ = Debug::fmt(v, &mut g);
        }
        if self.flags & F_ALT == 0 { return s; }
        let mut out = String::with_capacity(s.len() + 8);
        for c in s.chars() {
            out.push(c);
            if c == '\n' { out.push_str("    "); }
        }
        out
    }
}

pub struct DebugStruct<'b, 'a: 'b> { f: &'b mut Formatter<'a>, has_fields: bool }
impl<'b, 'a: 'b> DebugStruct<'b, 'a> {
    pub fn field(&mut self, name: &str, value: &dyn Debug) -> &mut DebugStruct<'b, 'a> {
        let v = self.f.nested(value);
        if self.f.alternate() {
            if !self.has_fields { let _ = self.f.write_str(" {\n"); }
            let _ = self.f.write_str("    ");
            let _ = self.f.write_str(name);
            let _ = self.f.write_str(": ");
            let _ = self.f.write_str(&v);
            let _ = self.f.write_str(",\n");
        } else {
            let _ = self.f.write_str(if self.has_fields { ", " } else { " { " });
            let _ = self.f.write_str(name);
            let _ = self.f.write_str(": ");
            let _ = self.f.write_str(&v);
        }
        self.has_fields = true;
        self
    }
    pub fn finish_non_exhaustive(&mut self) -> Result {
        if self.f.alternate() {
            if !self.has_fields { self.f.write_str(" {\n")?; }
            self.f.write_str("    ..\n}")
        } else if self.has_fields { self.f.write_str(", .. }") } else { self.f.write_str(" { .. }") }
    }
    pub fn finish(&mut self) -> Result {
        if !self.has_fields { return Ok(()); }
        if self.f.alternate() { self.f.write_str("}") } else { self.f.write_str(" }") }
    }
}

pub struct DebugTuple<'b, 'a: 'b> { f: &'b mut Formatter<'a>, fields: usize, empty_name: bool }
impl<'b, 'a: 'b> DebugTuple<'b, 'a> {
    pub fn field(&mut self, value: &dyn Debug) -> &mut DebugTuple<'b, 'a> {
        let v = self.f.nested(value);
        if self.f.alternate() {
            if self.fields == 0 { let _ = self.f.write_str("(\n"); }
            let _ = self.f.write_str("    ");
            let _ = self.f.write_str(&v);
            let _ = self.f.write_str(",\n");
        } else {
            let _ = self.f.write_str(if self.fields > 0 { ", " } else { "(" });
            let _ = self.f.write_str(&v);
        }
        self.fields += 1;
        self
    }
    pub fn finish(&mut self) -> Result {
        if self.fields == 0 { return if self.empty_name { self.f.write_str("()") } else { Ok(()) }; }
        if self.fields == 1 && self.empty_name && !self.f.alternate() { self.f.write_str(",")?; }
        self.f.write_str(")")
    }
}

pub struct DebugList<'b, 'a: 'b> { f: &'b mut Formatter<'a>, has_fields: bool, close: &'static str }
impl<'b, 'a: 'b> DebugList<'b, 'a> {
    pub fn entry(&mut self, value: &dyn Debug) -> &mut DebugList<'b, 'a> {
        let v = self.f.nested(value);
        if self.f.alternate() {
            if !self.has_fields { let _ = self.f.write_str("\n"); }
            let _ = self.f.write_str("    ");
            let _ = self.f.write_str(&v);
            let _ = self.f.write_str(",\n");
        } else {
            if self.has_fields { let _ = self.f.write_str(", "); }
            let _ = self.f.write_str(&v);
        }
        self.has_fields = true;
        self
    }
    pub fn entries<D: Debug, I: IntoIterator<Item = D>>(&mut self, entries: I) -> &mut DebugList<'b, 'a> {
        for e in entries { self.entry(&e); }
        self
    }
    pub fn finish(&mut self) -> Result { self.f.write_str(self.close) }
    pub fn finish_non_exhaustive(&mut self) -> Result { self.f.write_str(if self.has_fields { ", .." } else { ".." })?; self.f.write_str(self.close) }
}

pub struct DebugMap<'b, 'a: 'b> { f: &'b mut Formatter<'a>, has_fields: bool }
impl<'b, 'a: 'b> DebugMap<'b, 'a> {
    pub fn entry(&mut self, key: &dyn Debug, value: &dyn Debug) -> &mut DebugMap<'b, 'a> {
        let k = self.f.nested(key);
        let v = self.f.nested(value);
        if self.f.alternate() {
            if !self.has_fields { let _ = self.f.write_str("\n"); }
            let _ = self.f.write_str("    ");
            let _ = self.f.write_str(&k);
            let _ = self.f.write_str(": ");
            let _ = self.f.write_str(&v);
            let _ = self.f.write_str(",\n");
        } else {
            if self.has_fields { let _ = self.f.write_str(", "); }
            let _ = self.f.write_str(&k);
            let _ = self.f.write_str(": ");
            let _ = self.f.write_str(&v);
        }
        self.has_fields = true;
        self
    }
    pub fn entries<K: Debug, V: Debug, I: IntoIterator<Item = (K, V)>>(&mut self, entries: I) -> &mut DebugMap<'b, 'a> {
        for (k, v) in entries { self.entry(&k, &v); }
        self
    }
    pub fn finish(&mut self) -> Result { self.f.write_str("}") }
}

// ---------- integers ----------

pub fn __int_to_string<T: Copy>(v: T, radix: u32, upper: bool) -> String where T: crate::convert::__IntConv {
    let mut digits = [0u8; 66];
    let (neg, n) = int_digits(v, radix, upper, &mut digits);
    let mut s = String::new();
    if neg { s.push('-'); }
    s.push_str(unsafe { crate::str::from_utf8_unchecked(&digits[66 - n..]) });
    s
}
// digits of |v| at the end of buf; two's complement bits for non-decimal radixes
fn int_digits<T: Copy + crate::convert::__IntConv>(v: T, radix: u32, upper: bool, buf: &mut [u8; 66]) -> (bool, usize) {
    let bits = crate::intrinsics::int_bits::<T>();
    let raw = v.__raw();
    if radix != 10 || !v.__neg() {
        let u = if bits >= 64 { raw } else { raw & ((1u64 << bits) - 1) };
        return (false, put_digits(u, radix, upper, buf));
    }
    (true, put_digits(0u64.wrapping_sub(raw), radix, upper, buf))
}
fn put_digits(mut u: u64, radix: u32, upper: bool, buf: &mut [u8; 66]) -> usize {
    let mut n = 0;
    loop {
        let d = (u % (radix as u64)) as u8;
        buf[65 - n] = if d < 10 { b'0' + d } else if upper { b'A' + d - 10 } else { b'a' + d - 10 };
        n += 1;
        u = u / (radix as u64);
        if u == 0 { break; }
    }
    n
}

fn fmt_int<T: Copy + crate::convert::__IntConv>(v: T, f: &mut Formatter, radix: u32, upper: bool, prefix: &str) -> Result {
    let mut buf = [0u8; 66];
    let (neg, n) = int_digits(v, radix, upper, &mut buf);
    let digits = unsafe { crate::str::from_utf8_unchecked(&buf[66 - n..]) };
    f.pad_integral(!neg, prefix, digits)
}
impl Display for __Int { fn fmt(&self, f: &mut Formatter) -> Result { fmt_int(*self, f, 10, false, "") } }
impl Debug for __Int { fn fmt(&self, f: &mut Formatter) -> Result { fmt_int(*self, f, 10, false, "") } }
impl LowerHex for __Int { fn fmt(&self, f: &mut Formatter) -> Result { fmt_int(*self, f, 16, false, "0x") } }
impl UpperHex for __Int { fn fmt(&self, f: &mut Formatter) -> Result { fmt_int(*self, f, 16, true, "0x") } }
impl Binary for __Int { fn fmt(&self, f: &mut Formatter) -> Result { fmt_int(*self, f, 2, false, "0b") } }
impl Octal for __Int { fn fmt(&self, f: &mut Formatter) -> Result { fmt_int(*self, f, 8, false, "0o") } }
impl LowerExp for __Int {
    fn fmt(&self, f: &mut Formatter) -> Result { LowerExp::fmt(&(if self.__neg() { self.__raw() as i64 as f64 } else { self.__raw() as f64 }), f) }
}
impl UpperExp for __Int {
    fn fmt(&self, f: &mut Formatter) -> Result { UpperExp::fmt(&(if self.__neg() { self.__raw() as i64 as f64 } else { self.__raw() as f64 }), f) }
}

// ---------- floats ----------

fn fmt_float(v: f64, is_f32: bool, f: &mut Formatter, mode: i32) -> Result {
    let mut buf = [0u8; 1100];
    let (m, p) = match f.precision() {
        Some(p) => (if mode == 0 || mode == 1 { 2 } else if mode == 3 { 5 } else { 6 }, p as i32),
        None => (mode, 0),
    };
    let real_mode = if m == 6 { 5 } else { m };
    let n = unsafe { crate::sys::rt_fmt_float(v, if is_f32 { 1 } else { 0 }, real_mode, p, buf.as_mut_ptr(), 1100) };
    if m == 6 { let mut i = 0; while i < n { if buf[i] == b'e' { buf[i] = b'E'; } i += 1; } }
    let s = unsafe { crate::str::from_utf8_unchecked(&buf[..n]) };
    f.pad_number(s)
}
impl Display for f64 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self, false, f, 0) } }
impl Debug for f64 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self, false, f, 1) } }
impl LowerExp for f64 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self, false, f, 3) } }
impl UpperExp for f64 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self, false, f, 4) } }
impl Display for f32 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self as f64, true, f, 0) } }
impl Debug for f32 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self as f64, true, f, 1) } }
impl LowerExp for f32 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self as f64, true, f, 3) } }
impl UpperExp for f32 { fn fmt(&self, f: &mut Formatter) -> Result { fmt_float(*self as f64, true, f, 4) } }

// ---------- other primitives ----------

impl Display for bool { fn fmt(&self, f: &mut Formatter) -> Result { f.pad(if *self { "true" } else { "false" }) } }
impl Debug for bool { fn fmt(&self, f: &mut Formatter) -> Result { f.pad(if *self { "true" } else { "false" }) } }
impl Display for str { fn fmt(&self, f: &mut Formatter) -> Result { f.pad(self) } }
impl Display for char {
    fn fmt(&self, f: &mut Formatter) -> Result {
        let mut b = [0u8; 4];
        let s = self.encode_utf8(&mut b);
        f.pad(s)
    }
}
fn escape_into(s: &mut String, c: char, quote: char) {
    match c {
        '\t' => s.push_str("\\t"),
        '\r' => s.push_str("\\r"),
        '\n' => s.push_str("\\n"),
        '\\' => s.push_str("\\\\"),
        '\0' => s.push_str("\\0"),
        c if c == quote => { s.push('\\'); s.push(c); }
        c if (c as u32) < 0x20 || (c as u32) == 0x7F || ((c as u32) >= 0x80 && (c as u32) < 0xA0) => {
            s.push_str("\\u{");
            s.push_str(&__int_to_string(c as u32, 16, false));
            s.push('}');
        }
        c => s.push(c),
    }
}
impl Debug for str {
    fn fmt(&self, f: &mut Formatter) -> Result {
        let mut s = String::with_capacity(self.len() + 2);
        s.push('"');
        for c in self.chars() { escape_into(&mut s, c, '"'); }
        s.push('"');
        f.write_str(&s)
    }
}
impl Debug for char {
    fn fmt(&self, f: &mut Formatter) -> Result {
        let mut s = String::new();
        s.push('\'');
        escape_into(&mut s, *self, '\'');
        s.push('\'');
        f.write_str(&s)
    }
}
impl Debug for () { fn fmt(&self, f: &mut Formatter) -> Result { f.pad("()") } }
impl<T: ?Sized> Debug for *const T {
    fn fmt(&self, f: &mut Formatter) -> Result { let s = __int_to_string(*self as *const u8 as usize, 16, false); f.write_str("0x")?; f.write_str(&s) }
}
impl<T: ?Sized> Debug for *mut T {
    fn fmt(&self, f: &mut Formatter) -> Result { let s = __int_to_string(*self as *const u8 as usize, 16, false); f.write_str("0x")?; f.write_str(&s) }
}
impl<'r, T: ?Sized> Pointer for &'r T {
    fn fmt(&self, f: &mut Formatter) -> Result {
        let s = __int_to_string(crate::intrinsics::fat_ptr(*self) as usize, 16, false);
        f.write_str("0x")?;
        f.write_str(&s)
    }
}

impl<'r, T: Display + ?Sized> Display for &'r T { fn fmt(&self, f: &mut Formatter) -> Result { Display::fmt(&**self, f) } }
impl<'r, T: Display + ?Sized> Display for &'r mut T { fn fmt(&self, f: &mut Formatter) -> Result { Display::fmt(&**self, f) } }
impl<'r, T: Debug + ?Sized> Debug for &'r T { fn fmt(&self, f: &mut Formatter) -> Result { Debug::fmt(&**self, f) } }
impl<'r, T: Debug + ?Sized> Debug for &'r mut T { fn fmt(&self, f: &mut Formatter) -> Result { Debug::fmt(&**self, f) } }
impl<'r, T: LowerHex + ?Sized> LowerHex for &'r T { fn fmt(&self, f: &mut Formatter) -> Result { LowerHex::fmt(&**self, f) } }
impl<'r, T: UpperHex + ?Sized> UpperHex for &'r T { fn fmt(&self, f: &mut Formatter) -> Result { UpperHex::fmt(&**self, f) } }
impl<'r, T: Binary + ?Sized> Binary for &'r T { fn fmt(&self, f: &mut Formatter) -> Result { Binary::fmt(&**self, f) } }
impl<'r, T: LowerExp + ?Sized> LowerExp for &'r T { fn fmt(&self, f: &mut Formatter) -> Result { LowerExp::fmt(&**self, f) } }

impl<T: Debug> Debug for [T] {
    fn fmt(&self, f: &mut Formatter) -> Result {
        let mut l = f.debug_list();
        let mut i = 0;
        while i < self.len() { l.entry(&self[i]); i += 1; }
        l.finish()
    }
}
impl<T: Debug, const N: usize> Debug for [T; N] {
    fn fmt(&self, f: &mut Formatter) -> Result { let s: &[T] = self; Debug::fmt(s, f) }
}

pub struct Arguments<'a> { s: &'a str }
impl<'a> Display for Arguments<'a> { fn fmt(&self, f: &mut Formatter) -> Result { f.write_str(self.s) } }
