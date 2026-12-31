use crate::io;
use crate::string::String;
use crate::vec::Vec;

pub fn read(path: &str) -> io::Result<Vec<u8>> {
    let mut len: usize = 0;
    let mut err: i32 = 0;
    let p = unsafe { crate::sys::rt_read_file(path.as_ptr(), path.len(), &mut len as *mut usize, &mut err as *mut i32) };
    if p.is_null() { return Err(io::Error::from_raw_os_error(err)); }
    Ok(crate::slice::from_raw_parts(p as *const u8, len).to_vec())
}
pub fn read_to_string(path: &str) -> io::Result<String> {
    let v = read(path)?;
    match String::from_utf8(v) { Ok(s) => Ok(s), Err(_) => Err(io::Error::new(io::ErrorKind::InvalidData, "stream did not contain valid UTF-8")) }
}
pub fn write<C: AsRef<[u8]>>(path: &str, contents: C) -> io::Result<()> {
    let d = contents.as_ref();
    let r = unsafe { crate::sys::rt_write_file(path.as_ptr(), path.len(), d.as_ptr(), d.len(), 0) };
    if r != 0 { Err(io::Error::from_raw_os_error(r)) } else { Ok(()) }
}
