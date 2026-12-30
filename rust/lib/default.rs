pub trait Default { fn default() -> Self; }
impl Default for __Int { fn default() -> Self { 0 } }
impl Default for __Float { fn default() -> Self { 0.0 } }
impl Default for bool { fn default() -> bool { false } }
impl Default for char { fn default() -> char { '\0' } }
impl Default for () { fn default() -> () { () } }
impl<'a> Default for &'a str { fn default() -> &'a str { "" } }
impl<T: Default, const N: usize> Default for [T; N] {
    fn default() -> Self {
        unsafe {
            let mut out: Self = crate::mem::zeroed();
            let dst: &mut [T] = &mut out;
            let mut i = 0;
            while i < dst.len() { crate::ptr::write(&mut dst[i] as *mut T, T::default()); i += 1; }
            out
        }
    }
}
