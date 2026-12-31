pub fn exit(code: i32) -> ! { unsafe { crate::sys::rt_exit(code) } }
pub fn abort() -> ! { unsafe { crate::sys::rt_exit(134) } }
pub fn id() -> u32 { 1 }

// `fn main() -> Result<(), E>` returning Err: print it like Rust does
pub fn __main_error<E: crate::fmt::Debug>(e: &E) -> ! {
    eprintln!("Error: {:?}", e);
    exit(1)
}

pub trait Termination { fn report(self) -> ExitCode; }
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ExitCode(i32);
impl ExitCode {
    pub const SUCCESS: ExitCode = ExitCode(0);
    pub const FAILURE: ExitCode = ExitCode(1);
}
impl From<u8> for ExitCode { fn from(c: u8) -> ExitCode { ExitCode(c as i32) } }
