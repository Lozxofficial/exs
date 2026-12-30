use crate::string::String;

pub fn panic_fmt(msg: String, file: &str, line: u32, col: u32) -> ! {
    unsafe { crate::sys::rt_panic(msg.as_ptr(), msg.len(), file.as_ptr(), file.len(), line, col) }
}
// where the user's code last called into std (set by the compiler)
pub static mut __CALLER_FILE: &str = "";
pub static mut __CALLER_LINE: u32 = 0;
pub static mut __CALLER_COL: u32 = 0;

pub fn panic_str(msg: &str) -> ! {
    unsafe {
        let f = __CALLER_FILE;
        crate::sys::rt_panic(msg.as_ptr(), msg.len(), f.as_ptr(), f.len(), __CALLER_LINE, __CALLER_COL)
    }
}
pub fn panic_bounds(index: usize, len: usize) -> ! {
    let s = format!("index out of bounds: the len is {} but the index is {}", len, index);
    panic_str(&s)
}
pub fn panic_display_debug<T: crate::fmt::Debug + ?Sized>(msg: &str, v: &T) -> ! {
    let s = format!("{}: {:?}", msg, v);
    panic_str(&s)
}
