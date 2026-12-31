// Hashing: FNV-1a, 64 bit. Not randomized.
pub trait Hash {
    fn hash<H: Hasher>(&self, state: &mut H);
    fn hash_slice<H: Hasher>(data: &[Self], state: &mut H) where Self: Sized {
        let mut i = 0;
        while i < data.len() { data[i].hash(state); i += 1; }
    }
}
pub trait Hasher {
    fn finish(&self) -> u64;
    fn write(&mut self, bytes: &[u8]);
    fn write_u8(&mut self, i: u8) { self.write_u64(i as u64) }
    fn write_u16(&mut self, i: u16) { self.write_u64(i as u64) }
    fn write_u32(&mut self, i: u32) { self.write_u64(i as u64) }
    fn write_u64(&mut self, i: u64) {
        let mut b = [0u8; 8];
        let mut k = 0;
        while k < 8 { b[k] = (i >> (8 * k)) as u8; k += 1; }
        self.write(&b);
    }
    fn write_usize(&mut self, i: usize) { self.write_u64(i as u64) }
    fn write_i8(&mut self, i: i8) { self.write_u64(i as u64) }
    fn write_i16(&mut self, i: i16) { self.write_u64(i as u64) }
    fn write_i32(&mut self, i: i32) { self.write_u64(i as u64) }
    fn write_i64(&mut self, i: i64) { self.write_u64(i as u64) }
    fn write_isize(&mut self, i: isize) { self.write_u64(i as u64) }
}
pub trait BuildHasher {
    type Hasher: Hasher;
    fn build_hasher(&self) -> Self::Hasher;
    fn hash_one<T: Hash>(&self, x: T) -> u64 { let mut h = self.build_hasher(); x.hash(&mut h); h.finish() }
}

#[derive(Clone, Debug)]
pub struct DefaultHasher { h: u64 }
impl DefaultHasher { pub fn new() -> DefaultHasher { DefaultHasher { h: 0xcbf29ce484222325 } } }
impl Default for DefaultHasher { fn default() -> DefaultHasher { DefaultHasher::new() } }
impl Hasher for DefaultHasher {
    fn finish(&self) -> u64 {
        // final mix so that small keys spread over the table
        let mut x = self.h;
        x ^= x >> 33;
        x = x * 0xff51afd7ed558ccd;
        x ^= x >> 33;
        x
    }
    fn write(&mut self, bytes: &[u8]) {
        let mut i = 0;
        while i < bytes.len() { self.h = (self.h ^ (bytes[i] as u64)) * 0x100000001b3; i += 1; }
    }
    fn write_u64(&mut self, v: u64) {
        let mut k = 0;
        while k < 8 { self.h = (self.h ^ ((v >> (8 * k)) & 0xff)) * 0x100000001b3; k += 1; }
    }
}
#[derive(Clone, Debug, Default)]
pub struct RandomState;
impl RandomState { pub fn new() -> RandomState { RandomState } }
impl BuildHasher for RandomState { type Hasher = DefaultHasher; fn build_hasher(&self) -> DefaultHasher { DefaultHasher::new() } }
pub type BuildHasherDefault<H> = crate::marker::PhantomData<H>;

impl Hash for __Int {
    fn hash<H: Hasher>(&self, state: &mut H) {
        state.write_u64(*self as u64)
    }
}
impl Hash for bool { fn hash<H: Hasher>(&self, state: &mut H) { state.write_u8(*self as u8) } }
impl Hash for char { fn hash<H: Hasher>(&self, state: &mut H) { state.write_u32(*self as u32) } }
impl Hash for () { fn hash<H: Hasher>(&self, _state: &mut H) {} }
impl Hash for str { fn hash<H: Hasher>(&self, state: &mut H) { state.write(self.as_bytes()); state.write_u8(0xff); } }
impl<'a, T: Hash + ?Sized> Hash for &'a T { fn hash<H: Hasher>(&self, state: &mut H) { (**self).hash(state) } }
impl<'a, T: Hash + ?Sized> Hash for &'a mut T { fn hash<H: Hasher>(&self, state: &mut H) { (**self).hash(state) } }
impl<T: Hash> Hash for [T] {
    fn hash<H: Hasher>(&self, state: &mut H) {
        state.write_usize(self.len());
        let mut i = 0;
        while i < self.len() { self[i].hash(state); i += 1; }
    }
}
impl<T: Hash, const N: usize> Hash for [T; N] {
    fn hash<H: Hasher>(&self, state: &mut H) { let s: &[T] = self; s.hash(state) }
}
