// Standard input and output. stdout is buffered by the C library and
// flushed at exit; stdin is read a byte at a time through it.
use crate::fmt;
use crate::option::Option::{self, None, Some};
use crate::result::Result::{Err, Ok};
use crate::string::String;
use crate::vec::Vec;

pub type Result<T> = crate::result::Result<T, Error>;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum ErrorKind { NotFound, PermissionDenied, AlreadyExists, InvalidInput, InvalidData, UnexpectedEof, WriteZero, Interrupted, Unsupported, OutOfMemory, Other }

#[derive(Debug)]
pub struct Error { kind: ErrorKind, msg: String, code: i32 }
impl Error {
    pub fn new<E: fmt::Display>(kind: ErrorKind, error: E) -> Error { Error { kind: kind, msg: error.to_string(), code: 0 } }
    pub fn other<E: fmt::Display>(error: E) -> Error { Error::new(ErrorKind::Other, error) }
    pub fn kind(&self) -> ErrorKind { self.kind }
    pub fn raw_os_error(&self) -> Option<i32> { if self.code != 0 { Some(self.code) } else { None } }
    pub fn from_raw_os_error(code: i32) -> Error {
        let kind = match code { 2 => ErrorKind::NotFound, 13 => ErrorKind::PermissionDenied, 17 => ErrorKind::AlreadyExists, _ => ErrorKind::Other };
        let p = unsafe { crate::sys::rt_strerror(code) };
        let n = unsafe { crate::sys::rt_strlen(p) };
        let s = unsafe { crate::str::from_utf8_unchecked(crate::slice::from_raw_parts(p, n)) };
        Error { kind: kind, msg: format!("{} (os error {})", s, code), code: code }
    }
}
impl fmt::Display for Error { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.write_str(&self.msg) } }
impl From<ErrorKind> for Error { fn from(k: ErrorKind) -> Error { Error { kind: k, msg: format!("{:?}", k), code: 0 } } }
impl crate::error::Error for Error {}

pub trait Read {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize>;
    fn read_to_end(&mut self, buf: &mut Vec<u8>) -> Result<usize> {
        let mut tmp = [0u8; 4096];
        let mut total = 0;
        loop {
            let n = self.read(&mut tmp)?;
            if n == 0 { return Ok(total); }
            buf.extend_from_slice(&tmp[..n]);
            total += n;
        }
    }
    fn read_to_string(&mut self, buf: &mut String) -> Result<usize> {
        let mut v = Vec::new();
        let n = self.read_to_end(&mut v)?;
        match String::from_utf8(v) {
            Ok(s) => { buf.push_str(&s); Ok(n) }
            Err(_) => Err(Error::new(ErrorKind::InvalidData, "stream did not contain valid UTF-8")),
        }
    }
    fn read_exact(&mut self, buf: &mut [u8]) -> Result<()> {
        let mut done = 0;
        while done < buf.len() {
            let n = self.read(&mut buf[done..])?;
            if n == 0 { return Err(Error::new(ErrorKind::UnexpectedEof, "failed to fill whole buffer")); }
            done += n;
        }
        Ok(())
    }
    fn bytes(self) -> Bytes<Self> where Self: Sized { Bytes { r: self } }
}
pub struct Bytes<R> { r: R }
impl<R: Read> Iterator for Bytes<R> {
    type Item = Result<u8>;
    fn next(&mut self) -> Option<Result<u8>> {
        let mut b = [0u8; 1];
        match self.r.read(&mut b) { Ok(0) => None, Ok(_) => Some(Ok(b[0])), Err(e) => Some(Err(e)) }
    }
}

