// No threads: spawn runs the closure to completion right away.
use crate::time::Duration;
pub fn sleep(d: Duration) { unsafe { crate::sys::rt_sleep_nanos(d.as_nanos() as u64) } }
pub fn yield_now() {}
pub struct JoinHandle<T> { v: T }
impl<T> JoinHandle<T> { pub fn join(self) -> Result<T, crate::boxed::Box<dyn crate::any::Any>> { Ok(self.v) } }
pub fn spawn<T, F: FnOnce() -> T>(f: F) -> JoinHandle<T> { JoinHandle { v: f() } }
pub fn available_parallelism() -> crate::io::Result<usize> { Ok(1) }
