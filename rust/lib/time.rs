use crate::fmt;
use crate::ops::{Add, AddAssign, Sub, SubAssign};
use crate::option::Option::{self, None, Some};

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Default)]
pub struct Duration { secs: u64, nanos: u32 }
impl Duration {
    pub const ZERO: Duration = Duration { secs: 0, nanos: 0 };
    pub const MAX: Duration = Duration { secs: 18446744073709551615, nanos: 999999999 };
    pub const fn new(secs: u64, nanos: u32) -> Duration { Duration { secs: secs + (nanos / 1000000000) as u64, nanos: nanos % 1000000000 } }
    pub const fn from_secs(s: u64) -> Duration { Duration { secs: s, nanos: 0 } }
    pub const fn from_millis(ms: u64) -> Duration { Duration { secs: ms / 1000, nanos: ((ms % 1000) * 1000000) as u32 } }
    pub const fn from_micros(us: u64) -> Duration { Duration { secs: us / 1000000, nanos: ((us % 1000000) * 1000) as u32 } }
    pub const fn from_nanos(ns: u64) -> Duration { Duration { secs: ns / 1000000000, nanos: (ns % 1000000000) as u32 } }
    pub fn from_secs_f64(s: f64) -> Duration { let n = (s * 1e9) as u64; Duration { secs: (n / 1000000000) as u64, nanos: (n % 1000000000) as u32 } }
    pub fn from_secs_f32(s: f32) -> Duration { Duration::from_secs_f64(s as f64) }
    pub fn as_secs(&self) -> u64 { self.secs }
    pub fn as_millis(&self) -> u64 { self.secs as u64 * 1000 + (self.nanos / 1000000) as u64 }
    pub fn as_micros(&self) -> u64 { self.secs as u64 * 1000000 + (self.nanos / 1000) as u64 }
    pub fn as_nanos(&self) -> u64 { self.secs as u64 * 1000000000 + self.nanos as u64 }
    pub fn as_secs_f64(&self) -> f64 { self.secs as f64 + self.nanos as f64 / 1e9 }
    pub fn as_secs_f32(&self) -> f32 { self.as_secs_f64() as f32 }
    pub fn subsec_millis(&self) -> u32 { self.nanos / 1000000 }
    pub fn subsec_micros(&self) -> u32 { self.nanos / 1000 }
    pub fn subsec_nanos(&self) -> u32 { self.nanos }
    pub fn is_zero(&self) -> bool { self.secs == 0 && self.nanos == 0 }
    pub fn checked_sub(self, o: Duration) -> Option<Duration> { if o > self { None } else { Some(Duration::from_nanos_u64(self.as_nanos() - o.as_nanos())) } }
    pub fn checked_add(self, o: Duration) -> Option<Duration> { Some(self + o) }
    pub fn saturating_sub(self, o: Duration) -> Duration { match self.checked_sub(o) { Some(d) => d, None => Duration::ZERO } }
    pub fn mul_f64(self, k: f64) -> Duration { Duration::from_secs_f64(self.as_secs_f64() * k) }
    fn from_nanos_u64(n: u64) -> Duration { Duration { secs: (n / 1000000000) as u64, nanos: (n % 1000000000) as u32 } }
}
impl Add for Duration { type Output = Duration; fn add(self, o: Duration) -> Duration { Duration::from_nanos_u64(self.as_nanos() + o.as_nanos()) } }
impl Sub for Duration {
    type Output = Duration;
    fn sub(self, o: Duration) -> Duration { match self.checked_sub(o) { Some(d) => d, None => crate::panicking::panic_str("overflow when subtracting durations") } }
}
impl AddAssign for Duration { fn add_assign(&mut self, o: Duration) { *self = *self + o; } }
impl SubAssign for Duration { fn sub_assign(&mut self, o: Duration) { *self = *self - o; } }
impl crate::ops::Mul<u32> for Duration { type Output = Duration; fn mul(self, k: u32) -> Duration { Duration::from_nanos_u64(self.as_nanos() * k as u64) } }
impl crate::ops::Div<u32> for Duration { type Output = Duration; fn div(self, k: u32) -> Duration { Duration::from_nanos_u64(self.as_nanos() / k as u64) } }
impl fmt::Debug for Duration {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        // like Rust: the largest unit that fits, trailing zeros trimmed
        let (int, frac, scale, unit) = if self.secs > 0 { (self.secs, self.nanos, 100000000, "s") }
            else if self.nanos >= 1000000 { ((self.nanos / 1000000) as u64, self.nanos % 1000000, 100000, "ms") }
            else if self.nanos >= 1000 { ((self.nanos / 1000) as u64, self.nanos % 1000, 100, "µs") }
            else { (self.nanos as u64, 0, 1, "ns") };
        let mut s = format!("{}", int);
        let prec = f.precision();
        if frac > 0 || prec.is_some() {
            let mut digits = String::new();
            let mut sc = scale;
            let mut fr = frac;
            while sc > 0 { digits.push((b'0' + (fr / sc) as u8) as char); fr %= sc; sc /= 10; }
            match prec {
                Some(p) => { while digits.len() < p { digits.push('0'); } digits.truncate(p); }
                None => { while digits.ends_with("0") { digits.pop(); } }
            }
            if digits.len() > 0 { s.push('.'); s.push_str(&digits); }
        }
        s.push_str(unit);
        f.pad(&s)
    }
}
use crate::string::String;

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Debug)]
pub struct Instant { ns: u64 }
impl Instant {
    pub fn now() -> Instant { Instant { ns: unsafe { crate::sys::rt_time_nanos() } } }
    pub fn elapsed(&self) -> Duration { Instant::now() - *self }
    pub fn duration_since(&self, earlier: Instant) -> Duration { *self - earlier }
    pub fn saturating_duration_since(&self, earlier: Instant) -> Duration { if self.ns > earlier.ns { *self - earlier } else { Duration::ZERO } }
    pub fn checked_add(&self, d: Duration) -> Option<Instant> { Some(*self + d) }
}
impl Sub for Instant { type Output = Duration; fn sub(self, o: Instant) -> Duration { Duration::from_nanos(if self.ns > o.ns { self.ns - o.ns } else { 0 }) } }
impl Add<Duration> for Instant { type Output = Instant; fn add(self, d: Duration) -> Instant { Instant { ns: self.ns + d.as_nanos() as u64 } } }
impl Sub<Duration> for Instant { type Output = Instant; fn sub(self, d: Duration) -> Instant { Instant { ns: self.ns - d.as_nanos() as u64 } } }

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Debug)]
pub struct SystemTime { ns: u64 }
pub const UNIX_EPOCH: SystemTime = SystemTime { ns: 0 };
#[derive(Debug, Clone)]
pub struct SystemTimeError(Duration);
impl SystemTimeError { pub fn duration(&self) -> Duration { self.0 } }
impl fmt::Display for SystemTimeError { fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result { f.write_str("second time provided was later than self") } }
impl SystemTime {
    pub const UNIX_EPOCH: SystemTime = SystemTime { ns: 0 };
    pub fn now() -> SystemTime { SystemTime { ns: unsafe { crate::sys::rt_time_unix_nanos() } } }
    pub fn duration_since(&self, earlier: SystemTime) -> Result<Duration, SystemTimeError> {
        if self.ns >= earlier.ns { Ok(Duration::from_nanos(self.ns - earlier.ns)) } else { Err(SystemTimeError(Duration::from_nanos(earlier.ns - self.ns))) }
    }
    pub fn elapsed(&self) -> Result<Duration, SystemTimeError> { SystemTime::now().duration_since(*self) }
}
impl Add<Duration> for SystemTime { type Output = SystemTime; fn add(self, d: Duration) -> SystemTime { SystemTime { ns: self.ns + d.as_nanos() as u64 } } }