pub trait BufRead: Read {
    fn read_line(&mut self, buf: &mut String) -> Result<usize>;
    fn lines(self) -> Lines<Self> where Self: Sized { Lines { r: self } }
    fn read_until(&mut self, byte: u8, buf: &mut Vec<u8>) -> Result<usize> {
        let mut n = 0;
        let mut b = [0u8; 1];
        loop {
            if self.read(&mut b)? == 0 { return Ok(n); }
            buf.push(b[0]);
            n += 1;
            if b[0] == byte { return Ok(n); }
        }
    }
    fn split(self, byte: u8) -> Split<Self> where Self: Sized { Split { r: self, byte: byte } }
}
pub struct Lines<B> { r: B }
impl<B: BufRead> Iterator for Lines<B> {
    type Item = Result<String>;
    fn next(&mut self) -> Option<Result<String>> {
        let mut s = String::new();
        match self.r.read_line(&mut s) {
            Ok(0) => None,
            Ok(_) => {
                if s.ends_with("\n") { s.pop(); if s.ends_with("\r") { s.pop(); } }
                Some(Ok(s))
            }
            Err(e) => Some(Err(e)),
        }
    }
}
pub struct Split<B> { r: B, byte: u8 }
impl<B: BufRead> Iterator for Split<B> {
    type Item = Result<Vec<u8>>;
    fn next(&mut self) -> Option<Result<Vec<u8>>> {
        let mut v = Vec::new();
        match self.r.read_until(self.byte, &mut v) {
            Ok(0) => None,
            Ok(_) => { if v.last() == Some(&self.byte) { v.pop(); } Some(Ok(v)) }
            Err(e) => Some(Err(e)),
        }
    }
}

pub trait Write {
    fn write(&mut self, buf: &[u8]) -> Result<usize>;
    fn flush(&mut self) -> Result<()>;
    fn write_all(&mut self, buf: &[u8]) -> Result<()> {
        let mut done = 0;
        while done < buf.len() {
            let n = self.write(&buf[done..])?;
            if n == 0 { return Err(Error::new(ErrorKind::WriteZero, "failed to write whole buffer")); }
            done += n;
        }
        Ok(())
    }
    // write!(w, ...)
    fn write_fmt_string(&mut self, s: &String) -> Result<()> { self.write_all(s.as_bytes()) }
}

fn read_stdin_byte() -> Option<u8> {
    let c = unsafe { crate::sys::rt_getc() };
    if c < 0 { None } else { Some(c as u8) }
}

pub struct Stdin;
pub struct StdinLock<'a> { _p: crate::marker::PhantomData<&'a u8> }
pub fn stdin() -> Stdin { Stdin }
impl Stdin {
    pub fn lock(&self) -> StdinLock<'static> { StdinLock { _p: crate::marker::PhantomData } }
    pub fn read_line(&self, buf: &mut String) -> Result<usize> { self.lock().read_line(buf) }
    pub fn lines(self) -> Lines<StdinLock<'static>> { Lines { r: self.lock() } }
    pub fn read_to_string(&mut self, buf: &mut String) -> Result<usize> { self.lock().read_to_string(buf) }
}
impl Read for Stdin { fn read(&mut self, buf: &mut [u8]) -> Result<usize> { self.lock().read(buf) } }
impl<'a> Read for StdinLock<'a> {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        let mut n = 0;
        while n < buf.len() {
            match read_stdin_byte() { Some(b) => { buf[n] = b; n += 1; if b == b'\n' { break; } } None => break }
        }
        Ok(n)
    }
}
impl<'a> BufRead for StdinLock<'a> {
    fn read_line(&mut self, buf: &mut String) -> Result<usize> {
        let mut v = Vec::new();
        loop {
            match read_stdin_byte() { Some(b) => { v.push(b); if b == b'\n' { break; } } None => break }
        }
        let n = v.len();
        match String::from_utf8(v) {
            Ok(s) => { buf.push_str(&s); Ok(n) }
            Err(_) => Err(Error::new(ErrorKind::InvalidData, "stream did not contain valid UTF-8")),
        }
    }
}

