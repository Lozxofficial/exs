use crate::string::String;

pub fn panic_fmt(msg: String, file: &str, line: u32, col: u32) -> ! {
    unsafe { crate::sys::rt_panic(msg.as_ptr(), msg.len(), file.as_ptr(), file.len(), line, col) }
}
pub fn panic_str(msg: &str) -> ! {
    unsafe { crate::sys::rt_panic(msg.as_ptr(), msg.len(), "".as_ptr(), 0, 0, 0) }
}
pub fn panic_bounds(index: usize, len: usize) -> ! {
    let s = format!("index out of bounds: the len is {} but the index is {}", len, index);
    panic_str(&s)
}
pub fn panic_display_debug<T: crate::fmt::Debug + ?Sized>(msg: &str, v: &T) -> ! {
    let s = format!("{}: {:?}", msg, v);
    panic_str(&s)
}
