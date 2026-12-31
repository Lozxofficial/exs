use crate::option::Option::{self, None, Some};
use crate::string::String;
use crate::vec::Vec;

fn arg(i: i32) -> String {
    unsafe {
        let p = crate::sys::rt_argv_get(i);
        let n = crate::sys::rt_strlen(p);
        String::from_utf8_lossy(crate::slice::from_raw_parts(p, n))
    }
}
pub struct Args { v: crate::vec::IntoIter<String> }
impl Iterator for Args {
    type Item = String;
    fn next(&mut self) -> Option<String> { self.v.next() }
    fn size_hint(&self) -> (usize, Option<usize>) { self.v.size_hint() }
}
impl DoubleEndedIterator for Args { fn next_back(&mut self) -> Option<String> { self.v.next_back() } }
impl ExactSizeIterator for Args {}
pub fn args() -> Args {
    let n = unsafe { crate::sys::rt_argc_get() };
    let mut v = Vec::new();
    let mut i = 0;
    while i < n { v.push(arg(i)); i += 1; }
    Args { v: v.into_iter() }
}
pub fn args_os() -> Args { args() }

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum VarError { NotPresent, NotUnicode(String) }
impl crate::fmt::Display for VarError {
    fn fmt(&self, f: &mut crate::fmt::Formatter) -> crate::fmt::Result {
        match self { VarError::NotPresent => f.write_str("environment variable not found"), VarError::NotUnicode(_) => f.write_str("environment variable was not valid unicode") }
    }
}
impl crate::error::Error for VarError {}
pub fn var(key: &str) -> Result<String, VarError> {
    let p = unsafe { crate::sys::rt_getenv(key.as_ptr(), key.len()) };
    if p.is_null() { return Err(VarError::NotPresent); }
    let n = unsafe { crate::sys::rt_strlen(p) };
    Ok(String::from_utf8_lossy(crate::slice::from_raw_parts(p, n)))
}
pub fn var_os(key: &str) -> Option<String> { var(key).ok() }
pub mod consts {
    pub const OS: &str = "exs";
    pub const ARCH: &str = "x86_64";
    pub const FAMILY: &str = "unix";
}