pub struct Stdout;
pub struct Stderr;
pub struct StdoutLock<'a> { _p: crate::marker::PhantomData<&'a u8> }
pub fn stdout() -> Stdout { Stdout }
pub fn stderr() -> Stderr { Stderr }
impl Stdout { pub fn lock(&self) -> StdoutLock<'static> { StdoutLock { _p: crate::marker::PhantomData } } }
impl Stderr { pub fn lock(&self) -> Stderr { Stderr } }
impl Write for Stdout {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { unsafe { crate::sys::rt_write(1, buf.as_ptr(), buf.len()); } Ok(buf.len()) }
    fn flush(&mut self) -> Result<()> { unsafe { crate::sys::rt_flush(); } Ok(()) }
}
impl<'a> Write for StdoutLock<'a> {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { unsafe { crate::sys::rt_write(1, buf.as_ptr(), buf.len()); } Ok(buf.len()) }
    fn flush(&mut self) -> Result<()> { unsafe { crate::sys::rt_flush(); } Ok(()) }
}
impl Write for Stderr {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { unsafe { crate::sys::rt_write(2, buf.as_ptr(), buf.len()); } Ok(buf.len()) }
    fn flush(&mut self) -> Result<()> { Ok(()) }
}
impl Write for Vec<u8> {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { self.extend_from_slice(buf); Ok(buf.len()) }
    fn flush(&mut self) -> Result<()> { Ok(()) }
}
impl<'w, W: Write + ?Sized> Write for &'w mut W {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { (**self).write(buf) }
    fn flush(&mut self) -> Result<()> { (**self).flush() }
}
impl<'r> Read for &'r [u8] {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        let n = if buf.len() < self.len() { buf.len() } else { self.len() };
        buf[..n].copy_from_slice(&self[..n]);
        *self = &self[n..];
        Ok(n)
    }
}
impl<'r> BufRead for &'r [u8] {
    fn read_line(&mut self, buf: &mut String) -> Result<usize> {
        let mut n = 0;
        while n < self.len() { n += 1; if self[n - 1] == b'\n' { break; } }
        buf.push_str(&String::from_utf8_lossy(&self[..n]));
        *self = &self[n..];
        Ok(n)
    }
}

pub struct BufReader<R> { r: R }
impl<R: Read> BufReader<R> {
    pub fn new(r: R) -> BufReader<R> { BufReader { r: r } }
    pub fn get_ref(&self) -> &R { &self.r }
    pub fn into_inner(self) -> R { self.r }
}
impl<R: Read> Read for BufReader<R> { fn read(&mut self, buf: &mut [u8]) -> Result<usize> { self.r.read(buf) } }
impl<R: Read> BufRead for BufReader<R> {
    fn read_line(&mut self, buf: &mut String) -> Result<usize> {
        let mut v = Vec::new();
        let mut b = [0u8; 1];
        loop {
            if self.r.read(&mut b)? == 0 { break; }
            v.push(b[0]);
            if b[0] == b'\n' { break; }
        }
        let n = v.len();
        buf.push_str(&String::from_utf8_lossy(&v));
        Ok(n)
    }
}
pub struct BufWriter<W: Write> { w: W }
impl<W: Write> BufWriter<W> {
    pub fn new(w: W) -> BufWriter<W> { BufWriter { w: w } }
    pub fn with_capacity(_n: usize, w: W) -> BufWriter<W> { BufWriter { w: w } }
    pub fn get_ref(&self) -> &W { &self.w }
    pub fn into_inner(self) -> crate::result::Result<W, Error> { Ok(self.w) }
}
impl<W: Write> Write for BufWriter<W> {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { self.w.write(buf) }
    fn flush(&mut self) -> Result<()> { self.w.flush() }
}
pub struct LineWriter<W: Write> { w: W }
impl<W: Write> Write for LineWriter<W> {
    fn write(&mut self, buf: &[u8]) -> Result<usize> { self.w.write(buf) }
    fn flush(&mut self) -> Result<()> { self.w.flush() }
}

pub struct Cursor<T> { inner: T, pos: u64 }
impl<T> Cursor<T> {
    pub fn new(inner: T) -> Cursor<T> { Cursor { inner: inner, pos: 0 } }
    pub fn into_inner(self) -> T { self.inner }
    pub fn get_ref(&self) -> &T { &self.inner }
    pub fn position(&self) -> u64 { self.pos }
    pub fn set_position(&mut self, p: u64) { self.pos = p; }
}
impl<T: AsRef<[u8]>> Read for Cursor<T> {
    fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        let data = self.inner.as_ref();
        let start = if (self.pos as usize) < data.len() { self.pos as usize } else { data.len() };
        let mut rest = &data[start..];
        let n = rest.read(buf)?;
        self.pos += n as u64;
        Ok(n)
    }
}
impl<T: AsRef<[u8]>> BufRead for Cursor<T> {
    fn read_line(&mut self, buf: &mut String) -> Result<usize> {
        let data = self.inner.as_ref();
        let start = if (self.pos as usize) < data.len() { self.pos as usize } else { data.len() };
        let mut rest = &data[start..];
        let n = rest.read_line(buf)?;
        self.pos += n as u64;
        Ok(n)
    }
}

pub fn read_to_string<R: Read>(mut r: R) -> Result<String> { let mut s = String::new(); r.read_to_string(&mut s)?; Ok(s) }

pub mod prelude {
    pub use super::{BufRead, Read, Write};
}
