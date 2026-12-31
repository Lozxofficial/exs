// Memory comes from the exs C library's malloc. Nothing is ever freed by
// the compiler (no drop glue), so programs simply use more memory.
pub unsafe fn alloc_bytes(n: usize) -> *mut u8 {
    let p = crate::sys::malloc(if n == 0 { 1 } else { n });
    if p.is_null() { crate::panicking::panic_str("memory allocation failed"); }
    p
}
pub unsafe fn realloc_bytes(p: *mut u8, n: usize) -> *mut u8 {
    let q = crate::sys::realloc(p, if n == 0 { 1 } else { n });
    if q.is_null() { crate::panicking::panic_str("memory allocation failed"); }
    q
}
pub unsafe fn alloc_array<T>(n: usize) -> *mut T { alloc_bytes(n * crate::intrinsics::size_of::<T>()) as *mut T }
