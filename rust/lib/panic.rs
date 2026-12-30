// Panics end the program (no unwinding), so catch_unwind only ever sees Ok.
use crate::boxed::Box;
use crate::result::Result::{self, Ok};

pub trait UnwindSafe {}
pub trait RefUnwindSafe {}
pub struct AssertUnwindSafe<T>(pub T);
impl<T> crate::ops::Deref for AssertUnwindSafe<T> { type Target = T; fn deref(&self) -> &T { &self.0 } }
impl<R, F: FnOnce() -> R> FnOnce<()> for AssertUnwindSafe<F> { type Output = R; fn call_once(self, _a: ()) -> R { (self.0)() } }

pub fn catch_unwind<F: FnOnce() -> R, R>(f: F) -> Result<R, Box<dyn crate::any::Any + Send>> { Ok(f()) }
pub fn resume_unwind(_payload: Box<dyn crate::any::Any + Send>) -> ! { crate::process::exit(101) }
pub fn panic_any<M: 'static + Send>(_msg: M) -> ! { crate::panicking::panic_str("Box<dyn Any>") }
